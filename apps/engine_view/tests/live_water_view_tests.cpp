// End to end: a scene's live domain of water in engine-view (roadmap W191;
// docs/subsystems/water_live.md, "A scene's domain"; ADR-0081). The committed dam break,
// content/test-scenes/live-water, offscreen: every frame owes one 60 Hz tick, the summary's
// `live_water` block says each was stepped and none dropped or ran out of sub-steps, the water's
// volume at the end is tick 0's to single precision's round-off, and two runs give the same bytes.
// A build without the capability refuses the scene with the registry's form of sentence, which is
// what the case checks there.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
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
  Run run;
  run.exit_code = view_test::run_program(exe, args, run.output);
  return run;
}

std::string scene_path() {
  const char* relative = "content/test-scenes/live-water/scene.json";
  return test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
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

constexpr u32 k_frames = 120;

// The hollow fixture's text without its ground's images or its camera path, for a case's own
// scratch directory (W212): git ignores the generated material sets the fixture's soil names and
// no build step makes them, so a case reading the committed file would fail its load on any
// checkout that never ran `engine-content matgen`; the state reads no material.
std::string hollow_scene_text() {
  const char* relative = "content/test-scenes/live-water-hollow/scene.json";
  std::string text;
  REQUIRE(io::read_file(test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative),
                        text) == io::Status::Ok);
  const usize key = text.find("\"materials\": {");
  REQUIRE(key != std::string::npos);
  const usize comma = text.rfind(',', key);
  REQUIRE(comma != std::string::npos);
  usize end = text.find('{', key);
  for (usize depth = 0; end < text.size(); ++end) {
    if (text[end] == '{') ++depth;
    if (text[end] == '}' && --depth == 0) break;
  }
  REQUIRE(end < text.size());
  text.erase(comma, end + 1 - comma);
  const std::string camera = "\"camera_path\": \"camera.json\",";
  const usize at = text.find(camera);
  REQUIRE(at != std::string::npos);
  text.erase(at, camera.size());
  return text;
}

}  // namespace

// The live half of each case is written in the case, never in a helper: a helper only a build with
// the capability calls is one Clang refuses in a build without it (-Wunneeded-internal-declaration,
// linux-clang-minimal, batch 78's gate).
TEST_CASE("engine-view: a live domain steps one 60 Hz tick a frame and keeps its water") {
  const std::vector<std::string> args = {
      "--scene", scene_path(), "--offscreen", "--frames", std::to_string(k_frames),
      "--width", "160",        "--height",    "90",       "--audio",
      "off"};
  const Run run = run_view(args);
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    // msvc-minimal and every build without the capability: refused at the load, by name (after
    // the device: a machine with none exits 3 first).
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {  // no device here (a container, a machine with no driver)
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    REQUIRE(block->is_object());
    CHECK(std::string(block->find("tier")->as_string()) == "live");
    CHECK(number(*block, "nx") == 192.0);
    CHECK(number(*block, "ny") == 128.0);
    CHECK(number(*block, "world_ticks") == k_frames);
    CHECK(number(*block, "ticks_stepped") == k_frames);
    CHECK(number(*block, "ticks_dropped") == 0.0);
    CHECK(number(*block, "overruns") == 0.0);
    CHECK(number(*block, "ticks_waiting") == 0.0);
    // The scene is sized for one sub-step a tick (its README).
    CHECK(number(*block, "most_substeps") == 1.0);
    const f64 substeps = number(*block, "substeps");
    CHECK(substeps == k_frames);
    // Closed walls and no source: what the card adds to the volume is single precision's
    // round-off, at most about an ulp of the water a step (water_live_device_tests.cpp's argument).
    const f64 drift = std::fabs(number(*block, "volume_drift_relative"));
    CHECK(drift <= substeps / 16777216.0);
    CHECK(number(*block, "volume_m3_tick0") == doctest::Approx(12.0 * 32.0 * 0.4));

    // The same ticks give the same bytes (ADR-0081 decision 8, on one device).
    const Run again = run_view(args);
    REQUIRE_MESSAGE(again.exit_code == 0, again.output);
    JsonValue second;
    REQUIRE(summary_of(again, second));
    const JsonValue* block2 = second.find("live_water");
    REQUIRE(block2 != nullptr);
    CHECK(std::string(block2->find("state_hash")->as_string()) ==
          std::string(block->find("state_hash")->as_string()));
  }
}

