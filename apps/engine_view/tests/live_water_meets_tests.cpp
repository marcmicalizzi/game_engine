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

// The summary line: the last line of output that is a JSON object. The two helpers are named only
// by the live half, a discarded branch where either capability is off, so they are marked: Clang
// refuses a function referenced and never emitted (-Wunneeded-internal-declaration).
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

// The scene: a flat plain 40 m a side at height 0 (0.25 m lattice), a brook along world x at
// z = 3 whose level stands 0.2 m over it with a wet reach of 1 m either side (so its sheet, the wet
// reach and the half metre under the bank, ends at z = 1.5) and a bankfull width of 6 m (W211's
// rule reached 3 m from the line, to z = 0), and a live domain of 0.25 m cells
// from (-6, -2) whose extent along z is `size_z` and whose `edges` are the block's own text.
std::string meets_scene(f64 size_z, const char* edges, const char* channels = "") {
  char text[6144];
  std::snprintf(text, sizeof text,
                R"({"format": "engine.scene.v1", "name": "live water meets a brook",
  "terrain": {"size": 161, "extent": 40, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water_channels": [{"name": "brook",
    "points": [[-16, 0.2, 3], [0, 0.2, 3], [16, 0.2, 3]],
    "width_m": [6, 6, 6], "depth_m": [0.2, 0.2, 0.2], "slope": [0.0001, 0.0001, 0.0001],
    "discharge_m3s": [0.2, 0.2, 0.2], "speed_mps": [0.5, 0.5, 0.5],
    "froude": [0.357, 0.357, 0.357], "wet_left_m": [1, 1, 1], "wet_right_m": [1, 1, 1],
    "flags": [0, 0, 0]}%s],
  "live_water": {"name": "pool", "tier": "Live", "origin": [-6, -0.5, -2],
    "size": [12, %.2f], "cell_m": 0.25, "manning": 0.04, "bed_from_ground": true%s}})",
                channels, size_z, edges);
  return text;
}

// The same plain and a domain of 0.25 m cells from (-6, -2) whose extent along z is `size_z`, its
// datum a metre down, beside the caller's baked water: `waters` the scene's `water_channels` or
// `water` member with its leading comma, `terrain` more of the terrain block's members (a hollow).
std::string waters_scene(f64 size_z, const char* waters, const char* terrain = "") {
  char text[6144];
  std::snprintf(text, sizeof text,
                R"({"format": "engine.scene.v1", "name": "live water meets baked water",
  "terrain": {"size": 161, "extent": 40, "seed": 1, "dune_height": 0, "dune_wavelength": 40%s}%s,
  "live_water": {"name": "pool", "tier": "Live", "origin": [-6, -1, -2],
    "size": [12, %.2f], "cell_m": 0.25, "manning": 0.04, "bed_from_ground": true}})",
                terrain, waters, size_z);
  return text;
}

// A square pond 2 m a side from (-1, 3) to (1, 5), its level 0.2 m over the plain; `wind` its own
// wind, m/s.
std::string pond(f64 wind) {
  char text[512];
  std::snprintf(text, sizeof text, R"(, "water": [{"name": "pond", "level_m": 0.2,
    "shape": {"polygon": [[-1, 0, 3], [1, 0, 3], [1, 0, 5], [-1, 0, 5]]}, "wind_follow": false,
    "wind_m_s": %.1f}])",
                wind);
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

TEST_CASE("engine-view: a live domain stands right up to a baked pond's outline, not over it") {
  // The host's answer for a body (water_live.md, "Beside baked water"): a square pond whose south
  // side is at z = 3. 5 m along z: the domain's north edge on that side. 5.25 m: its last row of
  // centres (z = 3.125) is in the pond from x = -0.875.
  const test::TempDir tmp("live_water_meets_pond");
  const std::string against = tmp.file("against.json");
  const std::string over = tmp.file("over.json");
  REQUIRE(io::write_file(against, waters_scene(5.0, pond(0.0).c_str())) == io::Status::Ok);
  REQUIRE(io::write_file(over, waters_scene(5.25, pond(0.0).c_str())) == io::Status::Ok);
  const Run run = run_view({"--scene", against, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), run.output);
    CHECK(number(*block, "ticks_stepped") == 4.0);
    CHECK(number(*block, "baked_cells_asked") > 0.0);  // the rough footprint reached it
    const Run refused = run_view({"--scene", over, "--offscreen", "--frames", "4", "--width", "64",
                                  "--height", "36", "--audio", "off"});
    CHECK(refused.exit_code == 1);
    CHECK_MESSAGE(
        refused.output.find("baked water body \"pond\" cover the same ground") != std::string::npos,
        refused.output);
    CHECK_MESSAGE(refused.output.find("world (-0.875, 3.125), the domain's cell (20, 20)") !=
                      std::string::npos,
                  refused.output);
  }
}

