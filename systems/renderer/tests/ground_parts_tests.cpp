// The layered ground by its parts (roadmap R384; docs/experiments/resolve-build-up-ladder.md, "The
// layered ground by its parts"). Bit 30 of the resolve's diagnose word
// (`gfx::k_resolve_diagnose_ground_parts`) with a code in bits 17 to 19 folds one of the layered
// ground's parts (its blend, detail, projection or lattice tiles, two or all four) out at the
// driver, and only in the measurement module `visibility_resolve_rt_terrain_stochastic_parts`,
// which a flight swaps in by a `--shaders` manifest. Nothing here opens a device: the first case
// holds the word's plumbing for every code, the second that the folds are compiled into that
// module alone, so every module the engine draws is the text it was, that the field's bits have no
// other reader in that module, and that the shader's values are the C++ word's; the third holds the
// same of the field's last code, R224's count of the bounce's read (gi-cache-read.md, "R224: a
// pixel's read counted"), whose device case is in gi_cache_tests.cpp.
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

std::vector<std::string> read_lines(const std::string& path) {
  std::vector<std::string> lines;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line))
    lines.push_back(line);
  return lines;
}

bool starts_with_directive(const std::string& line, const char* directive) {
  const std::size_t first = line.find_first_not_of(" \t");
  return first != std::string::npos &&
         line.compare(first, std::string(directive).size(), directive) == 0;
}

}  // namespace

// Where the resolve traces shadows each part's word (the bit and its code) reaches the word the
// pipelines are made with, alone and with every other measurement bit; under the maps and on the
// direct path it does not; a bit that is no measurement's (26) is still left out; and no sweep term
// carries bit 30. Fails if the renderer's mask leaves the bit out (the flight's folds would then be
// the word 0's program).
TEST_CASE("renderer: the layered ground's parts reach the resolve's word, never the sweep's") {
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.resolve.diagnose=0"); }
  } restore;
  ResolvedSettings traced;
  traced.shadows = true;
  ResolvedSettings maps;  // the cascaded maps: no traced shadows
  ResolvedSettings direct;
  direct.shadows = true;
  direct.direct = true;
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=0"));
  const u32 base = resolve_diagnose_of(traced);
  CHECK((base & gfx::k_resolve_diagnose_ground_parts) == 0u);
  for (const u32 part :
       {gfx::k_resolve_ground_part_blend, gfx::k_resolve_ground_part_detail,
        gfx::k_resolve_ground_part_projection, gfx::k_resolve_ground_part_tiles,
        gfx::k_resolve_ground_part_projection_tiles, gfx::k_resolve_ground_part_all,
        gfx::k_resolve_ground_part_read_count}) {  // R224's count rides the same field
    const u32 word = gfx::resolve_diagnose_ground_word(part);
    INFO("part " << part << ", word " << word);
    const u32 code = (word & gfx::k_resolve_diagnose_ground_part_field) >>
                     gfx::k_resolve_diagnose_ground_part_shift;
    CHECK(code == part);
    REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=" + std::to_string(word)));
    CHECK(resolve_diagnose_of(traced) == (base | word));
    CHECK((resolve_diagnose_of(maps) & gfx::k_resolve_diagnose_ground_parts) == 0u);
    CHECK(resolve_diagnose_of(direct) == 0u);
  }
  const u32 every = gfx::k_resolve_diagnose_ground_parts | gfx::k_resolve_diagnose_measure;
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=" + std::to_string(every)));
  CHECK((resolve_diagnose_of(traced) & every) == every);
  REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=67108864"));  // bit 26
  CHECK(resolve_diagnose_of(traced) == base);
  const bool past_the_word = tunables::apply_overrides("renderer.resolve.diagnose=2147483648");
  CHECK_FALSE(past_the_word);  // bit 31: over the tunable's range
  for (const u32 term : gfx::k_resolve_sweep_terms)
    CHECK((term & gfx::k_resolve_diagnose_ground_parts) == 0u);
}

