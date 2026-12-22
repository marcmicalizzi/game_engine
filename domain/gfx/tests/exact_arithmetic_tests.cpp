// A shader whose arithmetic must be exact says so in its SPIR-V (docs/subsystems/gfx.md, "Exact
// arithmetic"; R237): the compiled modules read for NoContraction wherever a shader claims it. No
// device. What the claims are for is held on the card by world_eye_tests.cpp and
// clas_records_tests.cpp, which compare bits; those pass by a driver's choice when these fail.
#include "spirv_exact.h"

#include <core/base/types.h>

#include <doctest/doctest.h>

#include <shaders/clas_records.spv.h>
#include <shaders/clas_records_field_out.spv.h>
#include <shaders/clas_records_trail.spv.h>
#include <shaders/clas_records_trail_field_out.spv.h>
#include <shaders/cluster_cull.spv.h>
#include <shaders/cluster_mesh.spv.h>
#include <shaders/cluster_sw_raster.spv.h>
#include <shaders/cluster_vertex.spv.h>
#include <shaders/cluster_vertex_indexed.spv.h>
#include <shaders/deform.spv.h>
#include <shaders/deform_alloc.spv.h>
#include <shaders/deform_alloc_trail.spv.h>
#include <shaders/exact_probe.spv.h>
#include <shaders/motion.spv.h>
#include <shaders/tlas_references.spv.h>
#include <shaders/visibility_resolve.spv.h>
#include <shaders/visibility_resolve_rt.spv.h>
#include <shaders/world_eye_probe.spv.h>
#include <span>
#include <vector>

using namespace engine;
using spirv_exact::ArithmeticCount;
using spirv_exact::count_arithmetic;

namespace {

std::span<const u32> words_of(const unsigned char* bytes, usize size) {
  return std::span<const u32>(reinterpret_cast<const u32*>(bytes), size / 4);
}

struct Module {
  const char* name;
  std::span<const u32> words;
};

// `instance_from_eye` written out: on each of three axes the cells' product, the two offsets in
// both orders the select chooses from, and the residual.
constexpr u32 k_from_eye_operations = 3 * (1 + 2 + 2 + 1);

// A module of one entry point, "main" (id 1), whose body is `body` and whose decorated ids are
// `exact`. Ids 10 to 13 are values nothing in it computes. Enough SPIR-V for the reader, and not a
// valid module.
std::vector<u32> module_of(std::span<const std::vector<u32>> body, std::span<const u32> exact) {
  std::vector<u32> words = {0x07230203u, 0x00010600u, 0u, 64u, 0u};
  const auto push = [&words](u32 op, std::span<const u32> operands) {
    words.push_back((static_cast<u32>(operands.size() + 1) << 16) | op);
    words.insert(words.end(), operands.begin(), operands.end());
  };
  push(15, std::vector<u32>{5u, 1u, 0x6e69616du, 0u});  // OpEntryPoint GLCompute %1 "main"
  for (const u32 id : exact) push(71, std::vector<u32>{id, 42u});  // OpDecorate NoContraction
  push(54, std::vector<u32>{2u, 1u, 0u, 3u});                      // OpFunction
  for (const std::vector<u32>& instruction : body) {
    push(instruction[0], std::span<const u32>(instruction).subspan(1));
  }
  push(56, {});  // OpFunctionEnd
  return words;
}

}  // namespace