TEST_CASE("engine-view: a pond with a wind is drawn over its rim, and a domain there is refused") {
  // The swash's rim (water.md, "The mesh"): the same pond with a wind of 8 m/s draws rings past its
  // outline over the plain, so the domain that stood against the windless pond's side stands in
  // the rim's water.
  const test::TempDir tmp("live_water_meets_rim");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, waters_scene(5.0, pond(8.0).c_str())) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    CHECK(run.exit_code == 1);
    CHECK_MESSAGE(
        run.output.find("baked water body \"pond\" cover the same ground") != std::string::npos,
        run.output);
  }
}

TEST_CASE(
    "engine-view: an open pond with a swell and no wind is drawn over its rim, refused there") {
  // An open body's swell sizes the rim as a wind does (water.md, "The swell"): the square pond
  // opened, its level 0.1 m under the plain (so no sea past its outline), a swell of 0.5 m at 6 s
  // and no wind or tide. The domain against its south side stands in the rim's water.
  const test::TempDir tmp("live_water_meets_swell");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, waters_scene(5.0, R"(, "water": [{"name": "pond", "level_m": -0.1,
    "shape": {"polygon": [[-1, 0, 3], [1, 0, 3], [1, 0, 5], [-1, 0, 5]]}, "wind_follow": false,
    "open": true, "swell_height_m": 0.5, "swell_period_s": 6}])")) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    CHECK(run.exit_code == 1);
    CHECK_MESSAGE(
        run.output.find("baked water body \"pond\" cover the same ground") != std::string::npos,
        run.output);
  }
}

TEST_CASE("engine-view: a fill seeded outside the domain is refused where its flood reaches in") {
  // W213: a hollow in the plain 0.65 m deep at (0, 6), a body that fills it to 0.3 m under the
  // plain seeded at its middle, outside the domain, whose north edge at z = 5 stands over the
  // hollow's south side: the flood reaches in, and the domain is refused naming the fill.
  const test::TempDir tmp("live_water_meets_fill");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, waters_scene(7.0, R"(, "water": [{"name": "hollow",
    "level_m": -0.3, "shape": {"fill": {"seed": [0, 0, 6], "max_extent_m": 20}}}])",
                                             R"(, "basins": [{"center": [0, 6], "radius": 3.5,
    "depth": 0.65}])")) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    CHECK(run.exit_code == 1);
    CHECK_MESSAGE(
        run.output.find("baked water body \"hollow\" cover the same ground") != std::string::npos,
        run.output);
  }
}

TEST_CASE("engine-view: a channel's round end in another's water is drawn, and refused there") {
  // S108's round end (channel.h, `Channel::cap_head`): a rill heading south along x = 0 ends on
  // the brook's line, so its tail is round and its sheet reaches 3.5 m past that station, over
  // the brook's south bank to z = -0.5. The domain's north edge at z = 1 stands clear of the
  // brook's sheet (z = 1.5) and of a square end, and in the round one.
  const test::TempDir tmp("live_water_meets_join");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, meets_scene(3.0, "", R"(, {"name": "rill",
    "points": [[0, 0.2, 14], [0, 0.2, 3]],
    "width_m": [6, 6], "depth_m": [0.2, 0.2], "slope": [0.0001, 0.0001],
    "discharge_m3s": [0.5, 0.5], "speed_mps": [0.5, 0.5], "froude": [0.357, 0.357],
    "wet_left_m": [3, 3], "wet_right_m": [3, 3], "flags": [0, 0]})")) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    CHECK(run.exit_code == 1);
    CHECK_MESSAGE(
        run.output.find("baked water channel \"rill\" cover the same ground") != std::string::npos,
        run.output);
  }
}

