// A shader whose arithmetic must be exact says so in its SPIR-V (docs/subsystems/gfx.md, "Exact
// arithmetic"; R237): the compiled modules read for NoContraction wherever a shader claims it. No
// device. This holds the operations and their order, not the bits: Vulkan leaves the direction of a
// rounding and a denormal's fate to the device. The bits are held on the card, by
// clas_records_tests.cpp and world_eye_tests.cpp, for the devices they are run on.
#include "spirv_exact.h"

#include <core/base/types.h>
#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cstring>
#include <shaders/clas_records.spv.h>
#include <shaders/clas_records_cache_keyed.spv.h>
#include <shaders/clas_records_cache_keyed_runs.spv.h>
#include <shaders/clas_records_field_out.spv.h>
#include <shaders/clas_records_trail.spv.h>
#include <shaders/clas_records_trail_field_out.spv.h>
#include <shaders/exact_probe.spv.h>
#include <span>
#include <string>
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
  for (const u32 id : exact)
    push(71, std::vector<u32>{id, 42u});       // OpDecorate NoContraction
  push(54, std::vector<u32>{2u, 1u, 0u, 3u});  // OpFunction
  for (const std::vector<u32>& instruction : body) {
    push(instruction[0], std::span<const u32>(instruction).subspan(1));
  }
  push(56, {});  // OpFunctionEnd
  return words;
}

// Every module of domain/gfx this build made, from the build's own list (`shaders/manifest.json`),
// so a module added tomorrow is read tomorrow. Only domain/gfx's: they are what this test's target
// links, so their files are this build's, where another module's may be an older one's. False where
// there is no list, which is a test bundle.
template <typename Visit>
bool each_built_module(const Visit& visit) {
  const std::string path = test::data_path(ENGINE_SHADER_MANIFEST, "shaders/manifest.json");
  if (!test::path_exists(path)) return false;
  std::string text;
  REQUIRE(io::read_file(path, text) == io::Status::Ok);
  JsonValue root;
  REQUIRE(parse_json(text, root).ok);
  const JsonValue* listed = root.find("shaders");
  REQUIRE((listed != nullptr && listed->is_array()));
  for (usize i = 0; i < listed->size(); ++i) {
    const JsonValue* name = (*listed)[i].find("name");
    const JsonValue* spirv = (*listed)[i].find("spirv");
    REQUIRE((name != nullptr && name->is_string() && spirv != nullptr && spirv->is_string()));
    const std::string module_name(name->as_string());
    const std::string file(spirv->as_string());
    if (file.find("/shaders/gfx/") == std::string::npos) continue;
    CAPTURE(module_name);
    std::string bytes;
    REQUIRE(io::read_file(file, bytes) == io::Status::Ok);
    std::vector<u32> words(bytes.size() / 4);
    REQUIRE_FALSE(words.empty());
    std::memcpy(words.data(), bytes.data(), words.size() * 4);
    visit(module_name, std::span<const u32>(words));
  }
  return true;
}

// `keep_key` (clas_records.slang) against `gfx::rt_keep_key`: three axes of three products and
// three sums, the squared distance's three and two, the radius's two.
constexpr u32 k_key_operations = 3 * (3 + 3) + 3 + 2 + 2;
// What may feed the key undecorated: `relative_axis`'s last subtraction on each axis, which has the
// keyword and so nothing.
constexpr u32 k_key_bare_feeds = 3;

// One entry that keys an instance. The count finds a missing operation; the two walks find a wrong
// one, since every operation of the key takes from another or gives to it.
void check_keep_key(const std::string& name, const std::string& entry, std::span<const u32> words) {
  CAPTURE(name);
  CAPTURE(entry);
  const ArithmeticCount count = count_arithmetic(words, entry);
  REQUIRE(count.ok);
  MESSAGE(name << " " << entry << ": " << count.exact << " of " << count.arithmetic
               << " float operations exact, " << count.inexact_feeds << " that feed them not");
  CHECK(count.functions == 1);
  CHECK(count.exact >= k_key_operations);
  CHECK(count.inexact_feeds <= k_key_bare_feeds);
  CHECK(count.inexact_takes == 0);
  CHECK_FALSE(count.float_controls2);
}

}  // namespace