TEST_CASE("exact arithmetic: the reader counts a decoration, and an exact sum fed inexactly") {
  // %20 = %10 * %11; %21 = select(%12, %20, %13); %22 = %21 + %13. {opcode, type, result, ...}.
  const std::vector<std::vector<u32>> body = {
      {133u, 4u, 20u, 10u, 11u}, {169u, 4u, 21u, 12u, 20u, 13u}, {129u, 4u, 22u, 21u, 13u}};

  const std::vector<u32> both = {20u, 22u};
  const ArithmeticCount held = count_arithmetic(module_of(body, both), "main");
  REQUIRE(held.ok);
  CHECK(held.arithmetic == 2);
  CHECK(held.exact == 2);
  CHECK(held.inexact_feeds == 0);

  // The product left bare: the sum is still exact and what it takes is not, through the select.
  const std::vector<u32> sum_only = {22u};
  const ArithmeticCount leaking = count_arithmetic(module_of(body, sum_only), "main");
  REQUIRE(leaking.ok);
  CHECK(leaking.exact == 1);
  CHECK(leaking.inexact_feeds == 1);

  // A module that claims exactness and carries none of it.
  const ArithmeticCount bare = count_arithmetic(module_of(body, {}), "main");
  REQUIRE(bare.ok);
  CHECK(bare.arithmetic == 2);
  CHECK(bare.exact == 0);

  // An entry point that is not there, and a module cut short, are no count and not a count of zero.
  CHECK_FALSE(count_arithmetic(module_of(body, both), "absent").ok);
  std::vector<u32> cut = module_of(body, both);
  cut.resize(cut.size() - 3);
  CHECK_FALSE(count_arithmetic(cut, "main").ok);
}

TEST_CASE("exact arithmetic: exact.slang's operations are decorated, and `precise` marks nothing") {
  const std::span<const u32> probe =
      words_of(shaders::k_exact_probe_spirv, shaders::k_exact_probe_spirv_size);

  const ArithmeticCount exact = count_arithmetic(probe, "exact_main");
  REQUIRE(exact.ok);
  CHECK(exact.arithmetic == 3);
  CHECK(exact.exact == 3);
  CHECK(exact.inexact_feeds == 0);

  // Two products by one factor stay two: spirv-opt runs at -O2 before any driver does.
  const ArithmeticCount shared = count_arithmetic(probe, "shared_factor_main");
  REQUIRE(shared.ok);
  CHECK(shared.arithmetic == 3);
  CHECK(shared.exact == 3);

  // **The day this fails, the pinned Slang honours the keyword**, and every `precise` left in
  // domain/gfx/shaders starts to forbid what it only asked for: read gfx.md, "Exact arithmetic",
  // for the list, and time the resolve before taking the release.
  const ArithmeticCount keyword = count_arithmetic(probe, "keyword_main");
  REQUIRE(keyword.ok);
  CHECK(keyword.arithmetic == 2);
  CHECK(keyword.exact == 0);
}

TEST_CASE("exact arithmetic: the keep key is exact in every records module") {
  // `keep_key` (clas_records.slang) against `gfx::rt_keep_key`: the instance's place from the eye,
  // three axes of three products and three sums, the squared distance's three and two, the radius's
  // two. `ranges_main` and its cached twin are the two entries that key an instance.
  constexpr u32 k_key_operations = k_from_eye_operations + 3 * (3 + 3) + 3 + 2 + 2;
  const Module modules[] = {
      {"clas_records", words_of(shaders::k_clas_records_spirv, shaders::k_clas_records_spirv_size)},
      {"clas_records_trail",
       words_of(shaders::k_clas_records_trail_spirv, shaders::k_clas_records_trail_spirv_size)},
      {"clas_records_field_out", words_of(shaders::k_clas_records_field_out_spirv,
                                          shaders::k_clas_records_field_out_spirv_size)},
      {"clas_records_trail_field_out",
       words_of(shaders::k_clas_records_trail_field_out_spirv,
                shaders::k_clas_records_trail_field_out_spirv_size)}};
  for (const Module& records : modules) {
    for (const char* entry : {"ranges_main", "ranges_cached_main"}) {
      CAPTURE(records.name);
      CAPTURE(entry);
      const ArithmeticCount count = count_arithmetic(records.words, entry);
      REQUIRE(count.ok);
      MESSAGE(records.name << " " << entry << ": " << count.exact << " of " << count.arithmetic
                           << " float operations exact, " << count.inexact_feeds
                           << " that feed them not");
      CHECK(count.exact >= k_key_operations);
      CHECK(count.inexact_feeds == 0);
      CHECK_FALSE(count.float_controls2);
    }
  }
}

