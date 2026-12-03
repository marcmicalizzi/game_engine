// **A replay steps its ground as its session did, and a flight says how many frames waited for it**
// (W247, W248; replay_ground.h; docs/subsystems/tileset.md, "An offscreen replay's long frames
// (F38)"). The rule and the header's block with no GPU in every configuration; and, with a device
// and a build whose engine-view draws the erg's dunes, one walk over the world's tiles of a small
// window of the erg, sprinting across them so the ground rebuilds round it, replayed offscreen
// three ways: from a log that says nothing of its ground (waited, as every offscreen run), the same
// log with `--terrain-async`, and a log whose header says its session stepped its ground behind
// its frames, as a window's does.

#include "../fly_camera.h"
#include "../replay_ground.h"
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/input/input_log.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/flythrough.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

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

f64 number(const JsonValue* v, const char* key) {
  const JsonValue* f = v != nullptr ? v->find(key) : nullptr;
  f64 out = -1.0;
  if (f == nullptr || !f->get_f64(out)) return -1.0;
  return out;
}

std::string text(const JsonValue* v, const char* key) {
  const JsonValue* f = v != nullptr ? v->find(key) : nullptr;
  return f != nullptr && f->is_string() ? std::string(f->as_string()) : std::string();
}

#ifndef ENGINE_VIEW_TESTS_DUNES
#define ENGINE_VIEW_TESTS_DUNES 0
#endif
bool refused_without_dunes(const Run& run) {
  return ENGINE_VIEW_TESTS_DUNES == 0 && run.exit_code == 1 &&
         run.output.find("which this build does not have") != std::string::npos;
}

constexpr const char* k_waited_line = "this replay waited for its ground's rebuilds";

}  // namespace

TEST_CASE("replay ground: a replay steps its ground as its log says, unless told otherwise") {
  view::SessionHeader old_log;  // recorded before the block: no word on its ground
  view::SessionHeader window;   // a window's session since
  window.has_ground = true;
  window.ground_behind = true;
  view::SessionHeader waited = window;
  waited.ground_behind = false;
  const auto is = [](const view::GroundSteps& s, bool behind, std::string_view source) {
    return s.behind == behind && std::string_view(s.source) == source;
  };
  // Arguments: the flag, the replay's header, whether its ground moves, the tunable.
  // Not a replay: an offscreen flight waits unless the flag says otherwise.
  CHECK(is(view::offscreen_ground_steps(false, nullptr, false, false), false, "offscreen"));
  CHECK(is(view::offscreen_ground_steps(true, nullptr, false, false), true, "flag"));
  // A replay on still ground: the log's word, the tunable over it, the flag over both.
  CHECK(is(view::offscreen_ground_steps(false, &old_log, false, false), false, "offscreen"));
  CHECK(is(view::offscreen_ground_steps(false, &window, false, false), true, "log"));
  CHECK(is(view::offscreen_ground_steps(false, &waited, false, false), false, "log"));
  CHECK(is(view::offscreen_ground_steps(false, &window, false, true), false, "tunable"));
  CHECK(is(view::offscreen_ground_steps(true, &window, false, true), true, "flag"));
  CHECK(is(view::offscreen_ground_steps(true, &old_log, false, false), true, "flag"));
  // The tunable is a replay's: a flight that is not one is not told by it.
  CHECK(is(view::offscreen_ground_steps(false, nullptr, false, true), false, "offscreen"));
  // A replay whose ground moves in time waits whatever its log says, since the walker stands on
  // the fields the frames drew (W262); the flag still steps it behind, the tunable still names
  // itself, and a flight that is not a replay is not told by it.
  CHECK(is(view::offscreen_ground_steps(false, &window, true, false), false, "moving"));
  CHECK(is(view::offscreen_ground_steps(false, &old_log, true, false), false, "moving"));
  CHECK(is(view::offscreen_ground_steps(true, &window, true, false), true, "flag"));
  CHECK(is(view::offscreen_ground_steps(false, &window, true, true), false, "tunable"));
  CHECK(is(view::offscreen_ground_steps(false, nullptr, true, false), false, "offscreen"));
  CHECK(is(view::offscreen_ground_steps(true, nullptr, true, false), true, "flag"));
}

TEST_CASE(
    "replay ground: the session header's ground block round-trips, and a bad one is refused") {
  std::string error;
  view::SessionHeader none;
  JsonValue json = view::session_to_json(none);
  CHECK(json.find("ground") == nullptr);  // a header made without it writes none: fixtures stand
  for (const bool behind : {true, false}) {
    view::SessionHeader h;
    h.has_ground = true;
    h.ground_behind = behind;
    json = view::session_to_json(h);
    REQUIRE(json.find("ground") != nullptr);
    CHECK(text(json.find("ground"), "steps") == (behind ? "behind" : "waited"));
    view::SessionHeader back;
    REQUIRE_MESSAGE(view::session_from_json(json, back, &error), error);
    CHECK(back.has_ground);
    CHECK(back.ground_behind == behind);
  }
  view::SessionHeader back;
  REQUIRE(view::session_from_json(view::session_to_json(none), back, &error));
  CHECK_FALSE(back.has_ground);
  JsonValue bad = view::session_to_json(none);
  JsonValue ground = JsonValue::object();
  ground.set("steps", std::string("sometimes"));
  bad.set("ground", std::move(ground));
  CHECK_FALSE(view::session_from_json(bad, back, &error));
  CHECK(error.find("ground block") != std::string::npos);
}

