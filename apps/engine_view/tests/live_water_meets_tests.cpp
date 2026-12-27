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

#include <algorithm>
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
  Run run;
  const auto start = std::chrono::steady_clock::now();
  run.exit_code = view_test::run_program(exe, args, run.output);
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
  "live_water": [{"name": "pool", "tier": "Live", "origin": [-6, -0.5, -2],
    "size": [12, %.2f], "cell_m": 0.25, "manning": 0.04, "bed_from_ground": true%s}]})",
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
  "live_water": [{"name": "pool", "tier": "Live", "origin": [-6, -1, -2],
    "size": [12, %.2f], "cell_m": 0.25, "manning": 0.04, "bed_from_ground": true}]})",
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

// W246's outline: `n` points about (cx, cz) at r(t) = r + a sin 7t + a/2 sin 23t, so the polygon is
// star-shaped about its centre (its mesh rings to a fan, with a rim where it has a wind). The
// points are written to the last bit (%.17g), so the reader's doubles are these; `zmax` is their
// largest z.
void append_outline(std::string& out, f64 cx, f64 cz, f64 r, f64 a, u32 n, f64& zmax) {
  char text[96];
  for (u32 i = 0; i < n; ++i) {
    const f64 t = 6.283185307179586 * static_cast<f64>(i) / static_cast<f64>(n);
    const f64 radius = r + a * std::sin(7.0 * t) + 0.5 * a * std::sin(23.0 * t);
    const f64 x = cx + radius * std::cos(t);
    const f64 z = cz + radius * std::sin(t);
    zmax = std::max(zmax, z);
    std::snprintf(text, sizeof text, "%s[%.17g, 0, %.17g]", i == 0 ? "" : ", ", x, z);
    out += text;
  }
}

// One channel's stations along `points` (x, level, z), each with the same section.
struct Station {
  f64 x = 0.0;
  f64 y = 0.0;
  f64 z = 0.0;
};
void append_channel(std::string& out, const char* name, const std::vector<Station>& points, f64 wet,
                    f64 width) {
  char text[160];
  out += "{\"name\": \"";
  out += name;
  out += "\", \"points\": [";
  for (usize i = 0; i < points.size(); ++i) {
    std::snprintf(text, sizeof text, "%s[%.4f, %.5f, %.4f]", i == 0 ? "" : ", ", points[i].x,
                  points[i].y, points[i].z);
    out += text;
  }
  out += "]";
  const char* keys[9] = {"width_m", "depth_m",    "slope",       "discharge_m3s", "speed_mps",
                         "froude",  "wet_left_m", "wet_right_m", "flags"};
  const f64 values[9] = {width, 0.3, 0.001, 0.4, 0.6, 0.35, wet, wet, 0.0};
  for (u32 k = 0; k < 9; ++k) {
    out += ", \"";
    out += keys[k];
    out += "\": [";
    for (usize i = 0; i < points.size(); ++i) {
      std::snprintf(text, sizeof text, "%s%g", i == 0 ? "" : ", ", values[k]);
      out += text;
    }
    out += "]";
  }
  out += "}";
}