TEST_CASE("engine-view: a replayed session steps the live domain on the world's 60 Hz ticks") {
  // ADR-0081 decision 5: step k at session tick k * tick_hz / 60, from a tick observer chaining the
  // one set before it; the fixture's session ticks at 240 Hz, so four session ticks a world tick.
  const char* relative = "content/input-logs/sessions/fly-synthetic.jsonl";
  const std::string log = test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
  // With the final capture where the replay ended: a frame drawn again, which owes no tick.
  const test::TempDir tmp("live_water_replay");
  const Run run =
      run_view({"--replay-input", log, "--scene", scene_path(), "--offscreen", "--width", "160",
                "--height", "90", "--audio", "off", "--capture", tmp.file("end.png")});
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    REQUIRE(block->is_object());
    const JsonValue* interactive = summary.find("interactive");
    REQUIRE(interactive != nullptr);
    const JsonValue* session = interactive->find("session");
    REQUIRE(session != nullptr);
    const f64 ticks = number(*session, "ticks");
    const JsonValue* fly = session->find("fly");
    REQUIRE(fly != nullptr);
    const f64 hz = number(*fly, "tick_hz");
    REQUIRE(ticks > 0.0);
    REQUIRE(hz > 0.0);
    const f64 world_ticks = std::floor(ticks * 60.0 / hz);
    CHECK(number(*block, "world_ticks") == world_ticks);
    CHECK(number(*block, "ticks_stepped") == world_ticks);
    CHECK(number(*block, "ticks_dropped") == 0.0);
    CHECK(number(*block, "overruns") == 0.0);
  }
}

TEST_CASE("engine-view: every repeat of a timed flight steps the same water from its load") {
  // ADR-0081 decision 7: the state starts again at warm-up frame 0 of every repeat, a path frame
  // owes one tick and a warm-up none, so the last repeat ends on the state a plain run of as many
  // frames ends on.
  const test::TempDir tmp("live_water_flight");
  const std::string path = tmp.file("path.json");
  REQUIRE(io::write_file(path, R"({"format":"engine.camera-path.v1","name":"basin","fps":30,
      "keys":[{"time":0,"position":[-30,12,-24],"target":[0,0,0]},
              {"time":1,"position":[30,12,-24],"target":[0,0,0]}]})") == io::Status::Ok);
  const Run flight = run_view({"--scene", scene_path(), "--camera-path", path, "--benchmark",
                               tmp.file("b.jsonl"), "--repeat", "2", "--warmup", "3", "--offscreen",
                               "--width", "160", "--height", "90", "--audio", "off"});
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    if (flight.exit_code != 3) {
      CHECK(flight.exit_code == 1);
      CHECK(flight.output.find("which this build does not have") != std::string::npos);
    }
  } else if (flight.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << flight.output);
  } else {
    REQUIRE_MESSAGE(flight.exit_code == 0, flight.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(flight, summary), flight.output);
    const f64 frames = number(summary, "frames");
    REQUIRE(frames > 0.0);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, flight.output);
    CHECK(number(*block, "restarts") == 2.0);
    CHECK(number(*block, "ticks_committed") == 2.0 * frames);
    // A read-back still in flight at the second repeat's restart describes the water that went.
    CHECK(number(*block, "ticks_stepped") + number(*block, "ticks_unread") == 2.0 * frames);
    CHECK(number(*block, "ticks_dropped") == 0.0);
    CHECK(number(*block, "overruns") == 0.0);
    const Run plain = run_view({"--scene", scene_path(), "--offscreen", "--frames",
                                std::to_string(static_cast<u32>(frames)), "--width", "160",
                                "--height", "90", "--audio", "off"});
    REQUIRE_MESSAGE(plain.exit_code == 0, plain.output);
    JsonValue second;
    REQUIRE(summary_of(plain, second));
    const JsonValue* block2 = second.find("live_water");
    REQUIRE(block2 != nullptr);
    CHECK(std::string(block2->find("state_hash")->as_string()) ==
          std::string(block->find("state_hash")->as_string()));
  }
}

