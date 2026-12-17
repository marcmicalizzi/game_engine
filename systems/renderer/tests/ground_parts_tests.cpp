// The layered ground by its parts (roadmap R384; docs/experiments/resolve-build-up-ladder.md, "The
// layered ground by its parts"). Four measurement bits of the resolve's diagnose word
// (`gfx::k_resolve_diagnose_ground_parts`) fold the layered ground's blend, detail, projection and
// lattice tiles out at the driver, and only in the measurement module
// `visibility_resolve_rt_terrain_stochastic_parts`, which a flight swaps in by a `--shaders`
// manifest. Nothing here opens a device: the first case holds the word's plumbing, the second that
// the folds are compiled into that module alone, so that every module the engine draws is the text
// it was with them off, and that the shader's four values are the C++ word's.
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
  while (std::getline(in, line)) lines.push_back(line);
  return lines;
}

bool starts_with_directive(const std::string& line, const char* directive) {
  const std::size_t first = line.find_first_not_of(" \t");
  return first != std::string::npos && line.compare(first, std::string(directive).size(),
                                                    directive) == 0;
}

}  // namespace

// Where the resolve traces shadows each part's bit reaches the word the pipelines are made with,
// alone and with every other measurement bit; under the maps and on the direct path it does not;
// a bit of the word that is no measurement's (26) is still left out; and the sweep never steps
// through a part, since its run-time word holds bits 0 to 21 alone. Fails if the renderer's mask
// leaves the parts out (the flight's folds would then be the word 0's program).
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
       {gfx::k_resolve_diagnose_ground_blend, gfx::k_resolve_diagnose_ground_detail,
        gfx::k_resolve_diagnose_ground_projection, gfx::k_resolve_diagnose_ground_tiles}) {
    INFO("part " << part);
    REQUIRE(tunables::apply_overrides("renderer.resolve.diagnose=" + std::to_string(part)));
    CHECK(resolve_diagnose_of(traced) == (base | part));
    CHECK((resolve_diagnose_of(maps) & part) == 0u);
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
// The four values the shader tests are the C++ word's. Reads the source tree, so a packaged run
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
  } k_values[] = {{"k_terrain_part_blend = ", gfx::k_resolve_diagnose_ground_blend},
                  {"k_terrain_part_detail = ", gfx::k_resolve_diagnose_ground_detail},
                  {"k_terrain_part_projection = ", gfx::k_resolve_diagnose_ground_projection},
                  {"k_terrain_part_tiles = ", gfx::k_resolve_diagnose_ground_tiles}};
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
    const bool names = line.find("terrain_part_out(") != std::string::npos ||
                       line.find("k_terrain_part_") != std::string::npos;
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
  CHECK(naming >= 12);  // the four values, the test and the eight folds
  CHECK(outside == 0);
  CHECK(values_found == 4u);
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
