// End to end: a baked water body a live domain starts from is not drawn while the domain is live
// (roadmap R266; docs/subsystems/water_live.md, "Beside baked water"). A small scene of the test's
// own: a near-flat procedural ground, a baked pond 4 m across a circle, and a live domain of 64 x
// 64 cells round it that names the pond as its `start_body`, drawn by a grid body. Live, the reader
// makes no mesh and no instance of the pond (one of each fewer than the same scene with its tier
// baked), the load says so once, and the water at tick 0 is the pond's; with no grid body to draw
// the domain, or under --stream, nothing is claimed and the pond stays drawn baked, once.
// Baked, the pond is drawn to the bytes the scene with no `live_water` block draws. A build
// without either capability refuses the scene with the registry's form of sentence, which is what
// the cases check there.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <filesystem>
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
  run.exit_code = view_test::run_program(
      std::span<const std::string_view>(argv.data(), argv.size()), run.output);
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

// The pond and the domain round it: the domain's corner at (-8, -8) with its datum, its floor, at
// -0.5 m; the pond a circle of 4 m radius at the origin, its level 0.2 m, so 0.7 m deep over the
// floor; it lies wholly inside the domain, as a start body must. Its wet band (`wet_m`) is drawn
// from its shore records, which the GPU scene makes from its instance and depth map: a claimed
// body has neither, so live its own wet band is gone; the field only has to load.
constexpr f64 k_corner = -8.0;
constexpr f64 k_datum = -0.5;
constexpr f64 k_cell = 0.25;
constexpr u32 k_cells = 64;
constexpr f64 k_radius = 4.0;
constexpr f64 k_level = 0.2;

std::string scene_text(const char* tier, bool block, bool grid_body) {
  std::string text = R"({"format": "engine.scene.v1", "name": "claimed pond",
  "terrain": {"size": 65, "extent": 32, "seed": 1, "dune_height": 0.05, "dune_wavelength": 40},
  "water": [
    {"name": "pond", "level_m": 0.2, "shape": {"circle": {"center": [0, 0, 0], "radius_m": 4}},
     "shore_m": 1, "wet_m": 0.5, "depth_fade_m": 1.5, "roughness": 0.06})";
  if (grid_body)
    text += R"(,
    {"name": "live", "level_m": 0.2,
     "shape": {"grid": {"corner": [-8, -0.5, -8], "nx": 64, "nz": 64, "cell_m": 0.25}},
     "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0, "depth_fade_m": 1.5, "roughness": 0.06})";
  text += "]";
  if (block) {
    text += R"(,
  "live_water": [{"name": "claim", "tier": ")";
    text += tier;
    text += R"(", "origin": [-8, -0.5, -8], "size": [16, 16], "cell_m": 0.25,
    "manning": 0.03, "start_body": "pond"}])";
  }
  text += "}\n";
  return text;
}

std::string camera_text() {
  return R"({"format":"engine.camera-path.v1","name":"over the pond","fps":30,
      "keys":[{"time":0,"position":[0,7,-11],"target":[0,0,0]},
              {"time":1,"position":[0,7,-11],"target":[0,0,0]}]})";
}

// The pond's water at tick 0 on the domain's grid: its level less the floor at every cell whose
// centre the circle covers (water_live.md, "A domain over a scene's own ground").
f64 pond_volume_m3() {
  u32 covered = 0;
  for (u32 y = 0; y < k_cells; ++y) {
    for (u32 x = 0; x < k_cells; ++x) {
      const f64 wx = k_corner + (x + 0.5) * k_cell;
      const f64 wz = k_corner + (y + 0.5) * k_cell;
      if (wx * wx + wz * wz <= k_radius * k_radius) ++covered;
    }
  }
  return static_cast<f64>(covered) * k_cell * k_cell * (k_level - k_datum);
}

}  // namespace

#if ENGINE_VIEW_WATER
constexpr bool k_claim_water = true;  // the bodies alone (a baked block needs no capability)
constexpr bool k_claim_both = ENGINE_VIEW_WATER_LIVE != 0;  // and a live block (always defined)
#else
constexpr bool k_claim_water = false;
constexpr bool k_claim_both = false;
#endif