TEST_CASE("engine-view: a load reads the scene's file once, with a live domain or without") {
  // W191's first form read and parsed the file a second time for its one block, inside the
  // "renderer" stage: 3.9 s of the forest's 165 MB file, for a scene with no domain (2026-11-28).
  // Held by a count, not a clock: the startup trace's `read_bytes`, the process's own OS reads over
  // each stage (profiling.md, "The startup trace"). Each scene is padded to 32 MiB of whitespace:
  // the "scene file" stage reads at least that, and no stage beside it reads as much again.
  // `--offscreen` only: in a window the "scene file" stage runs on the load's own thread, where no
  // stage beside it could hold the count; the window's call is the same expression as this one.
  constexpr usize k_pad = usize{32} << 20;
  // This load keeps no pipeline cache, in every run (T292; test_environment.h): the case bounds what
  // a load reads, and a run's cache is this test's own file, tens of megabytes that engine-view
  // reads in its "device" stage and that say nothing about the scene's.
  const test::ScopedEnv no_cache(test::k_pipeline_cache_env, "0");
  const test::TempDir tmp("live_water_read_once");
  std::string live;
  REQUIRE(io::read_file(scene_path(), live) == io::Status::Ok);
  REQUIRE(!live.empty());
  REQUIRE(live.front() == '{');
  const std::string none = R"({"format":"engine.scene.v1","name":"no live water",
      "terrain":{"size":65,"extent":96,"seed":1,"dune_height":0.05,"dune_wavelength":40}})";
  const std::string sources[2] = {live, none};
  for (u32 k = 0; k < 2; ++k) {
    const bool has_domain = k == 0;
    CAPTURE(has_domain);
    const std::string scene = tmp.file(has_domain ? "live.json" : "none.json");
    const std::string text = "{" + std::string(k_pad, ' ') + sources[k].substr(1);
    REQUIRE(io::write_file(scene, text) == io::Status::Ok);
    const std::string trace = tmp.file(has_domain ? "live-trace.json" : "none-trace.json");
    const Run run = run_view({"--scene", scene, "--offscreen", "--frames", "2", "--width", "160",
                              "--height", "90", "--audio", "off", "--startup-trace", trace});
    if (run.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << run.output);
      return;
    }
    if (ENGINE_VIEW_WATER_LIVE == 0 && has_domain) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
      continue;
    }
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    std::string trace_text;
    REQUIRE(io::read_file(trace, trace_text) == io::Status::Ok);
    JsonValue doc;
    REQUIRE(parse_json(trace_text, doc).ok);
    const JsonValue* events = doc.find("traceEvents");
    REQUIRE(events != nullptr);
    const JsonValue* file_stage = nullptr;
    for (const JsonValue& e : events->as_array()) {
      std::string_view ph, name;
      if (e.find("ph")->get_string(ph) && ph == "X" && e.find("name")->get_string(name) &&
          name == "scene file")
        file_stage = &e;
    }
    REQUIRE_MESSAGE(file_stage != nullptr, trace_text.substr(0, 2000));
    u64 file_read = 0;
    REQUIRE(file_stage->find("args")->find("read_bytes")->get_u64(file_read));
    if (file_read == 0) {
      MESSAGE("this platform does not count a process's reads");
      return;
    }
    CHECK(file_read >= k_pad);
    // And from above: a second read inside the stage itself (the reader, the rules, the early
    // resolve) would pass every sibling's bound.
    CHECK_MESSAGE(file_read < 2 * k_pad, "scene file read " << file_read << " bytes");
    // Every stage beside it: the same thread, the same parent.
    const std::string tid = write_json(*file_stage->find("tid"));
    const std::string parent = write_json(*file_stage->find("args")->find("parent"));
    u32 siblings = 0;
    for (const JsonValue& e : events->as_array()) {
      std::string_view ph, name;
      if (&e == file_stage || !e.find("ph")->get_string(ph) || ph != "X") continue;
      if (write_json(*e.find("tid")) != tid ||
          write_json(*e.find("args")->find("parent")) != parent)
        continue;
      REQUIRE(e.find("name")->get_string(name));
      u64 read = 0;
      REQUIRE(e.find("args")->find("read_bytes")->get_u64(read));
      CHECK_MESSAGE(read < k_pad, std::string(name) << " read " << read << " bytes");
      ++siblings;
    }
    CHECK(siblings > 3);
  }
}