// **W246's scene** (water_live.md, "What it costs a load"): the forest's mix at a small size. A
// live domain 32 x 25 m of 0.25 m cells at the origin (12,800 cells), walls all round, on a flat
// plain at 0; an open sea (level -1, a wind of 7 m/s, an outline of 1,500 points about (170, 12),
// 45 m out, in a basin 4 m deep) whose rough footprint is everywhere; a closed lake with the same
// wind (level -0.5, 400 points about (16, -60), 12 m out, in a basin 2 m deep), whose rough
// footprint (its bounds and 61 m) reaches the domain's southern rows; and 360 channels: a stream
// bending round the domain's south-west corner 2.5 m outside it (W234's, so its rough footprint is
// the whole domain and its sheet never enters) and 359 short ones on a ring 150 to 190 m west.
// Nothing is drawn in the domain, so every water is asked at every cell its rough footprint holds.
std::string split_scene(f64& lake_zmax, bool bed_from_ground = false) {
  std::string t = R"({"format": "engine.scene.v1", "name": "W246 split by water",
  "terrain": {"size": 501, "extent": 500, "seed": 1, "dune_height": 0, "dune_wavelength": 40,
    "basins": [{"center": [170, 12], "radius": 70, "depth": 4},
               {"center": [16, -60], "radius": 18, "depth": 2}]},
  "water": [{"name": "sea", "level_m": -1, "open": true, "wind_m_s": 7, "wind_follow": false,
    "shape": {"polygon": [)";
  f64 sea_zmax = -1e300;
  append_outline(t, 170.0, 12.0, 45.0, 3.0, 1500, sea_zmax);
  t += R"(]}}, {"name": "lake", "level_m": -0.5, "wind_m_s": 7, "wind_follow": false,
    "shape": {"polygon": [)";
  lake_zmax = -1e300;
  append_outline(t, 16.0, -60.0, 12.0, 1.5, 400, lake_zmax);
  t += "]}}],\n  \"water_channels\": [";
  std::vector<Station> stream;
  f64 level = 0.3;
  for (f64 z = 150.0; z > -2.5; z -= 1.0, level -= 0.0001)
    stream.push_back(Station{-2.5, level, z});
  for (f64 x = -2.5; x <= 60.0; x += 1.0, level -= 0.0001)
    stream.push_back(Station{x, level, -2.5});
  append_channel(t, "stream", stream, 1.0, 6.0);
  char name[16];
  for (u32 k = 0; k < 359; ++k) {
    const f64 angle = (100.0 + 160.0 * static_cast<f64>(k) / 359.0) * 3.141592653589793 / 180.0;
    const f64 r = 150.0 + 10.0 * static_cast<f64>(k % 5);
    std::vector<Station> short_one;
    for (u32 i = 0; i < 6; ++i)
      short_one.push_back(Station{r * std::cos(angle) + 1.5 * static_cast<f64>(i),
                                  0.25 - 0.01 * static_cast<f64>(i), r * std::sin(angle)});
    std::snprintf(name, sizeof name, "c%u", k);
    t += ",\n";
    append_channel(t, name, short_one, 0.4, 1.5);
  }
  t += R"(],
  "live_water": [{"name": "pool", "tier": "Live", "origin": [0, -1, 0], "size": [32, 25],
    "cell_m": 0.25, "manning": 0.04)";
  t += bed_from_ground ? R"(, "bed_from_ground": true}]})" : "}]}";
  return t;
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
    // W246: the same by water: the channels together, the brook's 288.
    const JsonValue* by_water = block->find("baked_by_water");
    REQUIRE((by_water != nullptr && by_water->is_array() && by_water->size() == 1));
    CHECK(std::string((*by_water)[0].find("kind")->as_string()) == "channels");
    CHECK(number((*by_water)[0], "cells_asked") == 288.0);
    // W240: the bed's own span (the sampler, the window, the centres) and the rule's lie apart
    // inside the domain's whole making, so together they are no more than it; until W240
    // `bed_load_ms` was that whole and held the rule's time.
    CHECK(number(*block, "baked_check_ms") > 0.0);
    // The bed's span rests on the clock ticking over 12,800 reads of the ground, not on a count.
    CHECK(number(*block, "bed_load_ms") > 0.0);
    CHECK(number(*block, "bed_load_ms") + number(*block, "baked_check_ms") <=
          number(*block, "domain_load_ms"));
    MESSAGE("against the brook: the rule asked "
            << number(*block, "baked_cells_asked") << " cells in "
            << number(*block, "baked_check_ms") << " ms; the bed " << number(*block, "bed_load_ms")
            << " ms of the domain's " << number(*block, "domain_load_ms") << " ms");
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
    REQUIRE(view_test::is_number(block->find("account_drift_m3")));
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= number(*block, "account_bound_m3"));
    MESSAGE("into the brook: source " << number(*block, "source_m3") << " out " << out << " held "
                                      << number(*block, "volume_m3") << " drift "
                                      << number(*block, "account_drift_m3") << " bound "
                                      << number(*block, "account_bound_m3"));
    // The same domain with its south edge open as well (W228): the south edge lets its water into
    // nothing, and each edge reports its own share, the brook only what crossed the north edge. The
    // source sits a quarter metre south of the middle, so the south edge takes more and a swap of
    // the two edges' sums anywhere on the way to the summary is seen.
    REQUIRE(io::write_file(scene, meets_scene(3.5, R"(, "open_north": true, "open_south": true,
    "sources": [{"min": [0, 1.25], "max": [12, 1.75], "discharge_m3s": 0.5}])")) == io::Status::Ok);
    const Run south = run_view({"--scene", scene, "--offscreen", "--frames", "300", "--width", "64",
                                "--height", "36", "--audio", "off"});
    REQUIRE_MESSAGE(south.exit_code == 0, south.output);
    JsonValue second;
    REQUIRE(summary_of(south, second));
    const JsonValue* block2 = second.find("live_water");
    REQUIRE_MESSAGE((block2 != nullptr && block2->is_object()), south.output);
    const JsonValue* edges2 = block2->find("edges");
    REQUIRE((edges2 != nullptr && edges2->is_array() && edges2->size() == 2));
    const JsonValue& s_edge = (*edges2)[0];
    const JsonValue& n_edge = (*edges2)[1];
    CHECK(std::string(s_edge.find("edge")->as_string()) == "south");
    CHECK(std::string(s_edge.find("meets")->as_string()) == "nothing");
    CHECK(std::string(s_edge.find("meets_kind")->as_string()) == "nothing");
    CHECK(std::string(n_edge.find("edge")->as_string()) == "north");
    CHECK(std::string(n_edge.find("meets")->as_string()) == "brook");
    const f64 out_s = number(s_edge, "out_m3");
    const f64 out_n = number(n_edge, "out_m3");
    // Both edges carried water, each far more than the account's bound could hide, and the block's
    // open sum is the two shares added.
    CHECK(out_s >= 100.0 * number(*block2, "account_bound_m3"));
    CHECK(out_n >= 100.0 * number(*block2, "account_bound_m3"));
    CHECK(out_s > out_n);
    CHECK(out_s + out_n == number(*block2, "open_out_m3"));
    REQUIRE(view_test::is_number(block2->find("account_drift_m3")));
    CHECK(std::fabs(number(*block2, "account_drift_m3")) <= number(*block2, "account_bound_m3"));
    MESSAGE("two open edges: south " << out_s << " north " << out_n << " of source "
                                     << number(*block2, "source_m3"));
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
    REQUIRE(view_test::is_number(block->find("account_drift_m3")));
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= number(*block, "account_bound_m3"));
    MESSAGE("the rill: source " << number(*block, "source_m3") << " held "
                                << number(*block, "volume_m3") << " drift "
                                << number(*block, "account_drift_m3"));
  }
}

TEST_CASE("engine-view: the rule beside baked water says what each water cost, by name") {
  // W246 (water_live.md, "What it costs a load"): on the forest's mix at a small size, the open
  // sea is asked at every cell, the windy lake at the rows its bounds and 61 m reach, the channels
  // together at every cell (the stream's rough footprint), and the entries sum to the whole; and
  // since the bound (W246's second part), neither outline is walked at a place none reaches.
  const test::TempDir tmp("live_water_meets_split");
  const std::string scene = tmp.file("scene.json");
  f64 lake_zmax = 0.0;
  REQUIRE(io::write_file(scene, split_scene(lake_zmax)) == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "4", "--width", "64",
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
    const JsonValue* by_water = block->find("baked_by_water");
    REQUIRE((by_water != nullptr && by_water->is_array() && by_water->size() == 3));
    const JsonValue& sea = (*by_water)[0];
    const JsonValue& lake = (*by_water)[1];
    const JsonValue& channels = (*by_water)[2];
    CHECK(std::string(sea.find("water")->as_string()) == "sea");
    CHECK(std::string(lake.find("water")->as_string()) == "lake");
    CHECK(std::string(channels.find("kind")->as_string()) == "channels");
    // The rows whose centres lie under the lake's bounds and 61 m, as the rule finds them.
    const f64 rows = std::min(100.0, std::ceil((lake_zmax + 61.0) / 0.25 - 0.5));
    CHECK(number(sea, "cells_asked") == 12800.0);
    CHECK(number(lake, "cells_asked") == 128.0 * rows);
    CHECK(number(channels, "cells_asked") == 12800.0);
    CHECK(number(*block, "baked_cells_asked") == number(sea, "cells_asked") +
                                                     number(lake, "cells_asked") +
                                                     number(channels, "cells_asked"));
    // W246's bound: no place the rule asks comes within reach of either outline, so neither is
    // walked (without the bound, twice a cell: the outline, and the rim's pull towards the centre).
    CHECK(number(sea, "outline_tests") == 0.0);
    CHECK(number(lake, "outline_tests") == 0.0);
    CHECK(channels.find("outline_tests") == nullptr);
    // W273: the sea's outline lies over 88 m east, past the most its rim could reach, so its rim's
    // reach is never planned and its reading reads no ground; the lake's rows come within it, so
    // its rim is planned, over the ground along its outline. Counts, not times.
    REQUIRE((sea.find("rim_planned") != nullptr && lake.find("rim_planned") != nullptr));
    CHECK(sea.find("rim_planned")->as_bool() == false);
    CHECK(number(sea, "ground_reads") == 0.0);
    CHECK(lake.find("rim_planned")->as_bool() == true);
    CHECK(number(lake, "ground_reads") > 0.0);
    // The host plans the rim from the outline, not by building the mesh: building it reads the
    // ground at least once a vertex, and this lake meshes to 12,801 (mesh_pin_tests.cpp's lake).
    CHECK(number(lake, "ground_reads") < 12801.0);
    // The bed here is the block's floor, so the rule makes a sampler of its own and times it; the
    // check rests on the clock ticking over a sampler's making, not on a count.
    CHECK(number(*block, "baked_sampler_ms") > 0.0);
    MESSAGE("the lake's reading read the ground " << number(lake, "ground_reads")
                                                  << " times; the rule's sampler took "
                                                  << number(*block, "baked_sampler_ms") << " ms");
    // The same scene with the bed from the ground: the rule reads through the bed's sampler, makes
    // none (exactly 0), and finds the same cells and plans the same rims.
    const std::string shared = tmp.file("shared.json");
    f64 unused = 0.0;
    REQUIRE(io::write_file(shared, split_scene(unused, true)) == io::Status::Ok);
    const Run with_bed = run_view({"--scene", shared, "--offscreen", "--frames", "4", "--width",
                                   "64", "--height", "36", "--audio", "off"});
    REQUIRE_MESSAGE(with_bed.exit_code == 0, with_bed.output);
    JsonValue bed_summary;
    REQUIRE_MESSAGE(summary_of(with_bed, bed_summary), with_bed.output);
    const JsonValue* bed_block = bed_summary.find("live_water");
    REQUIRE_MESSAGE((bed_block != nullptr && bed_block->is_object()), with_bed.output);
    const JsonValue* bed_by_water = bed_block->find("baked_by_water");
    REQUIRE((bed_by_water != nullptr && bed_by_water->is_array() && bed_by_water->size() == 3));
    CHECK(number(*bed_block, "baked_sampler_ms") == 0.0);
    CHECK(number(*bed_block, "bed_load_ms") > 0.0);
    for (u32 i = 0; i < 2; ++i) {
      const JsonValue& was = (*by_water)[i];
      const JsonValue& now = (*bed_by_water)[i];
      CHECK(number(now, "cells_asked") == number(was, "cells_asked"));
      REQUIRE(now.find("rim_planned") != nullptr);
      CHECK(now.find("rim_planned")->as_bool() == was.find("rim_planned")->as_bool());
    }
    CHECK(number((*bed_by_water)[2], "cells_asked") == number(channels, "cells_asked"));
    for (const JsonValue* part : {&sea, &lake, &channels})
      REQUIRE(view_test::is_number(part->find("ms")));
    const f64 parts = number(sea, "ms") + number(lake, "ms") + number(channels, "ms");
    CHECK(parts <= number(*block, "baked_check_ms"));
    MESSAGE("the rule took " << number(*block, "baked_check_ms") << " ms for "
                             << number(*block, "baked_cells_asked") << " cells: the sea "
                             << number(sea, "ms") << " ms (read " << number(sea, "read_ms")
                             << ") at " << number(sea, "cells_asked") << ", the lake "
                             << number(lake, "ms") << " ms (read " << number(lake, "read_ms")
                             << ") at " << number(lake, "cells_asked") << ", the channels "
                             << number(channels, "ms") << " ms (read "
                             << number(channels, "read_ms") << ") at "
                             << number(channels, "cells_asked"));
  }
}