// The live half of each case is written in the case, never in a helper: a helper only a build with
// the capability calls is one Clang refuses in a build without it (live_water_view_tests.cpp).
TEST_CASE("engine-view: a baked body a live domain starts from is not drawn while it is live") {
  const test::TempDir tmp("live_water_claim");
  REQUIRE(io::write_file(tmp.file("live.json"), scene_text("Live", true, true)) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("baked.json"), scene_text("Baked", true, true)) ==
          io::Status::Ok);
  const auto run_scene = [&tmp](const char* stem) {
    return run_view({"--scene", tmp.file(std::string(stem) + ".json"), "--offscreen", "--frames",
                     "2", "--width", "64", "--height", "36", "--audio", "off"});
  };
  const Run live = run_scene("live");
  // Called here in every configuration, not only in the live half: a helper a discarded branch
  // alone names is one Clang refuses in a build without the capability.
  JsonValue summary;
  const bool summarized = summary_of(live, summary);
  const f64 live_instances = number(summary, "instances");
  const f64 pond = pond_volume_m3();
  if constexpr (!k_claim_both) {  // either capability off: the scene is refused
    if (live.exit_code != 3) {
      CHECK(live.exit_code == 1);
      CHECK(live.output.find("which this build does not have") != std::string::npos);
    }
  } else if (live.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << live.output);
  } else {
    REQUIRE_MESSAGE(live.exit_code == 0, live.output);
    CHECK(live.output.find("engine-view: live water \"claim\" starts from the baked body "
                           "\"pond\", which is its water at tick 0 and is not drawn baked") !=
          std::string::npos);
    CHECK(live.output.find("still drawn baked") == std::string::npos);
    REQUIRE_MESSAGE(summarized, live.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, live.output);
    REQUIRE(block->is_object());
    CHECK(std::string(block->find("tier")->as_string()) == "live");
    CHECK(std::string(block->find("start_body")->as_string()) == "pond");
    const JsonValue* claimed = block->find("start_body_claimed");
    REQUIRE(claimed != nullptr);
    CHECK(claimed->as_bool());
    CHECK(block->find("start_body_drawn_baked") == nullptr);
    CHECK(block->find("body_not_drawn") == nullptr);  // the grid body is lifted: the water drawn
    // The water at tick 0 is the pond's: its level over its outline on the domain's grid, the
    // floats the card was given summed in double, so within single precision's rounding of a
    // depth of 0.7 m a cell (2^-24 of each cell's water, relative).
    CHECK(pond > 30.0);
    CHECK(std::fabs(number(*block, "volume_m3_tick0") - pond) <= pond / 16777216.0);
    // The same scene with its tier baked draws the pond (and parks the grid body): the live run
    // made one instance fewer, the pond's (2 against 3: the ground, the grid body, the pond).
    const Run baked = run_scene("baked");
    REQUIRE_MESSAGE(baked.exit_code == 0, baked.output);
    JsonValue baked_summary;
    REQUIRE_MESSAGE(summary_of(baked, baked_summary), baked.output);
    CHECK(baked.output.find("starts from the baked body") == std::string::npos);
    CHECK(live_instances == 2.0);
    CHECK(number(baked_summary, "instances") == 3.0);
    MESSAGE("claim: live instances " << number(summary, "instances") << ", baked instances "
                                     << number(baked_summary, "instances") << "; tick 0 "
                                     << number(*block, "volume_m3_tick0") << " pond " << pond);
  }
}