TEST_CASE("engine-view: a scene with no live domain has no live water and no frame step time") {
  // ADR-0081 decision 12: nothing is made, so nothing is reported and nothing is timed.
  const test::TempDir tmp("live_water_none");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","name":"no live water",
      "terrain":{"size":65,"extent":96,"seed":1,"dune_height":0.05,"dune_wavelength":40}})") ==
          io::Status::Ok);
  const std::string path = tmp.file("path.json");
  REQUIRE(io::write_file(path, R"({"format":"engine.camera-path.v1","name":"none","fps":30,
      "keys":[{"time":0,"position":[-30,12,-24],"target":[0,0,0]},
              {"time":1,"position":[30,12,-24],"target":[0,0,0]}]})") == io::Status::Ok);
  const Run run = run_view({"--scene", scene, "--camera-path", path, "--benchmark",
                            tmp.file("b.jsonl"), "--repeat", "1", "--warmup", "2", "--offscreen",
                            "--width", "160", "--height", "90", "--audio", "off"});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  JsonValue summary;
  REQUIRE_MESSAGE(summary_of(run, summary), run.output);
  const JsonValue* block = summary.find("live_water");
  CHECK((block == nullptr || block->is_null()));
  const JsonValue* gpu = summary.find("gpu_ms");
  REQUIRE(gpu != nullptr);
  const JsonValue* steps = gpu->find("frame_steps");
  REQUIRE_MESSAGE(steps != nullptr, run.output);
  CHECK(number(*steps, "max") == 0.0);
}

#if ENGINE_VIEW_WATER_LIVE && ENGINE_VIEW_WATER
constexpr bool k_live_and_still = true;  // the scene names both blocks
#else
constexpr bool k_live_and_still = false;
#endif

// **The body drawn from the domain** (W192, first slice; docs/subsystems/water.md, "A body drawn
// from the live state"): content/test-scenes/live-water-drawn, a water body whose grid is the
// domain's. Every recording hands the body this frame's state, so the picture at one second and at
// two differ (the dam break's front has moved), and two runs give the same bytes at each.
TEST_CASE("engine-view: a water body drawn from a live domain moves with its state") {
  const char* relative = "content/test-scenes/live-water-drawn/scene.json";
  const std::string scene =
      test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
  const char* camera_relative = "content/test-scenes/live-water-drawn/camera.json";
  const std::string camera =
      test::data_path(std::string(ENGINE_SOURCE_DIR "/") + camera_relative, camera_relative);
  const test::TempDir tmp("live_water_drawn");
  const auto run_once = [&](const std::string& stem) {
    return run_view({"--scene", scene, "--camera-path", camera, "--offscreen", "--frames", "120",
                     "--capture-every", "60", "--capture", tmp.file(stem + ".png"), "--width",
                     "160", "--height", "90", "--audio", "off"});
  };
  const Run run = run_once("a");
  if constexpr (!k_live_and_still) {  // either capability off: the scene is refused
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    CHECK(number(*block, "ticks_stepped") == 120.0);
    std::string one, two;
    REQUIRE(io::read_file(tmp.file("a-00059.png"), one) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("a-00119.png"), two) == io::Status::Ok);
    CHECK(one != two);  // the front moved between the first second and the second
    const Run again = run_once("b");
    REQUIRE_MESSAGE(again.exit_code == 0, again.output);
    std::string again_two;
    REQUIRE(io::read_file(tmp.file("b-00119.png"), again_two) == io::Status::Ok);
    CHECK(again_two == two);
  }
}

