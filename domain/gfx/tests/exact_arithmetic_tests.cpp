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
#include <shaders/exact_probe.spv.h>
#include <span>
#include <string_view>
#include <vector>

using namespace engine;
using spirv_exact::ArithmeticCount;
using spirv_exact::count_arithmetic;

namespace {

std::span<const u32> words_of(const unsigned char* bytes, usize size) {
  return std::span<const u32>(reinterpret_cast<const u32*>(bytes), size / 4);
}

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
  // `keep_key` (clas_records.slang) against `gfx::rt_keep_key`: three axes of three products and
  // three sums, the squared distance's three and two, the radius's two. `ranges_main` and its cached
  // twin are the two entries that key an instance.
  constexpr u32 k_key_operations = 3 * (3 + 3) + 3 + 2 + 2;
  struct Records {
    std::string_view name;
    std::span<const u32> words;
  };
  const Records modules[] = {
      {"clas_records", words_of(shaders::k_clas_records_spirv, shaders::k_clas_records_spirv_size)},
      {"clas_records_trail",
       words_of(shaders::k_clas_records_trail_spirv, shaders::k_clas_records_trail_spirv_size)},
      {"clas_records_field_out", words_of(shaders::k_clas_records_field_out_spirv,
                                          shaders::k_clas_records_field_out_spirv_size)},
      {"clas_records_trail_field_out",
       words_of(shaders::k_clas_records_trail_field_out_spirv,
                shaders::k_clas_records_trail_field_out_spirv_size)}};
  for (const Records& records : modules) {
    for (const std::string_view entry : {"ranges_main", "ranges_cached_main"}) {
      CAPTURE(records.name);
      CAPTURE(entry);
      const ArithmeticCount count = count_arithmetic(records.words, entry);
      REQUIRE(count.ok);
      MESSAGE(records.name << " " << entry << ": " << count.exact << " of " << count.arithmetic
                           << " float operations exact, " << count.inexact_feeds
                           << " that feed them not");
      CHECK(count.exact >= k_key_operations);
      CHECK_FALSE(count.float_controls2);
    }
  }
}