TEST_CASE("engine-view: a start body nothing would draw live stays drawn baked") {
  // The claim follows the drawing: the same live scene with no grid body to draw the domain claims
  // nothing, so the pond is drawn baked (the baked tier's instances: the ground and the pond), the
  // domain still starts from it, and the load and the summary say why.
  const test::TempDir tmp("live_water_claim_no_grid");
  REQUIRE(io::write_file(tmp.file("live.json"), scene_text("Live", true, false)) ==
          io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("baked.json"), scene_text("Baked", true, false)) ==
          io::Status::Ok);
  const auto run_scene = [&tmp](const char* stem) {
    return run_view({"--scene", tmp.file(std::string(stem) + ".json"), "--offscreen", "--frames",
                     "2", "--width", "64", "--height", "36", "--audio", "off"});
  };
  const Run live = run_scene("live");
  JsonValue summary;
  const bool summarized = summary_of(live, summary);
  const f64 live_instances = number(summary, "instances");
  const f64 pond = pond_volume_m3();
  if constexpr (!k_claim_both) {  // either capability off: the scene is refused
    if (live.exit_code != 3) {
      CHECK(live.exit_code == 1);
      CHECK(live.output.find("which this build does not have") != std::string::npos);
    }
  } else if (live.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << live.output);
  } else {
    REQUIRE_MESSAGE(live.exit_code == 0, live.output);
    CHECK(live.output.find("engine-view: live water \"claim\" starts from the baked body "
                           "\"pond\", which stays drawn baked: nothing draws the live domain "
                           "(the scene has no grid body)") != std::string::npos);
    CHECK(live.output.find("is not drawn baked") == std::string::npos);
    REQUIRE_MESSAGE(summarized, live.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, live.output);
    REQUIRE(block->is_object());
    CHECK(std::string(block->find("tier")->as_string()) == "live");
    const JsonValue* claimed = block->find("start_body_claimed");
    REQUIRE(claimed != nullptr);
    CHECK_FALSE(claimed->as_bool());
    const JsonValue* because = block->find("start_body_baked_because");
    REQUIRE(because != nullptr);
    CHECK(std::string(because->as_string()) == "the scene has no grid body");
    CHECK(std::fabs(number(*block, "volume_m3_tick0") - pond) <= pond / 16777216.0);
    const Run baked = run_scene("baked");
    REQUIRE_MESSAGE(baked.exit_code == 0, baked.output);
    JsonValue baked_summary;
    REQUIRE_MESSAGE(summary_of(baked, baked_summary), baked.output);
    CHECK(live_instances == 2.0);
    CHECK(number(baked_summary, "instances") == live_instances);
  }
}

TEST_CASE("engine-view: a start body under --stream stays drawn baked, never twice") {
  // The host's half of the claim: under --stream engine-view does not tell the read to claim, so
  // the pond is drawn baked. Streaming then either holds (no grid body is lifted) or is refused by
  // the settings (a deform pass for another reason), and the grid body lifted after all is left
  // parked: either way one water draws the pond, the baked tier's instances, and the load says why.
  const test::TempDir tmp("live_water_claim_stream");
  REQUIRE(io::write_file(tmp.file("live.json"), scene_text("Live", true, true)) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("baked.json"), scene_text("Baked", true, true)) ==
          io::Status::Ok);
  const auto run_scene = [&tmp](const char* stem) {
    return run_view({"--scene", tmp.file(std::string(stem) + ".json"), "--offscreen", "--stream",
                     "--frames", "2", "--width", "64", "--height", "36", "--audio", "off"});
  };
  const Run live = run_scene("live");
  JsonValue summary;
  const bool summarized = summary_of(live, summary);
  const f64 live_instances = number(summary, "instances");
  if constexpr (!k_claim_both) {  // either capability off: the scene is refused
    if (live.exit_code != 3) {
      CHECK(live.exit_code == 1);
      CHECK(live.output.find("which this build does not have") != std::string::npos);
    }
  } else if (live.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << live.output);
  } else {
    REQUIRE_MESSAGE(live.exit_code == 0, live.output);
    CHECK(live.output.find("is not drawn baked") == std::string::npos);
    REQUIRE_MESSAGE(summarized, live.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, live.output);
    const JsonValue* claimed = block->find("start_body_claimed");
    REQUIRE(claimed != nullptr);
    CHECK_FALSE(claimed->as_bool());
    const JsonValue* because = block->find("start_body_baked_because");
    REQUIRE_MESSAGE(because != nullptr, live.output);
    const std::string why(because->as_string());
    const bool kept = why.find("left parked") != std::string::npos;
    CHECK((why == "this run lifts no grid body" || kept));
    CHECK(live.output.find("which stays drawn baked: nothing draws the live domain (" + why +
                           ")") != std::string::npos);
    const JsonValue* parked = block->find("body_not_drawn");
    REQUIRE(parked != nullptr);
    if (kept) CHECK(std::string(parked->as_string()) == "the baked body \"pond\" is drawn instead");
    const Run baked = run_scene("baked");
    REQUIRE_MESSAGE(baked.exit_code == 0, baked.output);
    JsonValue baked_summary;
    REQUIRE_MESSAGE(summary_of(baked, baked_summary), baked.output);
    CHECK(number(baked_summary, "instances") == live_instances);
    MESSAGE("stream: " << why << "; instances " << live_instances);
    // A deform pass makes the settings refuse the streaming after the read, and the pool pass then
    // lifts the grid body after all: it is left parked under the baked pond, said by both keys.
    const Run refused =
        run_view({"--scene", tmp.file("live.json"), "--offscreen", "--stream", "--deform",
                  "identity", "--frames", "2", "--width", "64", "--height", "36", "--audio", "off"});
    REQUIRE_MESSAGE(refused.exit_code == 0, refused.output);
    JsonValue refused_summary;
    REQUIRE_MESSAGE(summary_of(refused, refused_summary), refused.output);
    const JsonValue* rblock = refused_summary.find("live_water");
    REQUIRE_MESSAGE(rblock != nullptr, refused.output);
    const JsonValue* rclaimed = rblock->find("start_body_claimed");
    const JsonValue* rbecause = rblock->find("start_body_baked_because");
    REQUIRE_MESSAGE((rclaimed != nullptr && rbecause != nullptr), refused.output);
    CHECK_FALSE(rclaimed->as_bool());
    CHECK(std::string(rbecause->as_string()) ==
          "streaming was asked for, so the grid body the run lifted after all is left parked");
    const JsonValue* rparked = rblock->find("body_not_drawn");
    REQUIRE_MESSAGE(rparked != nullptr, refused.output);  // not lifted under the baked pond
    CHECK(std::string(rparked->as_string()) == "the baked body \"pond\" is drawn instead");
    CHECK(refused.output.find("is not drawn baked") == std::string::npos);
    CHECK(number(refused_summary, "instances") == live_instances);
  }
}