// The folds are compiled into the measurement module alone: in terrain_material.slang every line
// that names a part sits inside `#ifdef TERRAIN_PARTS_OUT`, and of the shader sources only the
// parts module defines it, so the preprocessor hands slangc every other module's text as it was.
// The values the shader tests are the C++ word's. Reads the source tree, so a packaged run
// without one says so and passes nothing.
TEST_CASE("renderer: the layered ground's parts are compiled into the measurement module alone") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  const std::string terrain = dir + "/terrain_material.slang";
  if (!test::path_exists(terrain)) {
    MESSAGE("no shader sources here (" << terrain << "): nothing to read");
    return;
  }
  const std::vector<std::string> lines = read_lines(terrain);
  REQUIRE(!lines.empty());
  // Depth of the conditional blocks, and at which depth a TERRAIN_PARTS_OUT block opened (0: none).
  int depth = 0;
  int parts_depth = 0;
  int naming = 0;
  int outside = 0;
  u32 values_found = 0;
  const struct {
    const char* name;
    u32 value;
  } k_values[] = {
      {"k_terrain_parts_on = ", gfx::k_resolve_diagnose_ground_parts},
      {"k_terrain_part_shift = ", gfx::k_resolve_diagnose_ground_part_shift},
      {"k_terrain_part_blend = ", gfx::k_resolve_ground_part_blend},
      {"k_terrain_part_detail = ", gfx::k_resolve_ground_part_detail},
      {"k_terrain_part_projection = ", gfx::k_resolve_ground_part_projection},
      {"k_terrain_part_tiles = ", gfx::k_resolve_ground_part_tiles},
      {"k_terrain_part_projection_tiles = ", gfx::k_resolve_ground_part_projection_tiles},
      {"k_terrain_part_all = ", gfx::k_resolve_ground_part_all}};
  for (const std::string& line : lines) {
    if (starts_with_directive(line, "#if")) {
      ++depth;
      if (line.find("TERRAIN_PARTS_OUT") != std::string::npos && parts_depth == 0)
        parts_depth = depth;
      continue;
    }
    if (starts_with_directive(line, "#endif")) {
      if (depth == parts_depth) parts_depth = 0;
      --depth;
      continue;
    }
    const bool names = line.find("terrain_part") != std::string::npos;
    if (!names) continue;
    ++naming;
    if (parts_depth == 0) {
      ++outside;
      MESSAGE("outside #ifdef TERRAIN_PARTS_OUT: " << line);
    }
    for (const auto& v : k_values) {
      const std::size_t at = line.find(v.name);
      if (at == std::string::npos) continue;
      const std::string value = line.substr(at + std::string(v.name).size());
      INFO(std::string(v.name));
      CHECK(std::stoul(value) == v.value);
      ++values_found;
    }
  }
  CHECK(depth == 0);
  CHECK(naming >= 16);  // the eight values, the two functions and the eight folds
  CHECK(outside == 0);
  CHECK(values_found == 8u);
  // The code's three bits are the water's measurement bits: in visibility_resolve.slang every test
  // of them stands inside `#ifdef RESOLVE_WATER`, which the parts module refuses (#error), so in
  // the one module that reads the code they mean nothing else.
  const std::vector<std::string> resolve = read_lines(dir + "/visibility_resolve.slang");
  REQUIRE(!resolve.empty());
  std::vector<bool> water_blocks;  // per open conditional: was it `#ifdef RESOLVE_WATER`?
  int field_reads = 0;
  int field_reads_dry = 0;
  for (const std::string& line : resolve) {
    if (starts_with_directive(line, "#if")) {
      water_blocks.push_back(starts_with_directive(line, "#ifdef RESOLVE_WATER"));
      continue;
    }
    if (starts_with_directive(line, "#endif")) {
      if (!water_blocks.empty()) water_blocks.pop_back();
      continue;
    }
    const bool reads = line.find("diagnosed(k_diagnose_water_pixels)") != std::string::npos ||
                       line.find("diagnosed(k_diagnose_wet)") != std::string::npos ||
                       line.find("diagnosed(k_diagnose_open_sea)") != std::string::npos;
    if (!reads) continue;
    ++field_reads;
    bool under_water = false;
    for (const bool water : water_blocks)
      under_water = under_water || water;
    if (!under_water) {
      ++field_reads_dry;
      MESSAGE("a field bit read outside #ifdef RESOLVE_WATER: " << line);
    }
  }
  CHECK(field_reads >= 3);
  CHECK(field_reads_dry == 0);
  // Of the shader sources, only the parts module defines TERRAIN_PARTS_OUT.
  std::vector<std::string> defining;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    for (const std::string& line : read_lines(entry.path().string())) {
      if (starts_with_directive(line, "#define") &&
          line.find("TERRAIN_PARTS_OUT") != std::string::npos)
        defining.push_back(entry.path().filename().string());
    }
  }
  REQUIRE(defining.size() == 1u);
  CHECK(defining[0] == "visibility_resolve_rt_terrain_stochastic_parts.slang");
}