TEST_CASE("engine-view: a hollow on the scene's own ground fills, spills and leaves, counted") {
  // W211, W212 and W225 (water_live.md, "A domain over a scene's own ground"): content/test-scenes/
  // live-water-hollow, offscreen for five minutes of the world's ticks, its water drawn by the
  // grid body over the domain. The bed is the drawn ground (the window of it under the right
  // cells), the source gives the discharge the scene states, the run-off stands in the pond at the
  // slope's foot, the full pond sheds through the open east edge and no water stands against a
  // wall, the account closes, and two runs give the same bytes.
  const test::TempDir tmp("live_water_hollow");
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, hollow_scene_text()) == io::Status::Ok);
  constexpr u32 k_hollow_frames = 18000;
  const std::vector<std::string> args = {
      "--scene", scene, "--offscreen", "--frames", std::to_string(k_hollow_frames),
      "--width", "64",  "--height",    "36",       "--audio",
      "off"};
  const Run run = run_view(args);
  if constexpr (!k_live_and_still) {  // either capability off: the scene is refused
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    REQUIRE(block->is_object());
    CHECK(std::string(block->find("tier")->as_string()) == "live");
    CHECK(std::string(block->find("bed")->as_string()) == "ground");
    CHECK(std::string(block->find("bed_ground")->as_string()) == "grid");
    CHECK(std::string(block->find("open_edges")->as_string()) == "east");
    CHECK(number(*block, "nx") == 144.0);
    CHECK(number(*block, "ny") == 112.0);
    // The bed is the drawn ground under the right cells: a window of the ground flipped or off by a
    // cell would put the bed tens of centimetres from the provider's surface on this slope.
    CHECK(number(*block, "bed_point_diff_max_m") >= 0.0);
    CHECK(number(*block, "bed_point_diff_max_m") < 0.02);
    CHECK(number(*block, "ticks_stepped") == k_hollow_frames);
    CHECK(number(*block, "ticks_dropped") == 0.0);
    CHECK(number(*block, "overruns") == 0.0);
    CHECK(block->find("body_not_drawn") == nullptr);  // the grid body is the domain's, lifted
    // The card chooses from the speeds it computes. One sub-step every tick on the RTX 5090
    // before W260's push (2026-11-29); with it, 27,306 sub-steps over the 18,000 ticks, at most
    // two, so two on 9,306 of them (2026-12-05; the count *derived*).
    REQUIRE(view_test::is_number(block->find("most_substeps")));
    CHECK(number(*block, "most_substeps") <= 2.0);
    const f64 substeps = number(*block, "substeps");
    // The sources gave the discharge the scene states over the card's time, less what is still
    // owed, to single precision's round-off a step.
    std::string scene_text;
    REQUIRE(io::read_file(scene, scene_text) == io::Status::Ok);
    JsonValue scene_json;
    REQUIRE(parse_json(scene_text, scene_json).ok);
    const JsonValue* areas = scene_json.find("live_water");  // a list of areas since W252
    REQUIRE((areas != nullptr && areas->is_array() && areas->size() == 1));
    const JsonValue* sources = (*areas)[0].find("sources");
    REQUIRE((sources != nullptr && sources->is_array() && sources->size() == 1));
    const f64 discharge = number((*sources)[0], "discharge_m3s");
    REQUIRE(discharge > 0.0);
    const f64 owed = discharge * number(*block, "time_s");
    CHECK(number(*block, "source_owed_m3") == doctest::Approx(owed));
    CHECK(std::fabs(number(*block, "source_m3") + number(*block, "source_remainder_m3") - owed) <=
          substeps / 16777216.0 * owed);
    // The run-off ends in the pond at the slope's foot, the scene's second basin (W225): the
    // summary's pools (water deeper than 5 cm at a Froude number under 0.3) whose rectangles centre
    // in that basin's circle hold 49.1 of the 62.3 m^3 the domain holds at the end on the RTX 5090
    // with W260's push, 2026-12-05 (49.3 of 63.2 before it, 2026-11-29); held to half.
    const JsonValue* basins = scene_json.find("terrain")->find("basins");
    REQUIRE((basins != nullptr && basins->is_array() && basins->size() >= 2));
    const JsonValue* centre = (*basins)[1].find("center");
    REQUIRE((centre != nullptr && centre->is_array() && centre->size() == 2));
    f64 pond_x = 0.0;
    f64 pond_z = 0.0;
    REQUIRE(((*centre)[0].get_f64(pond_x) && (*centre)[1].get_f64(pond_z)));
    const f64 pond_r = number((*basins)[1], "radius");
    const JsonValue* pools = block->find("pools");
    REQUIRE_MESSAGE((pools != nullptr && pools->is_array()), run.output);
    f64 in_pond = 0.0;
    for (usize i = 0; i < pools->size(); ++i) {
      const JsonValue& pool = (*pools)[i];
      f64 low[2] = {0.0, 0.0};
      f64 high[2] = {0.0, 0.0};
      REQUIRE(((*pool.find("min"))[0].get_f64(low[0]) && (*pool.find("min"))[1].get_f64(low[1])));
      REQUIRE(((*pool.find("max"))[0].get_f64(high[0]) && (*pool.find("max"))[1].get_f64(high[1])));
      const f64 dx = 0.5 * (low[0] + high[0]) - pond_x;
      const f64 dz = 0.5 * (low[1] + high[1]) - pond_z;
      if (dx * dx + dz * dz < pond_r * pond_r) in_pond += number(pool, "volume_m3");
    }
    REQUIRE(view_test::is_number(block->find("volume_m3")));
    CHECK(in_pond >= 0.5 * number(*block, "volume_m3"));
    // No water stands against a wall (W225: the walls stand where the ground keeps the water off
    // them), and the full pond sheds through the open edge, behind the camera: 117.7 of the 180.0
    // m^3 given on the RTX 5090 with W260's push, 2026-12-05, against an account bound of 1.23 m^3
    // (95 bounds; before the push 116.8 against 0.81, 143 bounds, 2026-11-29). Held to half of the
    // source, which is what says the pond sheds, and to fifty bounds, which says only that the
    // outflow is far above what round-off could hide (the owner, 2026-12-05): the bound counts
    // sub-steps, and at the two a tick allowed above, 36,000, it is 1.63 m^3 and the outflow 72
    // bounds (*derived*), so a hundred held only while the card took one sub-step a tick. The
    // account's drift stands some 800 times under the bound.
    const JsonValue* edges = block->find("edge_depth_m");
    REQUIRE_MESSAGE(edges != nullptr, run.output);
    for (const char* wall : {"west", "south", "north"}) {
      CAPTURE(std::string(wall));
      CHECK(number(*edges, wall) == 0.0);
    }
    CHECK(number(*edges, "east") > 0.0);
    const f64 out = number(*block, "open_out_m3");
    CHECK(out >= 0.5 * number(*block, "source_m3"));
    CHECK(out >= 50.0 * number(*block, "account_bound_m3"));
    // The account closes: held + out == tick 0 + sources + round-off.
    REQUIRE(view_test::is_number(block->find("account_drift_m3")));
    CHECK(std::fabs(number(*block, "account_drift_m3")) <= number(*block, "account_bound_m3"));
    MESSAGE("hollow: source " << number(*block, "source_m3") << " out "
                              << number(*block, "open_out_m3") << " in the pond " << in_pond
                              << " depth " << number(*block, "max_depth_m") << " held "
                              << number(*block, "volume_m3") << " drift "
                              << number(*block, "account_drift_m3") << " bound "
                              << number(*block, "account_bound_m3") << " hash "
                              << block->find("state_hash")->as_string());

    const Run again = run_view(args);
    REQUIRE_MESSAGE(again.exit_code == 0, again.output);
    JsonValue second;
    REQUIRE(summary_of(again, second));
    const JsonValue* block2 = second.find("live_water");
    REQUIRE(block2 != nullptr);
    CHECK(std::string(block2->find("state_hash")->as_string()) ==
          std::string(block->find("state_hash")->as_string()));
  }
}