TEST_CASE("engine-view: a ground mask region naming a claimed body keeps its outline") {
  // The forest's fault before R266: its pool taken out of the scene by hand, a mask region naming
  // it lost its outline and the load refused. Claimed, the body stays in the file's water, which
  // mask regions resolve from before the water stage: the claim scene on a flat tile set the test
  // builds, a palette of tints alone (nothing git ignores) and a region whose outline is the pond.
  // A region naming a body the scene lacks refuses the load naming it, so loading is resolving.
  const test::TempDir tmp("live_water_claim_mask");
  const std::filesystem::path view(test::app_path(ENGINE_APP_PATH));
  const std::string content =
      (view.parent_path() / ("engine-content" + view.extension().string())).generic_string();
  std::string synth_output;
  {
    const std::string field = tmp.file("flat.json");
    const std::vector<std::string_view> argv = {
        content,        "terrain-synth", field,    "--kind", "flat",        "--size",       "33",
        "--spacing-mm", "1000",          "--seed", "0",      "--origin-mm", "-16000,-16000"};
    (void)view_test::run_program(std::span<const std::string_view>(argv.data(), argv.size()),
                                 synth_output);
  }
  std::string text = scene_text("Live", true, true);
  const std::string ground = R"("terrain": {"size": 33, "extent": 16, "provider": "tiles",
    "tiles": {"heightfield": "flat.json", "cells": 16},
    "materials": {"layer_budget": 4, "layers": [
      {"name": "soil", "tint": [0.22, 0.17, 0.12], "roughness_factor": 0.9},
      {"name": "mud", "tint": [0.1, 0.08, 0.05], "roughness_factor": 0.9}]},
    "masks": {"spacing_mm": 1000, "tile_cells": 16, "regions": [
      {"name": "floor", "polygon": [[-16, 0, -16], [16, 0, -16], [16, 0, 16], [-16, 0, 16]],
       "base": "soil", "feather_m": 0},
      {"name": "pond bed", "water_body": "pond", "bed": "mud", "margin": "soil", "margin_m": 1,
       "feather_m": 0.5, "wet_m": 2}]}},)";
  const usize at = text.find("\"terrain\"");
  const usize end = text.find("\n", at);
  REQUIRE(at != std::string::npos);
  text.replace(at, end - at, ground);
  REQUIRE(io::write_file(tmp.file("mask.json"), text) == io::Status::Ok);
  const Run run =
      run_view({"--scene", tmp.file("mask.json"), "--offscreen", "--frames", "2", "--width", "64",
                "--height", "36", "--audio", "off", "--ddc", tmp.file("ddc")});
  JsonValue summary;
  const bool summarized = summary_of(run, summary);
  if constexpr (!k_claim_both) {  // a capability off (and the minimal build's tile provider)
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, synth_output << run.output);
    CHECK(run.output.find("which is its water at tick 0 and is not drawn baked") !=
          std::string::npos);
    REQUIRE_MESSAGE(summarized, run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    const JsonValue* claimed = block->find("start_body_claimed");
    REQUIRE(claimed != nullptr);
    CHECK(claimed->as_bool());
  }
}