TEST_CASE("exact arithmetic: an instance's place from the eye is exact in every pass") {
  // First the probe world_eye_tests.cpp runs on the card, where nothing but loads feeds the
  // function. `instance_point`'s dots beside it are the driver's to fuse.
  const ArithmeticCount probe = count_arithmetic(
      words_of(shaders::k_world_eye_probe_spirv, shaders::k_world_eye_probe_spirv_size),
      "world_eye_main");
  REQUIRE(probe.ok);
  CHECK(probe.exact >= k_from_eye_operations);
  CHECK(probe.inexact_feeds == 0);

  // Then the passes that must put an instance in one place: the cull, the rasterizers, the pool,
  // the top-level records, the resolve and the motion pass.
  const Module modules[] = {
      {"cluster_cull", words_of(shaders::k_cluster_cull_spirv, shaders::k_cluster_cull_spirv_size)},
      {"cluster_mesh", words_of(shaders::k_cluster_mesh_spirv, shaders::k_cluster_mesh_spirv_size)},
      {"cluster_sw_raster",
       words_of(shaders::k_cluster_sw_raster_spirv, shaders::k_cluster_sw_raster_spirv_size)},
      {"cluster_vertex",
       words_of(shaders::k_cluster_vertex_spirv, shaders::k_cluster_vertex_spirv_size)},
      {"cluster_vertex_indexed", words_of(shaders::k_cluster_vertex_indexed_spirv,
                                          shaders::k_cluster_vertex_indexed_spirv_size)},
      {"deform", words_of(shaders::k_deform_spirv, shaders::k_deform_spirv_size)},
      {"tlas_references",
       words_of(shaders::k_tlas_references_spirv, shaders::k_tlas_references_spirv_size)},
      {"motion", words_of(shaders::k_motion_spirv, shaders::k_motion_spirv_size)},
      {"visibility_resolve",
       words_of(shaders::k_visibility_resolve_spirv, shaders::k_visibility_resolve_spirv_size)},
      {"visibility_resolve_rt", words_of(shaders::k_visibility_resolve_rt_spirv,
                                         shaders::k_visibility_resolve_rt_spirv_size)}};
  for (const Module& pass : modules) {
    CAPTURE(pass.name);
    const ArithmeticCount count = count_arithmetic(pass.words);
    REQUIRE(count.ok);
    MESSAGE(pass.name << ": " << count.exact << " of " << count.arithmetic
                      << " float operations exact, " << 12 * count.exact
                      << " bytes of decorations in " << pass.words.size() * 4);
    CHECK(count.exact >= k_from_eye_operations);
    CHECK_FALSE(count.float_controls2);
  }
}

TEST_CASE("exact arithmetic: the far field's rest is asked alike by the pool and the records") {
  // `field_rests` (field_rest.slang): the distance against the rest distance's eight operations,
  // the walker's seven, and the trail's eight in the modules that read it.
  constexpr u32 k_rests_operations = k_from_eye_operations + 8 + 7;
  constexpr u32 k_trail_operations = 8;
  // The allocator is read whole, the records' module by the one entry that asks.
  struct Reader {
    const char* name;
    const char* entry;
    std::span<const u32> words;
    u32 least;
  };
  const Reader readers[] = {
      {"deform_alloc", "",
       words_of(shaders::k_deform_alloc_spirv, shaders::k_deform_alloc_spirv_size),
       k_rests_operations},
      {"clas_records", "records_main",
       words_of(shaders::k_clas_records_spirv, shaders::k_clas_records_spirv_size),
       k_rests_operations},
      {"deform_alloc_trail", "",
       words_of(shaders::k_deform_alloc_trail_spirv, shaders::k_deform_alloc_trail_spirv_size),
       k_rests_operations + k_trail_operations},
      {"clas_records_trail", "records_main",
       words_of(shaders::k_clas_records_trail_spirv, shaders::k_clas_records_trail_spirv_size),
       k_rests_operations + k_trail_operations}};
  for (const Reader& reader : readers) {
    CAPTURE(reader.name);
    const ArithmeticCount count = count_arithmetic(reader.words, reader.entry);
    REQUIRE(count.ok);
    CHECK(count.exact >= reader.least);
    CHECK(count.inexact_feeds == 0);
  }
}