TEST_CASE("engine-view: an open edge against the brook hands its outflow to it, counted") {
  // W223, part 2 (water_live.md, "An open edge meets the water beside it"): the domain against the
  // brook's sheet, its north edge open, a source of 0.5 m^3/s over two rows across its middle,
  // 1.5 m from the edge (a source against a transmissive edge draws water in through it, since the
  // copied ghost carries the inward flow the source drives). The water that crosses the edge is
  // reported under the brook's name, and the account closes.
  const test::TempDir tmp("live_water_meets_out");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, meets_scene(3.5, R"(, "open_north": true,
    "sources": [{"min": [0, 1.5], "max": [12, 2], "discharge_m3s": 0.5}])")) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "300", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    CHECK(run.output.find("its open north edge hands what crosses it to the baked channel "
                          "\"brook\" (48 of its 48 cells)") != std::string::npos);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), run.output);
    CHECK(number(*block, "ticks_stepped") == 300.0);
    CHECK(number(*block, "overruns") == 0.0);
    const JsonValue* edges = block->find("edges");
    REQUIRE((edges != nullptr && edges->is_array() && edges->size() == 1));
    const JsonValue& north = (*edges)[0];
    CHECK(std::string(north.find("edge")->as_string()) == "north");
    CHECK(std::string(north.find("meets")->as_string()) == "brook");
    CHECK(std::string(north.find("meets_kind")->as_string()) == "channel");
    CHECK(number(north, "cells_met") == 48.0);
    CHECK(number(north, "cells") == 48.0);
    // Water has crossed, all of it into the brook (the only open edge), and far more than the
    // account's bound could hide.
    const f64 out = number(north, "out_m3");
    CHECK(out == number(*block, "open_out_m3"));
    CHECK(out > 0.05 * number(*block, "source_m3"));
    CHECK(out >= 100.0 * number(*block, "account_bound_m3"));
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= number(*block, "account_bound_m3"));
    MESSAGE("into the brook: source " << number(*block, "source_m3") << " out " << out << " held "
                                      << number(*block, "volume_m3") << " drift "
                                      << number(*block, "account_drift_m3") << " bound "
                                      << number(*block, "account_bound_m3"));
    // The same domain with its south edge open instead lets its water into nothing.
    REQUIRE(io::write_file(scene, meets_scene(3.5, R"(, "open_south": true,
    "sources": [{"min": [0, 0], "max": [12, 0.5], "discharge_m3s": 0.5}])")) == io::Status::Ok);
    const Run south = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
                                "--height", "36", "--audio", "off"});
    REQUIRE_MESSAGE(south.exit_code == 0, south.output);
    JsonValue second;
    REQUIRE(summary_of(south, second));
    const JsonValue* edges2 = second.find("live_water")->find("edges");
    REQUIRE((edges2 != nullptr && edges2->is_array() && edges2->size() == 1));
    CHECK(std::string((*edges2)[0].find("edge")->as_string()) == "south");
    CHECK(std::string((*edges2)[0].find("meets")->as_string()) == "nothing");
    CHECK(std::string((*edges2)[0].find("meets_kind")->as_string()) == "nothing");
  }
}

TEST_CASE("engine-view: a rill that runs in through an edge is a source of its discharge") {
  // W223, part 3 (water_live.md, "A stream that runs in"): a rill heading north along x = 0 whose
  // last station stands half a cell south of the domain's south edge (z = -2), 0.1 m^3/s, its wet
  // reach 0.5 m either side. It enters over the edge's four cells under that reach, and what the
  // sources gave is the rill's discharge over the card's time.
  const test::TempDir tmp("live_water_meets_in");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, meets_scene(3.5, "", R"(, {"name": "rill",
    "points": [[0, 0.15, -12], [0, 0.15, -2.125]],
    "width_m": [1, 1], "depth_m": [0.15, 0.15], "slope": [0.0001, 0.0001],
    "discharge_m3s": [0.1, 0.1], "speed_mps": [0.3, 0.3], "froude": [0.25, 0.25],
    "wet_left_m": [0.5, 0.5], "wet_right_m": [0.5, 0.5], "flags": [0, 0]})")) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "120", "--width", "64",
                            "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_baked) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    CHECK(run.output.find("the baked channel \"rill\" runs in through its south edge") !=
          std::string::npos);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), run.output);
    CHECK(number(*block, "ticks_stepped") == 120.0);
    const JsonValue* inflows = block->find("inflows");
    REQUIRE((inflows != nullptr && inflows->is_array() && inflows->size() == 1));
    const JsonValue& rill = (*inflows)[0];
    CHECK(std::string(rill.find("edge")->as_string()) == "south");
    CHECK(std::string(rill.find("channel")->as_string()) == "rill");
    CHECK(number(rill, "discharge_m3s") == doctest::Approx(0.1));
    CHECK(number(rill, "cells") == 4.0);
    CHECK(number(*block, "discharge_m3s") == doctest::Approx(0.1));
    // The sources gave the rill's discharge over the card's time, less what is still owed.
    const f64 owed = 0.1 * number(*block, "time_s");
    CHECK(owed > 0.19);
    CHECK(std::fabs(number(*block, "source_m3") + number(*block, "source_remainder_m3") - owed) <=
          1e-4 * owed);
    CHECK(number(*block, "volume_m3") > 0.9 * owed);
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= number(*block, "account_bound_m3"));
    MESSAGE("the rill: source " << number(*block, "source_m3") << " held "
                                << number(*block, "volume_m3") << " drift "
                                << number(*block, "account_drift_m3"));
  }
}