TEST_CASE("exact arithmetic: the reader counts a decoration, and an exact sum beside a bare one") {
  // %20 = %10 * %11; %21 = select(%12, %20, %13); %22 = %21 + %13. {opcode, type, result, ...}.
  const std::vector<std::vector<u32>> body = {
      {133u, 4u, 20u, 10u, 11u}, {169u, 4u, 21u, 12u, 20u, 13u}, {129u, 4u, 22u, 21u, 13u}};

  const std::vector<u32> both = {20u, 22u};
  const ArithmeticCount held = count_arithmetic(module_of(body, both), "main");
  REQUIRE(held.ok);
  CHECK(held.functions == 1);
  CHECK(held.arithmetic == 2);
  CHECK(held.exact == 2);
  CHECK(held.inexact_feeds == 0);
  CHECK(held.inexact_takes == 0);

  // The product left bare: the sum is still exact and what it takes is not, through the select.
  const std::vector<u32> sum_only = {22u};
  const ArithmeticCount leaking = count_arithmetic(module_of(body, sum_only), "main");
  REQUIRE(leaking.ok);
  CHECK(leaking.exact == 1);
  CHECK(leaking.inexact_feeds == 1);
  CHECK(leaking.inexact_takes == 0);

  // The sum left bare: nothing inexact feeds the product, and the sum takes it all the same.
  const std::vector<u32> product_only = {20u};
  const ArithmeticCount taken = count_arithmetic(module_of(body, product_only), "main");
  REQUIRE(taken.ok);
  CHECK(taken.exact == 1);
  CHECK(taken.inexact_feeds == 0);
  CHECK(taken.inexact_takes == 1);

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

  std::vector<std::string> names;
  REQUIRE(spirv_exact::entry_names(module_of(body, both), names));
  REQUIRE(names.size() == 1);
  CHECK(names[0] == "main");
}

TEST_CASE("exact arithmetic: exact.slang's operations are decorated, and `precise` marks nothing") {
  const std::span<const u32> probe =
      words_of(shaders::k_exact_probe_spirv, shaders::k_exact_probe_spirv_size);

  const ArithmeticCount exact = count_arithmetic(probe, "exact_main");
  REQUIRE(exact.ok);
  CHECK(exact.functions == 1);
  CHECK(exact.arithmetic == 3);
  CHECK(exact.exact == 3);
  CHECK(exact.inexact_feeds == 0);

  // Two products by one factor stay two: spirv-opt runs at -O2 before any driver does.
  const ArithmeticCount shared = count_arithmetic(probe, "shared_factor_main");
  REQUIRE(shared.ok);
  CHECK(shared.arithmetic == 3);
  CHECK(shared.exact == 3);

  // **The day this fails, the pinned Slang honours the keyword**, and every `precise` left in
  // domain/gfx/shaders starts to forbid what it only asked for: read
  // docs/experiments/exact-arithmetic-in-shaders.md for the list, and time the resolve before
  // taking the release.
  const ArithmeticCount keyword = count_arithmetic(probe, "keyword_main");
  REQUIRE(keyword.ok);
  CHECK(keyword.arithmetic == 2);
  CHECK(keyword.exact == 0);
}

TEST_CASE("exact arithmetic: the keep key is exact in every records module") {
  // The embedded four, which a test bundle has too. `ranges_main` and its cached twin are the two
  // entries that key an instance.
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
    check_keep_key(records.name, "ranges_main", records.words);
    check_keep_key(records.name, "ranges_cached_main", records.words);
  }
  // The keyed cache passes key an instance once more, for its structures' ranks (R190). Named here
  // and not left to the case below: the two modules are the tests' own, not of domain/gfx's list.
  const Module cache_keyed[] = {
      {"clas_records_cache_keyed", words_of(shaders::k_clas_records_cache_keyed_spirv,
                                            shaders::k_clas_records_cache_keyed_spirv_size)},
      {"clas_records_cache_keyed_runs",
       words_of(shaders::k_clas_records_cache_keyed_runs_spirv,
                shaders::k_clas_records_cache_keyed_runs_spirv_size)}};
  for (const Module& records : cache_keyed)
    check_keep_key(records.name, "cache_key_ranges_main", records.words);
}

TEST_CASE("exact arithmetic: the keep key is exact in every built module that has its entries") {
  // No list to keep: a module that compiles clas_records.slang has the two entries by name, and one
  // that keys the cache's overflow a third.
  u32 keyed = 0;
  const bool listed = each_built_module([&](const std::string& name, std::span<const u32> words) {
    std::vector<std::string> entries;
    REQUIRE(spirv_exact::entry_names(words, entries));
    bool keys = false;
    for (const std::string& entry : entries) {
      if (entry != "ranges_main" && entry != "ranges_cached_main" &&
          entry != "cache_key_ranges_main")
        continue;
      check_keep_key(name, entry, words);
      keys = true;
    }
    if (keys) ++keyed;
  });
  if (!listed) {
    MESSAGE("part skipped: no shaders/manifest.json here; the embedded four are the case above");
    return;
  }
  CHECK(keyed >= 4);
}