// R224 (docs/experiments/gi-cache-read.md, "R224: a pixel's read counted"): the field's last code
// counts the bounce's read. In every shader source each line that names the count sits inside
// `#ifdef TERRAIN_PARTS_OUT`, which the case above holds to the parts module alone, so every other
// module's text is what it was without the count; the walk's five sums are each added to once; the
// shader's word, shifts and caps are the C++ side's; and a word packed as the shader packs it is
// read back field by field. No device.
TEST_CASE("renderer: the bounce's read is counted in the measurement module alone") {
  // The word's layout, both ends: a whole ladder on two faces, and every field at its cap.
  const auto packed = [](u32 probes, u32 hits, u32 first, u32 second, u32 empty) {
    const u32 word =
        probes | (hits << gfx::k_gi_count_hits_shift) | (first << gfx::k_gi_count_first_shift) |
        (second << gfx::k_gi_count_second_shift) | (empty << gfx::k_gi_count_empty_shift);
    REQUIRE(word < (1u << 24));
    return gfx::gi_read_count_of(static_cast<u8>(word & 255u), static_cast<u8>((word >> 8) & 255u),
                                 static_cast<u8>(word >> 16));
  };
  const gfx::GiReadCount young = packed(64, 21, 4, 3, 2);
  CHECK(young.probes == 64u);
  CHECK(young.hits == 21u);
  CHECK(young.first == 4u);
  CHECK(young.second == 3u);
  CHECK(young.empty == 2u);
  CHECK(young.faces() == 2u);
  CHECK(young.levels() == 7u);
  CHECK(young.trips() == 12u);  // five levels that hit at two reads, two empty ones at one
  CHECK_FALSE(young.capped());
  CHECK(packed(127, 0, 1, 0, 0).capped());
  CHECK(packed(0, 127, 1, 0, 0).capped());
  CHECK(packed(0, 0, 7, 0, 0).capped());
  CHECK(packed(0, 0, 1, 7, 0).capped());
  CHECK(packed(0, 0, 1, 0, 15).capped());
  CHECK(gfx::gi_read_count_of(0, 0, 0).faces() == 0u);

  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists(dir + "/gi_cache.slang")) {
    MESSAGE("no shader sources here (" << dir << "): nothing to read");
    return;
  }
  const struct {
    const char* name;
    u32 value;
  } k_values[] = {{"k_gi_count_word = ", gfx::k_resolve_diagnose_read_count},
                  {"k_gi_count_hits_shift = ", gfx::k_gi_count_hits_shift},
                  {"k_gi_count_first_shift = ", gfx::k_gi_count_first_shift},
                  {"k_gi_count_second_shift = ", gfx::k_gi_count_second_shift},
                  {"k_gi_count_empty_shift = ", gfx::k_gi_count_empty_shift},
                  {"k_gi_count_probes_cap = ", gfx::k_gi_count_probes_cap},
                  {"k_gi_count_levels_cap = ", gfx::k_gi_count_levels_cap},
                  {"k_gi_count_empty_cap = ", gfx::k_gi_count_empty_cap}};
  const char* const k_sums[] = {"++g_gi_count_faces;",  "++g_gi_count_probes;",
                                "++g_gi_count_hits;",   "++g_gi_count_first;",
                                "++g_gi_count_second;", "++g_gi_count_empty;"};
  u32 values_found = 0;
  u32 added[6] = {};
  u32 returned = 0;  // `fs_resolve` hands the codes out in one place
  u32 outside = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    const std::string file = entry.path().filename().string();
    int depth = 0;
    int parts_depth = 0;  // the depth a TERRAIN_PARTS_OUT block opened at, 0 for none
    for (const std::string& line : read_lines(entry.path().string())) {
      if (starts_with_directive(line, "#if")) {
        ++depth;
        if (starts_with_directive(line, "#ifdef TERRAIN_PARTS_OUT") && parts_depth == 0)
          parts_depth = depth;
        continue;
      }
      if (starts_with_directive(line, "#endif")) {
        if (depth == parts_depth) parts_depth = 0;
        --depth;
        continue;
      }
      // An #else of the block is the other modules' text.
      if (starts_with_directive(line, "#el") && depth == parts_depth) parts_depth = 0;
      // `gi_count` alone is the cache's own cell count (`ResolveParams::gi_count`), everywhere.
      const bool names = line.find("k_gi_count_") != std::string::npos ||
                         line.find("g_gi_count_") != std::string::npos ||
                         line.find("gi_count_codes") != std::string::npos ||
                         line.find("gi_count_hits_before") != std::string::npos ||
                         line.find("gi_counting") != std::string::npos;
      if (!names) continue;
      if (parts_depth == 0) {
        ++outside;
        MESSAGE("outside #ifdef TERRAIN_PARTS_OUT: " << file << ": " << line);
      }
      for (const auto& v : k_values) {
        const std::size_t at = line.find(v.name);
        if (at == std::string::npos) continue;
        INFO(std::string(v.name));
        CHECK(std::stoul(line.substr(at + std::string(v.name).size())) == v.value);
        ++values_found;
      }
      for (u32 i = 0; i < 6; ++i)
        added[i] += line.find(k_sums[i]) != std::string::npos ? 1u : 0u;
      returned += line.find("return gi_count_codes()") != std::string::npos ? 1u : 0u;
    }
    INFO(file);
    CHECK(depth == 0);
  }
  CHECK(outside == 0u);
  CHECK(values_found == 8u);
  for (u32 i = 0; i < 6; ++i) {
    INFO(std::string(k_sums[i]));
    CHECK(added[i] == 1u);
  }
  CHECK(returned == 1u);
}