TEST_CASE("replay ground: the line a replay that waited prints, and none when it did not") {
  scene::FlythroughSummary summary;
  const view::GroundSteps old_log{false, "offscreen"};
  CHECK(view::replay_ground_line(old_log, summary).empty());  // no ground in the records
  Vector<scene::FrameRecord> records;
  for (const f64 ms : {420.0, 0.0, 19.0}) {
    scene::FrameRecord r;
    r.frame = records.size();
    r.terrain = scene::FrameTerrain{};
    r.terrain->wait_ms = ms;
    records.push_back(r);
  }
  view::finish_ground_waits(old_log, {records.data(), records.size()}, summary);
  REQUIRE(summary.ground_waits.has_value());
  CHECK(summary.ground_waits->steps == "waited");
  CHECK(summary.ground_waits->source == "offscreen");
  CHECK(summary.ground_waits->frames == 2);
  const std::string line = view::replay_ground_line(old_log, summary);
  CHECK(line.find(k_waited_line) != std::string::npos);
  CHECK(line.find("in 2 frames, 439.0 ms") != std::string::npos);
  CHECK(line.find("--terrain-async") != std::string::npos);
  CHECK(line.back() == '\n');
  CHECK(line.find('\n') == line.size() - 1);  // one line
  // Stepped behind, it waited for nothing, and says nothing.
  for (scene::FrameRecord& r : records)
    r.terrain->wait_ms = 0.0;
  summary.ground_waits.reset();
  view::finish_ground_waits(view::GroundSteps{true, "log"}, {records.data(), records.size()},
                            summary);
  REQUIRE(summary.ground_waits.has_value());
  CHECK(summary.ground_waits->steps == "behind");
  CHECK(summary.ground_waits->source == "log");
  CHECK(view::replay_ground_line(view::GroundSteps{true, "log"}, summary).empty());
  // A replay that waited because its ground moves says so (W262).
  for (scene::FrameRecord& r : records)
    r.terrain->wait_ms = 19.0;
  summary.ground_waits.reset();
  const view::GroundSteps moving{false, "moving"};
  view::finish_ground_waits(moving, {records.data(), records.size()}, summary);
  REQUIRE(summary.ground_waits.has_value());
  CHECK(summary.ground_waits->source == "moving");
  const std::string moved = view::replay_ground_line(moving, summary);
  CHECK(moved.find(k_waited_line) != std::string::npos);
  CHECK(moved.find("its ground moves in time") != std::string::npos);
  CHECK(moved.find('\n') == moved.size() - 1);
}

