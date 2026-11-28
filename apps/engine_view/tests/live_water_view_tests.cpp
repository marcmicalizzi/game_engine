// End to end: a scene's live domain of water in engine-view (roadmap W191;
// docs/subsystems/water_live.md, "A scene's domain"; ADR-0081). The committed dam break,
// content/test-scenes/live-water, offscreen: every frame owes one 60 Hz tick, the summary's
// `live_water` block says each was stepped and none dropped or ran out of sub-steps, the water's
// volume at the end is tick 0's to single precision's round-off, and two runs give the same bytes.
// A build without the capability refuses the scene with the registry's form of sentence, which is
// what the case checks there.
#include "view_process.h"

#include <core/json/json.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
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
  for (const std::string& a : args) argv.push_back(a);
  Run run;
  run.exit_code = view_test::run_program(
      std::span<const std::string_view>(argv.data(), argv.size()), run.output);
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

void check_live(const Run& run, const std::vector<std::string>& args);

}  // namespace

TEST_CASE("engine-view: a live domain steps one 60 Hz tick a frame and keeps its water") {
  const std::vector<std::string> args = {"--scene",  scene_path(), "--offscreen", "--frames",
                                         std::to_string(k_frames), "--width", "160", "--height",
                                         "90",       "--audio",    "off"};
  const Run run = run_view(args);
  if constexpr (ENGINE_VIEW_WATER_LIVE == 0) {
    // msvc-minimal and every build without the capability: refused at the load, by name.
    CHECK(run.exit_code == 1);
    CHECK(run.output.find("which this build does not have") != std::string::npos);
  } else {
    check_live(run, args);
  }
}

namespace {

void check_live(const Run& run, const std::vector<std::string>& args) {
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
  // Closed walls and no source: what the card adds to the volume is single precision's round-off,
  // at most about an ulp of the water a step (water_live_device_tests.cpp's argument).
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

}  // namespace