TEST_CASE("engine-view: a ground mask region naming a live area takes its wet cells (W224)") {
  // The claim scene's mask on the same flat tile set, its pond region naming the live area rather
  // than the body: the region's outline is the area's water at tick 0, the pond's covered cells,
  // made by this host at the read. Loading is resolving: a region still naming its area refuses
  // the build, and one naming an area the scene lacks refuses the read naming it.
  const test::TempDir tmp("live_water_mask_cells");
  const std::filesystem::path view(test::app_path(ENGINE_APP_PATH));
  const std::string content =
      (view.parent_path() / ("engine-content" + view.extension().string())).generic_string();
  std::string synth_output;
  {
    const std::string field = tmp.file("flat.json");
    const std::vector<std::string_view> argv = {
        content,        "terrain-synth", field,    "--kind", "flat",        "--size",       "33",
        "--spacing-mm", "1000",          "--seed", "0",      "--origin-mm", "-16000,-16000"};
    (void)view_test::run_program(std::span<const std::string_view>(argv.data(), argv.size()),
                                 synth_output);
  }
  const auto scene_with = [&](const char* area) {
    std::string text = scene_text("Live", true, true);
    std::string ground = R"("terrain": {"size": 33, "extent": 16, "provider": "tiles",
    "tiles": {"heightfield": "flat.json", "cells": 16},
    "materials": {"layer_budget": 4, "layers": [
      {"name": "soil", "tint": [0.22, 0.17, 0.12], "roughness_factor": 0.9},
      {"name": "mud", "tint": [0.1, 0.08, 0.05], "roughness_factor": 0.9}]},
    "masks": {"spacing_mm": 1000, "tile_cells": 16, "regions": [
      {"name": "floor", "polygon": [[-16, 0, -16], [16, 0, -16], [16, 0, 16], [-16, 0, 16]],
       "base": "soil", "feather_m": 0},
      {"name": "pond bed", "live_water": ")";
    ground += area;
    ground += R"(", "bed": "mud", "margin": "soil", "margin_m": 1,
       "feather_m": 0.5, "wet_m": 2}]}},)";
    const usize at = text.find("\"terrain\"");
    const usize end = text.find("\n", at);
    REQUIRE(at != std::string::npos);
    text.replace(at, end - at, ground);
    return text;
  };
  REQUIRE(io::write_file(tmp.file("cells.json"), scene_with("claim")) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("none.json"), scene_with("nothing")) == io::Status::Ok);
  const Run run =
      run_view({"--scene", tmp.file("cells.json"), "--offscreen", "--frames", "2", "--width", "64",
                "--height", "36", "--audio", "off", "--ddc", tmp.file("ddc")});
  const Run none =
      run_view({"--scene", tmp.file("none.json"), "--offscreen", "--frames", "2", "--width", "64",
                "--height", "36", "--audio", "off", "--ddc", tmp.file("ddc")});
  if constexpr (!k_claim_both) {  // a capability off (and the minimal build's tile provider)
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, synth_output << run.output);
    CHECK(run.output.find("still names live water") == std::string::npos);
    CHECK(none.exit_code == 1);
    CHECK(none.output.find("which the scene's live_water does not have") != std::string::npos);
  }
}