// R430 (docs/experiments/gi-cache-read.md, "R430: a level's corners read together"): however many
// corners are asked for together, one loop sums them, so the forms cannot drift apart in how they
// weigh a corner. In gi_cache.slang the walk over the eight corners, the weight and the first sum
// are each written once, and in the function that reads a level; the form is the specialization
// constant the C++ side names, declared once in all the shader sources; and the measurement module
// that counts the read takes form 0, whose probes and hits are the ones it counts. No device.
TEST_CASE("renderer: a level's corners are summed by one loop, however many are read together") {
  const std::string dir =
      test::data_path(ENGINE_SOURCE_DIR "/domain/gfx/shaders", "domain/gfx/shaders");
  if (!test::path_exists(dir + "/gi_cache.slang")) {
    MESSAGE("no shader sources here (" << dir << "): nothing to read");
    return;
  }
  const char* const k_once[] = {"for (uint corner = 0u; corner < 8u; ++corner)",
                                "lerp(1.0 - f, f, float3(o))", "out.sum += mean * c;",
                                "out.weight += w;", "if (samples == 0u) continue;"};
  u32 in_file[5] = {};
  u32 in_read[5] = {};
  bool reading = false;  // inside `gi_read_level`
  bool parts = false;    // inside the constant's `#ifdef TERRAIN_PARTS_OUT`
  u32 fixed_in_parts = 0;
  u32 fixed_elsewhere = 0;
  for (const std::string& line : read_lines(dir + "/gi_cache.slang")) {
    if (line.compare(0, 26, "GiLevelRead gi_read_level(") == 0) reading = true;
    if (starts_with_directive(line, "#ifdef TERRAIN_PARTS_OUT")) parts = true;
    if (starts_with_directive(line, "#el") || starts_with_directive(line, "#endif")) parts = false;
    for (u32 i = 0; i < 5; ++i) {
      if (line.find(k_once[i]) == std::string::npos) continue;
      ++in_file[i];
      in_read[i] += reading ? 1u : 0u;
    }
    if (line.find("static const uint k_gi_corners = 0u;") != std::string::npos)
      ++(parts ? fixed_in_parts : fixed_elsewhere);
    if (reading && line == "}") reading = false;
  }
  for (u32 i = 0; i < 5; ++i) {
    INFO(std::string(k_once[i]));
    CHECK(in_file[i] == 1u);
    CHECK(in_read[i] == 1u);
  }
  CHECK(fixed_in_parts == 1u);
  CHECK(fixed_elsewhere == 0u);

  const std::string constant =
      "[vk::constant_id(" + std::to_string(gfx::k_spec_gi_corners) + ")]";
  // The width whose text the frame's modules hold is the header's, and no module here asks for
  // another: each width costs its text in every module that reads the cache.
  const std::string width_line =
      "#define GI_CORNERS_WIDTHS " + std::to_string(gfx::k_gi_corners_width);
  u32 widths = 0;
  u32 declared = 0;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().extension() != ".slang") continue;
    for (const std::string& line : read_lines(entry.path().string())) {
      if (line.find("#define GI_CORNERS_WIDTHS") != std::string::npos) {
        ++widths;
        CHECK(line == width_line);
      }
      if (line.find(constant) == std::string::npos) continue;
      ++declared;
      CHECK(line.find("const uint k_gi_corners = 0u;") != std::string::npos);
    }
  }
  CHECK(widths == 1u);
  CHECK(declared == 1u);
}