TEST_CASE("engine-view: a still lake on a streamed tiles ground stays at rest, across a seam") {
  // W211 (water_live.md, "A domain over a scene's own ground"): the forest's kind of ground, a tile
  // set built from a heightfield into the test's own derived-data root. engine-content writes a
  // bowl 33 points a side at 1 m (`basin`: 5 m outside a rim of 16 m radius, 15 m below zero at
  // its centre, no roughness), and the set is cut into tiles of 16 cells, so four tiles meet at the
  // bowl's centre. Three domains, each its bed from the ground and a still level in it, walls for
  // edges, no source: one of 16 m across the four tiles' corner (both seams cross the lake), one
  // of 7 m inside one tile, its lake held by its west and south walls, and one hanging over the
  // set's edge, which loads (a tile set holds its edge past its data). Each holds: the bed came
  // from the tiles kind; the bed lies on the drawn ground within the bound the page states; the
  // lake stays at rest (its deepest point and its wet cells after 120 ticks are tick 2's) and the
  // account closes; and two runs give the same bytes.
  const test::TempDir tmp("live_water_tiles");
  const std::filesystem::path view(test::app_path(ENGINE_APP_PATH));
  const std::string content =
      (view.parent_path() / ("engine-content" + view.extension().string())).generic_string();
  const std::string field = tmp.file("basin.json");
  std::string synth_output;
  {
    const std::vector<std::string> args = {"terrain-synth", field, "--kind",       "basin",
                                           "--size",        "33",  "--spacing-mm", "1000",
                                           "--seed",        "0",   "--origin-mm",  "-16000,-16000"};
    (void)view_test::run_program(content, args, synth_output);
  }
  // origin.y is 16 m below zero, so a level_m is the world's level plus 16.
  struct Domain {
    const char* name;
    const char* place;  // the origin and the size
    f64 size_m;
    f64 level_m;
    f64 cells;
    f64 reach_m;  // the largest |x| or |z| of the field's cells under the domain
  };
  const Domain domains[3] = {
      {"seam", R"("origin": [-8, -16, -8], "size": [16, 16])", 16.0, 4.0, 64.0, 9.0},
      {"tile", R"("origin": [0.5, -16, 0.5], "size": [7, 7])", 7.0, 6.0, 28.0, 9.0},
      // Over the set's east edge (x = 16) and 4 m past it, where the set holds its edge's height:
      // no refusal, a flat bed past the edge, the level 1 m over the rim (|x z| at most 17 x 5).
      {"edge", R"("origin": [12, -16, -4], "size": [8, 8])", 8.0, 22.0, 32.0, 9.3},
  };
  for (const Domain& d : domains) {
    const std::string name = d.name;
    CAPTURE(name);
    const std::string scene = tmp.file(name + ".json");
    char block[512];
    std::snprintf(block, sizeof block,
                  R"("live_water": [{"name": "%s", "tier": "Live", %s, "cell_m": 0.25,
      "manning": 0.03, "bed_from_ground": true,
      "water": [{"min": [0, 0], "max": [%.1f, %.1f], "level_m": %.1f}]}])",
                  d.name, d.place, d.size_m, d.size_m, d.level_m);
    REQUIRE(io::write_file(scene, std::string(R"({"format": "engine.scene.v1", "name": "tiles lake",
  "terrain": {"size": 33, "extent": 16, "provider": "tiles",
    "tiles": {"heightfield": "basin.json", "cells": 16}}, )") +
                                      block + "}\n") == io::Status::Ok);
    const std::string ddc = tmp.file("ddc");
    const auto run_frames = [&scene, &ddc](u32 frames) {
      return run_view({"--scene", scene, "--offscreen", "--frames", std::to_string(frames),
                       "--width", "64", "--height", "36", "--audio", "off", "--ddc", ddc});
    };
    const Run run = run_frames(k_frames);
    if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
      // Without the capability (and in the minimal builds without the tile set's provider either):
      // refused at the load, by the registry's form of sentence.
      if (run.exit_code != 3) {
        CHECK(run.exit_code == 1);
        CHECK(run.output.find("which this build does not have") != std::string::npos);
      }
    } else if (run.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << run.output);
    } else {
      REQUIRE_MESSAGE(io::exists(field), synth_output);
      REQUIRE_MESSAGE(run.exit_code == 0, run.output);
      JsonValue summary;
      REQUIRE_MESSAGE(summary_of(run, summary), run.output);
      const JsonValue* lw = summary.find("live_water");
      REQUIRE_MESSAGE(lw != nullptr, run.output);
      REQUIRE(lw->is_object());
      CHECK(std::string(lw->find("tier")->as_string()) == "live");
      CHECK(std::string(lw->find("bed")->as_string()) == "ground");
      CHECK(std::string(lw->find("bed_ground")->as_string()) == "tiles");
      CHECK(std::string(lw->find("open_edges")->as_string()).empty());
      CHECK(number(*lw, "nx") == d.cells);
      CHECK(number(*lw, "ny") == d.cells);
      CHECK(number(*lw, "ticks_stepped") == k_frames);
      CHECK(number(*lw, "overruns") == 0.0);
      // The drawn triangles depart from the bilinear surface they sample by at most a quarter of a
      // drawn cell's twist (the page): the bowl's |d2h/dx dz| is 160 |x z| / 65536 per m^2, and
      // the drawn lattice is 0.5 m (the world's default ring 0), a quarter of a square metre.
      const f64 bound = 160.0 * d.reach_m * d.reach_m / 65536.0 * 0.25 / 4.0;
      REQUIRE(view_test::is_number(lw->find("bed_point_diff_max_m")));
      REQUIRE(view_test::is_number(lw->find("account_drift_m3")));
      CHECK(number(*lw, "bed_point_diff_max_m") <= bound);
      // Closed walls and no source: the volume is tick 0's to single precision's round-off.
      const f64 substeps = number(*lw, "substeps");
      CHECK(std::fabs(number(*lw, "volume_drift_relative")) <= substeps / 16777216.0);
      CHECK(std::fabs(number(*lw, "account_drift_m3")) <= number(*lw, "account_bound_m3"));
      CHECK(number(*lw, "volume_m3_tick0") > 1.0);
      // At rest: the deepest point and the wet cells after 120 ticks are tick 2's.
      const Run early = run_frames(2);
      REQUIRE_MESSAGE(early.exit_code == 0, early.output);
      JsonValue first;
      REQUIRE(summary_of(early, first));
      const JsonValue* lw0 = first.find("live_water");
      REQUIRE(lw0 != nullptr);
      CHECK(number(*lw, "wet_cells") == number(*lw0, "wet_cells"));
      CHECK(number(*lw, "max_depth_m") ==
            doctest::Approx(number(*lw0, "max_depth_m")).epsilon(1e-5));
      MESSAGE("tiles " << name << ": points " << number(*lw, "bed_points") << " load_ms "
                       << number(*lw, "bed_load_ms") << " diff "
                       << number(*lw, "bed_point_diff_max_m") << " bound " << bound << " volume "
                       << number(*lw, "volume_m3") << " drift "
                       << number(*lw, "volume_drift_relative") << " depth "
                       << number(*lw, "max_depth_m") << " wet " << number(*lw, "wet_cells")
                       << " hash " << lw->find("state_hash")->as_string());

      const Run again = run_frames(k_frames);
      REQUIRE_MESSAGE(again.exit_code == 0, again.output);
      JsonValue second;
      REQUIRE(summary_of(again, second));
      const JsonValue* lw2 = second.find("live_water");
      REQUIRE(lw2 != nullptr);
      CHECK(std::string(lw2->find("state_hash")->as_string()) ==
            std::string(lw->find("state_hash")->as_string()));
    }
  }
}