namespace {

// W224: the outline a mask region took at the read, held by the load against the domain it made
// (`mask_cells` in the summary's `live_water`): its wet cells, and whether it is the domain's
// water at tick 0 cell for cell. False when the summary names none. Its callers sit behind
// `if constexpr (!k_claim_both)`, so a build with either capability off never needs it.
[[maybe_unused]] bool mask_cells_of(const Run& run, u64& wet, bool& matches) {
  JsonValue summary;
  if (!summary_of(run, summary)) return false;
  const JsonValue* block = summary.find("live_water");
  const JsonValue* cells = block != nullptr ? block->find("mask_cells") : nullptr;
  if (cells == nullptr || cells->find("wet_cells") == nullptr ||
      cells->find("matches_start") == nullptr)
    return false;
  // Read by value, not by kind: the reader gives a count that fits an i64 as an Int.
  return cells->find("wet_cells")->get_u64(wet) && cells->find("matches_start")->get_bool(matches);
}

// The masks block both cases below give their ground: a floor of soil, and a mud bed whose
// outline is the live area's water at tick 0.
std::string live_masks(const char* area) {
  std::string text = R"("materials": {"layer_budget": 4, "layers": [
      {"name": "soil", "tint": [0.22, 0.17, 0.12], "roughness_factor": 0.9},
      {"name": "mud", "tint": [0.1, 0.08, 0.05], "roughness_factor": 0.9}]},
    "masks": {"spacing_mm": 1000, "tile_cells": 16, "regions": [
      {"name": "floor", "polygon": [[-16, 0, -16], [16, 0, -16], [16, 0, 16], [-16, 0, 16]],
       "base": "soil", "feather_m": 0},
      {"name": "pond bed", "live_water": ")";
  text += area;
  text += R"(", "bed": "mud", "margin": "soil", "margin_m": 1,
       "feather_m": 0.5, "wet_m": 2}]})";
  return text;
}

}  // namespace

TEST_CASE("engine-view: a live mask region beside a village's plan loads (W224)") {
  // A placement entry that plans the ground (the village) builds a sampler of the unedited ground
  // before the region is resolved; that sampler is made without the masks, so the region naming
  // the live area does not refuse the read there. The area's bed is the ground, flat, at 0.
  const test::TempDir tmp("live_water_mask_village");
  const std::filesystem::path view(test::app_path(ENGINE_APP_PATH));
  const std::string content =
      (view.parent_path() / ("engine-content" + view.extension().string())).generic_string();
  std::string synth_output;
  {
    // The path is held by name: a view of `tmp.file(...)`'s own string outlives it.
    const std::string field = tmp.file("ground.json");
    const std::vector<std::string_view> argv = {
        content,        "terrain-synth", field,          "--kind", "flat",
        "--size",       "129",           "--spacing-mm", "500",    "--origin-mm",
        "-32000,-32000"};
    (void)view_test::run_program(std::span<const std::string_view>(argv.data(), argv.size()),
                                 synth_output);
  }
  std::string text = R"({"format": "engine.scene.v1", "name": "village pond",
  "terrain": {"size": 17, "extent": 32, "provider": "tiles",
    "tiles": {"heightfield": "ground.json", "cells": 32}, )";
  text += live_masks("pond");
  text += R"(},
  "placements": [{"generator": "village", "params": {
    "name": "test", "seed": 7, "houses": 2, "storeys": 2, "depth_perches": 3, "green_m": 0,
    "lanes": [{"name": "street", "waypoints": [[-28, 0, 0], [28, 0, 0]]}]}}],
  "live_water": [{"name": "pond", "tier": "Live", "origin": [-8, -0.5, 22], "size": [8, 8],
    "cell_m": 0.25, "manning": 0.03, "bed_from_ground": true,
    "water": [{"min": [0, 0], "max": [8, 8], "level_m": 0.7}]}]}
)";
  REQUIRE(io::write_file(tmp.file("scene.json"), text) == io::Status::Ok);
  const Run run =
      run_view({"--scene", tmp.file("scene.json"), "--offscreen", "--frames", "2", "--width", "64",
                "--height", "36", "--audio", "off", "--ddc", tmp.file("ddc")});
  CHECK(run.output.find("still names live water") == std::string::npos);
  if constexpr (!k_claim_both) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else if (run.exit_code == 1 &&
             run.output.find("which this build does not have") != std::string::npos) {
    MESSAGE("no village generator in this build: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, synth_output << run.output);
    u64 wet = 0;
    bool matches = false;
    REQUIRE_MESSAGE(mask_cells_of(run, wet, matches), run.output);
    CHECK(wet > 0);  // flat ground at 0 under water at 0.2 m, less any plot the village raised
    CHECK(matches);
  }
}

