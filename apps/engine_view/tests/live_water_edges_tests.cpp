// End to end: a live domain's edge kinds from the scene (roadmap W279;
// docs/subsystems/water_live.md, "An edge's kind"). A dam break on a flat floor, its water standing
// against the north edge, offscreen: once the break's fall reaches that edge its cells' flow points
// in, so an `Outflow` edge (W229) closes to it and the domain holds no more water than it started
// with, while the same scene's `open_north: true`, read as `Open`, copies the inward flow into its
// ghost and takes water in from nothing. A build without the live capability refuses the scene at
// the load, which is what the case checks there.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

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
  Run run;
  run.exit_code = view_test::run_program(exe, args, run.output);
  return run;
}

// The summary line: the last line of output that is a JSON object. Named only by the live half, a
// discarded branch where the capability is off, so marked: Clang refuses a function referenced and
// never emitted (-Wunneeded-internal-declaration).
[[maybe_unused]] bool summary_of(const Run& run, JsonValue& out) {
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

[[maybe_unused]] f64 number(const JsonValue& block, const char* key) {
  const JsonValue* found = block.find(key);
  f64 out = -1.0;
  if (found == nullptr || !found->get_f64(out)) return -1.0;
  return out;
}

// A flat plain 40 m a side at height 0 (the reader refuses a scene with nothing to draw), and a
// live domain of 0.25 m cells from (-6, -2), 12 m by 4 m, its floor flat at its datum, water
// standing 0.2 m deep over its north half (z from 0 to 2) against the north edge, which is the
// caller's text.
std::string dam_scene(const char* north) {
  char text[2048];
  std::snprintf(text, sizeof text,
                R"({"format": "engine.scene.v1", "name": "live water edge kinds",
  "terrain": {"size": 161, "extent": 40, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "live_water": [{"name": "dam", "tier": "Live", "origin": [-6, -0.5, -2],
    "size": [12, 4], "cell_m": 0.25, "manning": 0.04,
    "water": [{"min": [0, 2], "max": [12, 4], "level_m": 0.2}]%s}]})",
                north);
  return text;
}

}  // namespace

// Read as a value, never by a preprocessor line: the switch is defined 0 or 1 for this target.
constexpr bool k_live = ENGINE_VIEW_WATER_LIVE != 0;

// The live half is written in the case, never in a helper (live_water_view_tests.cpp says why).
TEST_CASE("engine-view: a scene's outflow-only edge takes nothing in where an open one does") {
  const test::TempDir tmp("live_water_edges");
  const std::string outflow = tmp.file("outflow.json");
  const std::string open = tmp.file("open.json");
  REQUIRE(io::write_file(outflow, dam_scene(R"(, "north": {"kind": "Outflow"})")) ==
          io::Status::Ok);
  // Written as a scene before LiveWater version 4 wrote it: the flag reads as an open edge.
  REQUIRE(io::write_file(open, dam_scene(R"(, "open_north": true, "open_south": false)")) ==
          io::Status::Ok);
  const std::vector<std::string> view = {"--offscreen", "--frames", "300", "--width",
                                         "64",          "--height", "36",  "--audio",
                                         "off",         "--scene"};
  std::vector<std::string> args = view;
  args.push_back(outflow);
  const Run run = run_view(args);
  if constexpr (!k_live) {  // the capability off: the scene is refused at the load
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {  // no device here (a container, a machine with no driver)
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), run.output);
    CHECK(number(*block, "ticks_stepped") == 300.0);
    CHECK(number(*block, "overruns") == 0.0);
    const f64 bound = number(*block, "account_bound_m3");
    const f64 start = number(*block, "volume_m3_tick0");
    const f64 out = number(*block, "open_out_m3");
    // The north edge is reported, and what crossed it went out: nothing came in through it, so the
    // domain holds no more than tick 0's water, to the account's bound.
    CHECK(std::string(block->find("open_edges")->as_string()).empty());  // outflow-only, not open
    const JsonValue* edges = block->find("edges");
    REQUIRE((edges != nullptr && edges->is_array() && edges->size() == 1));
    CHECK(std::string((*edges)[0].find("edge")->as_string()) == "north");
    CHECK(number((*edges)[0], "out_m3") == out);
    CHECK(out >= -bound);
    // A missing key or a null reads as -1, under any bound.
    REQUIRE(view_test::is_number(block->find("volume_m3")));
    REQUIRE(view_test::is_number(block->find("account_drift_m3")));
    CHECK(number(*block, "volume_m3") <= start + bound);
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= bound);
    MESSAGE("outflow-only: tick 0 " << start << " held " << number(*block, "volume_m3") << " out "
                                    << out << " bound " << bound);

    // The same dam with the north edge open (read from version 2's flag): its copied ghost carries
    // the break's inward flow, and water comes in from nothing, far more than the bound could hide.
    args = view;
    args.push_back(open);
    const Run opened = run_view(args);
    REQUIRE_MESSAGE(opened.exit_code == 0, opened.output);
    JsonValue second;
    REQUIRE_MESSAGE(summary_of(opened, second), opened.output);
    const JsonValue* block2 = second.find("live_water");
    REQUIRE_MESSAGE((block2 != nullptr && block2->is_object()), opened.output);
    CHECK(std::string(block2->find("open_edges")->as_string()) == "north");
    const f64 bound2 = number(*block2, "account_bound_m3");
    const f64 out2 = number(*block2, "open_out_m3");
    CHECK(number(*block2, "volume_m3_tick0") == start);
    CHECK(out2 < -100.0 * bound2);
    CHECK(number(*block2, "volume_m3") > start + 100.0 * bound2);
    REQUIRE(view_test::is_number(block2->find("account_drift_m3")));
    CHECK(std::fabs(number(*block2, "account_drift_m3")) <= bound2);
    MESSAGE("open: tick 0 " << start << " held " << number(*block2, "volume_m3") << " out " << out2
                            << " bound " << bound2);
  }
}