TEST_CASE("engine-view: a grid body that nothing lifts is said, not parked in silence") {
  // W212 (water_live.md, "A domain over a scene's own ground"): the hollow with its domain's tier
  // baked. The grid body stays parked under the ground; the load says so on stderr and the
  // summary's block says why, and the run goes on. The scene is the fixture's text with the tier
  // changed, its camera path dropped and its ground's images named from the source tree.
  std::string text = hollow_scene_text();
  const auto swap = [&text](const std::string& from, const std::string& to) {
    usize at = 0;
    usize count = 0;
    while ((at = text.find(from, at)) != std::string::npos) {
      text.replace(at, from.size(), to);
      at += to.size();
      ++count;
    }
    return count;
  };
  REQUIRE(swap("\"tier\": \"Live\"", "\"tier\": \"Baked\"") == 1);

  const test::TempDir tmp("live_water_not_drawn");
  REQUIRE(io::write_file(tmp.file("scene.json"), text) == io::Status::Ok);
  const Run run = run_view({"--scene", tmp.file("scene.json"), "--offscreen", "--frames", "2",
                            "--width", "64", "--height", "36", "--audio", "off"});
  if constexpr (!k_live_and_still) {  // either capability off: the scene is refused
    if (run.exit_code != 3) {
      CHECK(run.exit_code == 1);
      CHECK(run.output.find("which this build does not have") != std::string::npos);
    }
  } else if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
  } else {
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    CHECK(run.output.find("engine-view: water body \"hollow\" is not drawn: the domain's tier is "
                          "baked") != std::string::npos);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE(block != nullptr, run.output);
    CHECK(std::string(block->find("tier")->as_string()) == "baked");
    const JsonValue* why = block->find("body_not_drawn");
    REQUIRE_MESSAGE(why != nullptr, run.output);
    CHECK(std::string(why->as_string()) == "the domain's tier is baked");
  }
}