TEST_CASE("engine-view: a live mask region under a world block takes the load's bed (W224)") {
  // Terraces 2 m apart across x on a 0.25 m field (the synth's `steps`: 129 points from -16 m,
  // h = 2 floor(i / 16), so a terrace is 4 m wide and its cliff one spacing, h 6 at x = -0.25 and
  // 8 at x = 0), a tiles ground, and a `world` block whose ring draws it at 0.25 m (16 m / 64),
  // where the world's default (32 m / 64) draws it at 0.5 m. The read fills the world before it
  // resolves the region, so the outline's bed is the load's: on the 0.25 m lattice the cell
  // [-0.5, -0.25] has its centre on the terrace at 6, wet under water at 6.25; on the 0.5 m one it
  // reads 6.5 (between 6 at -0.5 and 8 at 0), dry. So the outline is 31 columns of 64 rows wet
  // (centres -7.875 to -0.375; the cell under the cliff reads 7 and 7.5, dry on both) where the
  // default world's would be 30, and `matches_start` is false under the old order.
  const test::TempDir tmp("live_water_mask_world");
  const std::filesystem::path view(test::app_path(ENGINE_APP_PATH));
  const std::string content =
      (view.parent_path() / ("engine-content" + view.extension().string())).generic_string();
  std::string synth_output;
  {
    // Held by name, as above.
    const std::string field = tmp.file("steps.json");
    const std::vector<std::string_view> argv = {
        content,  "terrain-synth", field,          "--kind", "steps",
        "--size", "129",           "--spacing-mm", "250",    "--seed",
        "0",      "--origin-mm",   "-16000,-16000"};
    (void)view_test::run_program(std::span<const std::string_view>(argv.data(), argv.size()),
                                 synth_output);
  }
  std::string text = R"({"format": "engine.scene.v1", "name": "world terraces",
  "terrain": {"size": 33, "extent": 16, "provider": "tiles",
    "tiles": {"heightfield": "steps.json", "cells": 16}, )";
  text += live_masks("lake");
  text += R"(},
  "world": {"tile_size": 16, "rings": [{"radius": 24, "ground_cells": 64}]},
  "live_water": [{"name": "lake", "tier": "Live", "origin": [-8, 0, -8], "size": [16, 16],
    "cell_m": 0.25, "manning": 0.03, "bed_from_ground": true,
    "water": [{"min": [0, 0], "max": [16, 16], "level_m": 6.25}]}]}
)";
  REQUIRE(io::write_file(tmp.file("scene.json"), text) == io::Status::Ok);
  const Run run =
      run_view({"--scene", tmp.file("scene.json"), "--offscreen", "--frames", "2", "--width", "64",
                "--height", "36", "--audio", "off", "--ddc", tmp.file("ddc"), "--terrain-far",
                "0"});
  if constexpr (!k_claim_both) {
    if (run.exit_code != 3) CHECK(run.exit_code == 1);
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, synth_output << run.output);
    u64 wet = 0;
    bool matches = false;
    REQUIRE_MESSAGE(mask_cells_of(run, wet, matches), run.output);
    CHECK(wet == 31 * 64);  // 30 * 64 on the default world's lattice
    CHECK(matches);
  }
}
TEST_CASE("engine-view: a baked body named by a baked domain draws as with no domain") {
  // The same pond with its domain's tier baked (and no grid body, which a baked tier would park),
  // against the scene with no `live_water` block: the two captures are the same bytes.
  const test::TempDir tmp("live_water_claim_baked");
  REQUIRE(io::write_file(tmp.file("baked.json"), scene_text("Baked", true, false)) ==
          io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("none.json"), scene_text("Baked", false, false)) ==
          io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("camera.json"), camera_text()) == io::Status::Ok);
  const auto run_scene = [&tmp](const char* stem) {
    return run_view({"--scene", tmp.file(std::string(stem) + ".json"), "--camera-path",
                     tmp.file("camera.json"), "--offscreen", "--frames", "2", "--capture",
                     tmp.file(std::string(stem) + ".png"), "--width", "160", "--height", "90",
                     "--audio", "off"});
  };
  const Run none = run_scene("none");
  if (none.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << none.output);
    return;
  }
  if constexpr (!k_claim_water) {  // no water capability: the pond is refused
    CHECK(none.exit_code == 1);
    CHECK(none.output.find("which this build does not have") != std::string::npos);
  } else {
    REQUIRE_MESSAGE(none.exit_code == 0, none.output);
    const Run baked = run_scene("baked");
    REQUIRE_MESSAGE(baked.exit_code == 0, baked.output);
    CHECK(baked.output.find("starts from the baked body") == std::string::npos);
    std::string a, b;
    REQUIRE(io::read_file(tmp.file("none.png"), a) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("baked.png"), b) == io::Status::Ok);
    CHECK(a.size() > 0);
    CHECK(a == b);
  }
}