TEST_CASE("replay ground: a walk stepped behind its frames waits for nothing and walks the same") {
  const test::TempDir tmp("engine_view_replay_ground");
  const std::string committed =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/desert-erg/scene.json",
                      "content/test-scenes/desert-erg/scene.json");
  if (!test::path_exists(committed)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  std::string source;
  REQUIRE(io::read_file(committed, source) == io::Status::Ok);
  JsonValue erg;
  REQUIRE(parse_json(source, erg).ok);
  // A 128 m window of the erg at 2 m drawn from the world's tiles: 16 m tiles in two rings, so a
  // walker sprinting across them makes the ground rebuild round it several times.
  JsonValue terrain = *erg.find("terrain");
  terrain.set("size", static_cast<u64>(65));
  terrain.set("extent", JsonValue(64.0));
  erg.set("terrain", std::move(terrain));
  JsonValue world;
  REQUIRE(parse_json(R"({"ground":true,"tile_size":16,"rings":[{"radius":1.5,"ground_cells":16},
                                                               {"radius":4,"ground_cells":8}]})",
                     world)
              .ok);
  erg.set("world", std::move(world));
  const std::string scene = tmp.file("erg-tiles.json");
  REQUIRE(io::write_file(scene, write_json(erg)) == io::Status::Ok);

  // Walking from the first tick 36 m east of the window, looking east: two seconds of sprint at
  // 20 m/s (the header's own walk numbers), 40 m over the tiles.
  constexpr u32 k_w = 26;
  constexpr u32 k_shift = 225;
  input::InputLog keys;
  keys.set_map(view::default_fly_map());
  const auto key = [&](u64 tick, u32 code, bool down) {
    keys.record(input::RawEvent{SimTick{tick}, input::Source::Key, code, down ? 1.0f : 0.0f, 0});
  };
  key(10, k_shift, true);
  key(10, k_w, true);
  key(490, k_w, false);
  key(490, k_shift, false);
  view::SessionHeader header;
  header.ticks = 500;
  header.scene = scene;
  header.start.position = WorldPos{100.0, 300.0, 0.0};
  header.start.yaw = -1.5707963f;
  header.start.pitch = -0.17453292f;
  header.has_walk = true;
  header.walking = true;
  header.walk.sprint = 20.0f;
  // The log as it was before the block (no word on its ground), and as a window writes it now.
  keys.set_session(view::session_to_json(header));
  const std::string old_log = tmp.file("old.jsonl");
  REQUIRE(keys.save(old_log) == io::Status::Ok);
  header.has_ground = true;
  header.ground_behind = true;
  keys.set_session(view::session_to_json(header));
  const std::string window_log = tmp.file("window.jsonl");
  REQUIRE(keys.save(window_log) == io::Status::Ok);

  const std::string ddc = tmp.file("ddc");
  const auto replay_log = [&](const std::string& file, std::initializer_list<const char*> more) {
    std::vector<std::string> args = {
        "--replay-input", file, "--scene", scene, "--offscreen", "--width", "64",
        "--height",       "48", "--audio", "off", "--ddc",       ddc};
    for (const char* a : more)
      args.push_back(a);
    return run_view(args);
  };
  struct Replayed {
    Run run;
    JsonValue summary{};  // a default of its own: `Replayed{run}` stops short of it (Clang, GCC)
    const JsonValue* waits = nullptr;
    const JsonValue* walk = nullptr;
    const JsonValue* trajectory = nullptr;
  };
  const auto read_back = [&](Replayed& r) {
    REQUIRE_MESSAGE(r.run.exit_code == 0, r.run.output);
    REQUIRE_MESSAGE(summary_of(r.run, r.summary), r.run.output);
    r.waits = r.summary.find("ground_waits");
    REQUIRE_MESSAGE((r.waits != nullptr && r.waits->is_object()), r.run.output);
    const JsonValue* interactive = r.summary.find("interactive");
    REQUIRE(interactive != nullptr);
    r.walk = interactive->find("walk");
    r.trajectory = interactive->find("trajectory");
    REQUIRE(r.walk != nullptr);
    REQUIRE(r.trajectory != nullptr);
  };

  // The log that says nothing: waited, as every offscreen replay before the block.
  Replayed waited{replay_log(old_log, {})};
  if (waited.run.exit_code == 3 || refused_without_dunes(waited.run)) {
    MESSAGE("engine-view unavailable here: " << waited.run.output);
    return;
  }
  read_back(waited);
  const JsonValue* rings = waited.summary.find("time_lapse") != nullptr
                               ? waited.summary.find("time_lapse")->find("rings")
                               : nullptr;
  REQUIRE_MESSAGE(rings != nullptr, waited.run.output);
  MESSAGE("waited: " << number(rings, "rebuilds") << " rebuilds, " << number(waited.waits, "frames")
                     << " frames waited " << number(waited.waits, "sum_ms") << " ms (the first "
                     << number(waited.waits, "first_ms") << " ms); walked "
                     << number(waited.walk, "distance_m") << " m");
  // The premise: the ground rebuilt round the walker, and the walk went across it.
  CHECK(text(rings, "layout") == "tiles");
  CHECK(number(rings, "rebuilds") >= 2.0);
  CHECK(number(waited.walk, "distance_m") > 30.0);
  // W248: the summary says how many frames waited, and the replay says so on a line of its own.
  CHECK(text(waited.waits, "steps") == "waited");
  CHECK(text(waited.waits, "source") == "offscreen");
  CHECK(number(waited.waits, "threshold_ms") == renderer::k_ground_wait_frame_ms);
  CHECK(number(waited.waits, "frames") >= 1.0);
  CHECK(number(waited.waits, "sum_ms") > renderer::k_ground_wait_frame_ms);
  CHECK(waited.run.output.find(k_waited_line) != std::string::npos);

  // The same log with --terrain-async: stepped behind, nothing waited for, nothing said.
  Replayed flagged{replay_log(old_log, {"--terrain-async"})};
  read_back(flagged);
  CHECK(text(flagged.waits, "steps") == "behind");
  CHECK(text(flagged.waits, "source") == "flag");
  CHECK(number(flagged.waits, "frames") == 0.0);
  CHECK(flagged.run.output.find(k_waited_line) == std::string::npos);

  // W247: a log whose header says its session stepped its ground behind its frames replays the
  // same way with no flag — no rebuild waited for — and walks the waiting run's walk to the bit.
  Replayed behind{replay_log(window_log, {})};
  read_back(behind);
  MESSAGE("stepped behind by its log: " << number(behind.waits, "frames") << " frames waited");
  CHECK(text(behind.waits, "steps") == "behind");
  CHECK(text(behind.waits, "source") == "log");
  CHECK(number(behind.waits, "frames") == 0.0);
  CHECK(behind.run.output.find(k_waited_line) == std::string::npos);
  CHECK(text(behind.walk, "hash") == text(waited.walk, "hash"));
  CHECK(write_json(*behind.trajectory) == write_json(*waited.trajectory));
  CHECK(text(flagged.walk, "hash") == text(waited.walk, "hash"));
}
