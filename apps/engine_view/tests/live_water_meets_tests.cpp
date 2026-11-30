// End to end: a live domain beside the scene's baked water (roadmap W223; W213;
// docs/subsystems/water_live.md, "Beside baked water"). A flat plain with a straight brook drawn
// baked along it, and a live domain beside the brook, offscreen: the domain may stand right up to
// the brook's drawn sheet and is refused a cell over it. A build without the live capability or
// without the water capability refuses the scene at the load, which is what the case checks there.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run run_view(const std::vector<std::string>& args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  Run run;
  const auto start = std::chrono::steady_clock::now();
  run.exit_code = view_test::run_program(
      std::span<const std::string_view>(argv.data(), argv.size()), run.output);
  MESSAGE("engine-view ran "
          << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()
          << " s");
  return run;
}

// The summary line: the last line of output that is a JSON object.
bool summary_of(const Run& run, JsonValue& out) {
  usize end = run.output.size();
  while (end > 0) {
    usize begin = run.output.find_last_of('\n', end - 1);
    begin = begin == std::string::npos ? 0 : begin + 1;
    const std::string line = run.output.substr(begin, end - begin);
    if (!line.empty() && line[0] == '{' && parse_json(line, out).ok && out.is_object()) return true;
    if (begin == 0) break;
    end = begin - 1;
  }
  return false;
}

f64 number(const JsonValue& block, const char* key) {
  const JsonValue* found = block.find(key);
  f64 out = -1.0;
  if (found == nullptr || !found->get_f64(out)) return -1.0;
  return out;
}

// The scene: a flat plain 40 m a side at height 0 (0.25 m lattice), a brook along world x at
// z = 3 whose level stands 0.2 m over it with a wet reach of 1 m either side (so its sheet, the wet
// reach and the half metre under the bank, ends at z = 1.5) and a bankfull width of 6 m (W211's
// rule reached 3 m from the line, to z = 0), and a live domain of 0.25 m cells
// from (-6, -2) whose extent along z is `size_z` and whose `edges` are the block's own text.
std::string meets_scene(f64 size_z, const char* edges) {
  char text[4096];
  std::snprintf(text, sizeof text,
                R"({"format": "engine.scene.v1", "name": "live water meets a brook",
  "terrain": {"size": 161, "extent": 40, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water_channels": [{"name": "brook",
    "points": [[-16, 0.2, 3], [0, 0.2, 3], [16, 0.2, 3]],
    "width_m": [6, 6, 6], "depth_m": [0.2, 0.2, 0.2], "slope": [0.0001, 0.0001, 0.0001],
    "discharge_m3s": [0.2, 0.2, 0.2], "speed_mps": [0.5, 0.5, 0.5],
    "froude": [0.357, 0.357, 0.357], "wet_left_m": [1, 1, 1], "wet_right_m": [1, 1, 1],
    "flags": [0, 0, 0]}],
  "live_water": {"name": "pool", "tier": "Live", "origin": [-6, -0.5, -2],
    "size": [12, %.2f], "cell_m": 0.25, "manning": 0.04, "bed_from_ground": true%s}})",
                size_z, edges);
  return text;
}

}  // namespace

#if ENGINE_VIEW_WATER_LIVE && ENGINE_VIEW_WATER
constexpr bool k_live_and_baked = true;  // the scene names both blocks
#else
constexpr bool k_live_and_baked = false;
#endif

// The live half of each case is written in the case, never in a helper (live_water_view_tests.cpp
// says why: a helper only one configuration calls is one Clang refuses in the other).
TEST_CASE("engine-view: a live domain stands right up to a brook's drawn water, not over it") {
  const test::TempDir tmp("live_water_meets_edge");
  const std::string against = tmp.file("against.json");
  const std::string over = tmp.file("over.json");
  // 3.5 m along z: the domain's north edge at z = 1.5, the sheet's edge. 3.75 m: its last row of
  // centres (z = 1.625) is under the sheet.
  REQUIRE(io::write_file(against, meets_scene(3.5, "")) == io::Status::Ok);
  REQUIRE(io::write_file(over, meets_scene(3.75, "")) == io::Status::Ok);
  const Run run = run_view({"--scene", against, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {  // either capability off: the scene is refused at the load
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {  // no device here (a container, a machine with no driver)
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), run.output);
    CHECK(std::string(block->find("tier")->as_string()) == "live");
    CHECK(number(*block, "ticks_stepped") == 4.0);
    // The rough footprint (the bankfull half-width, 3 m) reaches the domain's rows from z = 0, so
    // they were asked: 48 cells a row, 6 rows. W211's rule refused this domain on that footprint.
    CHECK(number(*block, "baked_cells_asked") == 288.0);
    MESSAGE("against the brook: the rule asked " << number(*block, "baked_cells_asked")
                                                 << " cells in " << number(*block, "baked_check_ms")
                                                 << " ms");
    const Run refused = run_view({"--scene", over, "--offscreen", "--frames", "4", "--width", "64",
                                  "--height", "36", "--audio", "off"});
    CHECK(refused.exit_code == 1);
    CHECK_MESSAGE(refused.output.find("baked water channel \"brook\" cover the same ground") !=
                      std::string::npos,
                  refused.output);
    CHECK_MESSAGE(refused.output.find("world (-5.875, 1.625)") != std::string::npos,
                  refused.output);
  }
}
