// End to end: a game switches the frame accumulation in a live window (hotload ABI 15, roadmap
// R496; docs/subsystems/apps.md, "The accumulation, switched by a game"). The fixture
// walk_poc_accumulation throws its setting on fixed ticks; the window, on the test's own desktop
// (view_process.h), draws each side in turn with no reload, records itself, and the recording
// replays native, offscreen, to the same bytes twice and to the game's own answers.

#include "../fly_camera.h"
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/input/input_log.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

using namespace engine;

// Compiled only with the hotload capability, and the path is there only with the fixture.
#ifdef WALK_POC_ACCUMULATION_PATH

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

const JsonValue* at(const JsonValue& v, std::initializer_list<const char*> path) {
  const JsonValue* p = &v;
  for (const char* key : path)
    p = p != nullptr && p->is_object() ? p->find(key) : nullptr;
  return p;
}

f64 number_at(const JsonValue& v, std::initializer_list<const char*> path) {
  const JsonValue* p = at(v, path);
  f64 out = -1.0;
  return p != nullptr && p->get_f64(out) ? out : -1.0;
}

std::string text_at(const JsonValue& v, std::initializer_list<const char*> path) {
  const JsonValue* p = at(v, path);
  return p != nullptr && p->is_string() ? std::string(p->as_string()) : std::string("missing");
}

}  // namespace

TEST_CASE("engine-view: a game switches the accumulation in a live window and replays native") {
  if (!test::bundle_root().empty()) {
    MESSAGE("game modules are not part of a test bundle; skipped");
    return;
  }
  const test::TempDir tmp("engine_view_game_accumulation");
  // The renderer's own waves: no capability is needed to draw them.
  const std::string scene = tmp.file("waves.json");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","name":"waves",
      "terrain":{"size":65,"extent":64,"seed":3,"dune_height":0.2,"dune_wavelength":30}})") ==
          io::Status::Ok);
  const std::filesystem::path built(WALK_POC_ACCUMULATION_PATH);
  const std::string module = tmp.file("walk_poc_accumulation" + built.extension().string());
  std::error_code ec;
  std::filesystem::copy_file(built, std::filesystem::path(module), ec);
  REQUIRE_MESSAGE(!ec, ec.message());
  // Standing until the fixture ends the run at tick 1680, seven seconds: it turns the setting on at
  // 60 and off at 1200, so on has under five seconds to be made in and off two.
  input::InputLog keys;
  keys.set_map(view::default_fly_map());
  view::SessionHeader header;
  header.ticks = 1920;
  header.scene = scene;
  keys.set_session(view::session_to_json(header));
  const std::string inject = tmp.file("inject.jsonl");
  REQUIRE(keys.save(inject) == io::Status::Ok);
  const std::string recorded = tmp.file("recorded.jsonl");
  const std::string ddc = tmp.file("ddc");
  const Run live = run_view({"--interactive",  "--walk",         "--start", "0,3,10",
                             "0,-8.6",         "--inject-input", inject,    "--record-input",
                             recorded,         "--scene",        scene,     "--game",
                             module,           "--width",        "320",     "--height",
                             "180",            "--no-vsync",     "--ddc",   ddc});
  if (live.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << live.output);
    return;
  }
  REQUIRE_MESSAGE(live.exit_code == 0, live.output);
  JsonValue a;
  REQUIRE_MESSAGE(summary_of(live, a), live.output);
  const JsonValue* game = at(a, {"interactive", "game"});
  REQUIRE(game != nullptr);
  CHECK(number_at(*game, {"result", "on"}) == 0.0);
  CHECK(number_at(*game, {"result", "played_on"}) == 0.0);
  CHECK(number_at(*game, {"result", "played_off"}) == 0.0);
  const JsonValue* drawn = at(*game, {"graphics", "accumulation_drawn"});
  REQUIRE(drawn != nullptr);
  CHECK(text_at(*game, {"graphics", "accumulation"}) == "off");
  CHECK_FALSE(drawn->as_bool());
  const f64 switches = number_at(*game, {"graphics", "accumulation_switches"});
  MESSAGE("the live window switched " << switches << " times");
  if (live.output.find("the accumulation could not be switched on") != std::string::npos) {
    MESSAGE("no room for the accumulation on this card: the switch is not held here");
  } else {
    // On from tick 60 and off from 1200; the throw at 3 is taken back at 6 before a frame has it,
    // or is drawn and given back where a slow first frame let both ticks' frames see it.
    CHECK((switches == 2.0 || switches == 4.0));
  }
  CHECK(number_at(*game, {"graphics", "accumulation_held"}) == 0.0);

  // What the game was told is in the recording.
  input::InputLog log;
  std::string error;
  REQUIRE(log.load(recorded, &error) == io::Status::Ok);
  view::SessionHeader told;
  REQUIRE_MESSAGE(view::session_from_json(log.session(), told, &error), error);
  REQUIRE(told.game_accumulation.is_object());
  CHECK(text_at(told.game_accumulation, {"set"}) == "off");

  // The runs' lengths beside their hashes, printed green or red (W442): a hash is a link a tick, so
  // two that differ are a count that differs before they are a camera that does.
  const auto flown = [](const JsonValue& run) {
    const f64 ticks = number_at(run, {"interactive", "trajectory", "ticks"});
    return std::to_string(static_cast<i64>(ticks)) + " (" +
           text_at(run, {"interactive", "trajectory", "hash"}) + ")";
  };
  std::string lengths = "ticks flown: live " + flown(a);
  std::string pictures[2];
  for (u32 i = 0; i < 2; ++i) {
    CAPTURE(i);
    const std::string capture = tmp.file("replay-" + std::to_string(i) + ".png");
    const Run replay =
        run_view({"--replay-input", recorded, "--offscreen", "--game", module, "--width", "320",
                  "--height", "180", "--ddc", ddc, "--capture", capture});
    REQUIRE_MESSAGE(replay.exit_code == 0, replay.output);
    JsonValue b;
    REQUIRE_MESSAGE(summary_of(replay, b), replay.output);
    lengths += ", replay " + flown(b);
    const JsonValue* again = at(b, {"interactive", "game"});
    REQUIRE(again != nullptr);
    REQUIRE(at(*again, {"result"}) != nullptr);
    CHECK(write_json(*at(*again, {"result"})) == write_json(*at(*game, {"result"})));
    CHECK(number_at(*again, {"graphics", "accumulation_switches"}) == 0.0);
    CHECK(number_at(*again, {"graphics", "accumulation_held"}) >= 2.0);
    CHECK_FALSE(at(*again, {"graphics", "accumulation_drawn"})->as_bool());
    REQUIRE(at(b, {"interactive", "trajectory", "hash"}) != nullptr);
    CHECK(write_json(*at(b, {"interactive", "trajectory", "hash"})) ==
          write_json(*at(a, {"interactive", "trajectory", "hash"})));
    REQUIRE(io::read_file(capture, pictures[i]) == io::Status::Ok);
  }
  MESSAGE(lengths << "; the run ended at tick " << number_at(*game, {"last_tick"}));
  CHECK_FALSE(pictures[0].empty());
  CHECK(pictures[0] == pictures[1]);
}

#endif  // WALK_POC_ACCUMULATION_PATH
