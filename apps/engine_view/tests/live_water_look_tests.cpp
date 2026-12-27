// End to end: the switch for looking at a mixed area live, `water_live.mixed.look` (roadmap W335,
// W254's first stage; ADR-0083 decision 6(b); docs/experiments/water-tile-bodies.md), on the
// committed fixture content/test-scenes/live-water-mixed: a brook on flat ground, a mixed area
// round it and a grid body on each of its tiles' squares. Off (its default), the area is carried
// baked as it always was: the summary's `tier` and `baked_because`, and a capture the same bytes as
// the same scene with neither the area nor its two bodies (parked under the ground, they draw
// nothing). On, the reach steps as W253's tiles and each awake tile is drawn by its body: the load
// says what the live water lacks once, the bodies drawn are the awake tiles with one at every
// recording, and the picture differs from the same scene's with its bodies cut out. Either way the
// walker's and a game module's water are the baked answer, since the reader keeps every channel's
// description and only leaves its sheet undrawn.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>
#if ENGINE_VIEW_WATER
#include <systems/water/channel.h>
#include <systems/water/query.h>
#include <systems/water/water.h>
#endif

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cctype>
#include <cmath>
#include <memory>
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

// The summary line: the last line of output that is a JSON object. `[[maybe_unused]]`, as the next
// two: a build without live water calls them only in branches it discards.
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

[[maybe_unused]] usize count_of(const std::string& text, const std::string& what) {
  usize n = 0;
  for (usize at = text.find(what); at != std::string::npos; at = text.find(what, at + what.size()))
    ++n;
  return n;
}

std::string fixture() {
  return test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/live-water-mixed/scene.json",
                         "content/test-scenes/live-water-mixed/scene.json");
}

// `text` with its list `"key": [...]` taken out, and the comma that joined it to its neighbour.
std::string cut_list(std::string text, const std::string& key) {
  const usize at = text.find("\"" + key + "\":");
  REQUIRE(at != std::string::npos);
  usize end = text.find('[', at);
  REQUIRE(end != std::string::npos);
  i32 depth = 0;
  for (; end < text.size(); ++end) {
    if (text[end] == '[') ++depth;
    if (text[end] == ']' && --depth == 0) break;
  }
  REQUIRE(end < text.size());
  ++end;
  usize next = end;
  while (next < text.size() && std::isspace(static_cast<unsigned char>(text[next])) != 0)
    ++next;
  if (next < text.size() && text[next] == ',') return text.erase(at, next + 1 - at);
  const usize comma = text.rfind(',', at);
  REQUIRE(comma != std::string::npos);
  return text.erase(comma, end - comma);
}

// Looking across the brook from its south bank.
std::string camera_text() {
  return R"({"format":"engine.camera-path.v1","name":"over the brook","fps":30,
      "keys":[{"time":0,"position":[0,9,-10],"target":[0,0,8]},
              {"time":1,"position":[0,9,-10],"target":[0,0,8]}]})";
}

}  // namespace

#if ENGINE_VIEW_WATER
constexpr bool k_water = true;  // the brook and the bodies (a mixed area needs no live capability)
constexpr bool k_look = ENGINE_VIEW_WATER_LIVE != 0;  // and the switch
#else
constexpr bool k_water = false;
constexpr bool k_look = false;
#endif

// Each build's half is written in the case, never in a helper only one build calls
// (-Wunneeded-internal-declaration, linux-clang-minimal).
TEST_CASE("engine-view: a mixed area with the look switch off draws and answers as it always did") {
  const test::TempDir tmp("live_water_look_off");
  std::string text;
  REQUIRE(io::read_file(fixture(), text) == io::Status::Ok);
  // The reference: the same scene with neither the area nor its two grid bodies, the brook alone (a
  // grid body with no area is refused at the load; with the switch off the fixture's are parked
  // under the ground and draw nothing). The base's own binary's picture of the fixture is compared
  // once by a run, not here (docs/experiments/water-tile-bodies.md).
  REQUIRE(io::write_file(tmp.file("none.json"), cut_list(cut_list(text, "live_water"), "water")) ==
          io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("camera.json"), camera_text()) == io::Status::Ok);
  const auto run_scene = [&tmp](const std::string& scene, const char* png) {
    return run_view({"--scene", scene, "--camera-path", tmp.file("camera.json"), "--offscreen",
                     "--frames", "2", "--capture", tmp.file(png), "--width", "160", "--height",
                     "90", "--audio", "off"});
  };
  const Run none = run_scene(tmp.file("none.json"), "none.png");
  if (none.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << none.output);
    return;
  }
  if constexpr (!k_water) {  // no water capability: the brook is refused
    CHECK(none.exit_code == 1);
    CHECK(none.output.find("which this build does not have") != std::string::npos);
  } else {
    REQUIRE_MESSAGE(none.exit_code == 0, none.output);
    const Run off = run_scene(fixture(), "off.png");
    REQUIRE_MESSAGE(off.exit_code == 0, off.output);
    CHECK(count_of(off.output, "water_live.mixed.look") == 0u);
    std::string a, b;
    REQUIRE(io::read_file(tmp.file("none.png"), a) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("off.png"), b) == io::Status::Ok);
    CHECK(a.size() > 0);
    CHECK(a == b);
    if constexpr (k_look) {
      // W252's line and summary, unchanged: carried baked, and why.
      CHECK(count_of(off.output, "engine-view: live water \"brook-area\" is a mixed area: ") == 1u);
      JsonValue summary;
      REQUIRE_MESSAGE(summary_of(off, summary), off.output);
      const JsonValue* block = summary.find("live_water");
      REQUIRE_MESSAGE((block != nullptr && block->is_object()), off.output);
      CHECK(std::string(block->find("tier")->as_string()) == "mixed");
      const JsonValue* because = block->find("baked_because");
      REQUIRE(because != nullptr);
      CHECK(std::string(because->as_string()).find("ADR-0083 decision 6") != std::string::npos);
      CHECK(block->find("look") == nullptr);
      // Switched on, the same frame is not the baked one: the brook's sheet is gone where the
      // tiles draw (that the bodies draw is the next case's).
      const Run on =
          run_view({"--scene", fixture(), "--camera-path", tmp.file("camera.json"), "--offscreen",
                    "--frames", "2", "--capture", tmp.file("on.png"), "--width", "160", "--height",
                    "90", "--audio", "off", "--tunable", "water_live.mixed.look=true"});
      REQUIRE_MESSAGE(on.exit_code == 0, on.output);
      std::string c;
      REQUIRE(io::read_file(tmp.file("on.png"), c) == io::Status::Ok);
      CHECK(c != b);
    }
  }
}

TEST_CASE("engine-view: the look switch steps a mixed area's tiles and draws each by its body") {
  const test::TempDir tmp("live_water_look_on");
  if constexpr (!k_look) {
    MESSAGE("this build has no live water: the switch is not registered");
  } else {
    // Sixty ticks, one a frame: the stand-ins (no walker) wake both tiles at the first tick.
    const Run on =
        run_view({"--scene", fixture(), "--offscreen", "--frames", "60", "--width", "64",
                  "--height", "36", "--audio", "off", "--tunable", "water_live.mixed.look=true"});
    if (on.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << on.output);
      return;
    }
    REQUIRE_MESSAGE(on.exit_code == 0, on.output);
    // Said once at the load, with what it lacks; W252's carried-baked line is not said.
    CHECK_MESSAGE(count_of(on.output,
                           "engine-view: live water \"brook-area\" is a mixed area "
                           "stepped and drawn live by water_live.mixed.look") == 1u,
                  on.output);
    CHECK(count_of(on.output, "for looking only (ADR-0083 decision 6(b)): it lacks") == 1u);
    CHECK(count_of(on.output, "is a mixed area: ") == 0u);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(on, summary), on.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->is_object()), on.output);
    const JsonValue* look = block->find("look");
    REQUIRE_MESSAGE((look != nullptr && look->is_object()), on.output);
    CHECK(std::string(look->find("reach")->as_string()) == "brook");
    // Two tiles on the world grid, each with its body, both awake and drawn, at every recording.
    CHECK(number(*look, "tiles") == 2.0);
    CHECK(number(*look, "tiles_bodied") == 2.0);
    CHECK(number(*look, "tiles_awake") == 2.0);
    // W405: how many of them the ground keeps at the fine cell, reported whatever the range is.
    CHECK(number(*look, "tiles_ground_fine") >= 0.0);
    CHECK(number(*look, "bodies_drawn") == 2.0);
    CHECK(number(*look, "most_bodies_drawn") == 2.0);
    CHECK(number(*look, "bodies_appeared") == 2.0);
    CHECK(number(*look, "bodies_left") == 0.0);
    CHECK(number(*look, "recordings") >= 60.0);
    CHECK(number(*look, "recordings_mismatched") == 0.0);
    CHECK(number(*look, "ticks") == 60.0);
    CHECK(number(*look, "wakes") == 2.0);
    // The area's account closes within its rounding (W253's relation; tiles.h).
    REQUIRE(view_test::is_number(look->find("account_drift_m3")));
    const f64 drift = number(*look, "account_drift_m3");
    CHECK(number(*look, "woken_m3") > 0.0);
    CHECK(std::fabs(drift) <= number(*look, "account_bound_m3"));
    MESSAGE("look: tiles " << number(*look, "tiles") << ", most bodies "
                           << number(*look, "most_bodies_drawn") << ", wake tick "
                           << number(*look, "wake_tick_ms_max") << " ms, tick "
                           << number(*look, "tick_ms_max") << " ms, pages "
                           << number(*look, "pages_made") << ", drift " << drift << " of "
                           << number(*look, "account_bound_m3"));
  }
}

TEST_CASE("engine-view: a steady flight with the look switch on allocates only at its wake") {
  // W336 (docs/experiments/water-tile-bodies.md, "What it costs"; renderer.md, "The frame loop
  // allocates nothing"): with the switch on, W253's check every 30 ticks made three small lists,
  // so frames 29, 59 and 89 of every repeat allocated. The flight is the fixture's over 96 frames,
  // twice, after 12 warm-up frames each: a repeat starts the tiles again at its first warm-up
  // frame, a warm-up frame steps no tick, and the first recorded frame's tick is the one where the
  // stand-ins wake both tiles (the summary's `wakes`: 2, `retires`: 0, as the second case holds).
  // So in each repeat frame 0 is the wake's, and every other frame's record must count no
  // allocation on the frame's thread, read from the record's own `allocations`. The second repeat
  // is held, as the frame-loop cases hold a second flight; the first is reported.
  const test::TempDir tmp("live_water_look_steady");
  if constexpr (!k_look) {
    MESSAGE("this build has no live water: the switch is not registered");
  } else {
    REQUIRE(io::write_file(tmp.file("camera.json"), camera_text()) == io::Status::Ok);
    const Run run = run_view({"--scene",
                              fixture(),
                              "--camera-path",
                              tmp.file("camera.json"),
                              "--offscreen",
                              "--benchmark",
                              tmp.file("steady.jsonl"),
                              "--frames",
                              "96",
                              "--repeat",
                              "2",
                              "--warmup",
                              "12",
                              "--warmup-seconds",
                              "0",
                              "--width",
                              "160",
                              "--height",
                              "96",
                              "--audio",
                              "off",
                              "--tunable",
                              "water_live.mixed.look=true"});
    if (run.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << run.output);
      return;
    }
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(run, summary), run.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->find("look") != nullptr), run.output);
    const JsonValue& look = *block->find("look");
    // The last repeat's: 96 ticks, three checks, both tiles woken once and never retired.
    CHECK(number(look, "ticks") == 96.0);
    CHECK(number(look, "wakes") == 2.0);
    CHECK(number(look, "retires") == 0.0);
    std::string text;
    REQUIRE(io::read_file(tmp.file("steady.jsonl"), text) == io::Status::Ok);
    u32 records = 0;
    f64 wake[2] = {0.0, 0.0};   // frame 0's allocations, by repeat
    f64 other[2] = {0.0, 0.0};  // every other frame's
    std::string listed;         // the first other frames that allocated, for the message
    u32 count = 0;
    usize begin = 0;
    while (begin < text.size()) {
      usize end = text.find('\n', begin);
      if (end == std::string::npos) end = text.size();
      const std::string line = text.substr(begin, end - begin);
      begin = end + 1;
      if (line.empty()) continue;
      JsonValue value;
      REQUIRE_MESSAGE(parse_json(line, value).ok, line);
      if (value.find("format") != nullptr) continue;  // the flight's summary
      ++records;
      const f64 repeat = number(value, "repeat");
      const f64 frame = number(value, "frame");
      const f64 made = number(value, "allocations");
      REQUIRE_MESSAGE(made >= 0.0, "a record without `allocations`: " << line.substr(0, 200));
      REQUIRE((repeat == 0.0 || repeat == 1.0));
      const u32 r = repeat == 1.0 ? 1u : 0u;
      if (frame == 0.0) {
        wake[r] += made;
        continue;
      }
      other[r] += made;
      if (made > 0.0 && count < 8)
        listed += (count++ > 0 ? ", " : "") + std::string("repeat ") +
                  std::to_string(static_cast<u32>(repeat)) + " frame " +
                  std::to_string(static_cast<u32>(frame)) + ": " +
                  std::to_string(static_cast<u32>(made));
    }
    MESSAGE("look steady: the wake's frame " << wake[0] << " and " << wake[1]
                                             << " allocations, the other frames " << other[0]
                                             << " and " << other[1] << " (repeats 0 and 1)"
                                             << (listed.empty() ? std::string() : ": " + listed));
    CHECK(records == 192u);
    CHECK(wake[1] > 0.0);  // the count sees the tiles: the wake makes their pages and grids
    CHECK_MESSAGE(other[1] == 0.0, listed << '\n' << run.output);
  }
}

TEST_CASE("engine-view: with the look switch on the tiles' bodies draw the brook") {
  // The fixture with the switch on against the same scene with its two grid bodies cut out, so no
  // tile has a body to draw it: the sheet is gone from both, and the pictures differ by what the
  // bodies draw, compared over the whole picture (the ids channel is not read here).
  const test::TempDir tmp("live_water_look_bodies");
  std::string text;
  REQUIRE(io::read_file(fixture(), text) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("bodiless.json"), cut_list(text, "water")) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("camera.json"), camera_text()) == io::Status::Ok);
  if constexpr (!k_look) {
    MESSAGE("this build has no live water: the switch is not registered");
  } else {
    const auto run_on = [&tmp](const std::string& scene, const char* png) {
      return run_view({"--scene", scene, "--camera-path", tmp.file("camera.json"), "--offscreen",
                       "--frames", "2", "--capture", tmp.file(png), "--width", "160", "--height",
                       "90", "--audio", "off", "--tunable", "water_live.mixed.look=true"});
    };
    const Run with = run_on(fixture(), "with.png");
    if (with.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << with.output);
      return;
    }
    REQUIRE_MESSAGE(with.exit_code == 0, with.output);
    const Run without = run_on(tmp.file("bodiless.json"), "without.png");
    REQUIRE_MESSAGE(without.exit_code == 0, without.output);
    CHECK_MESSAGE(count_of(without.output, "in 2 tiles, 0 of them with a grid body") == 1u,
                  without.output);
    JsonValue summary;
    REQUIRE_MESSAGE(summary_of(without, summary), without.output);
    const JsonValue* block = summary.find("live_water");
    REQUIRE_MESSAGE((block != nullptr && block->find("look") != nullptr), without.output);
    CHECK(number(*block->find("look"), "tiles_bodied") == 0.0);
    CHECK(number(*block->find("look"), "bodies_drawn") == 0.0);
    std::string a, b;
    REQUIRE(io::read_file(tmp.file("with.png"), a) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("without.png"), b) == io::Status::Ok);
    CHECK(a.size() > 0);
    CHECK(a != b);
  }
}
#if ENGINE_VIEW_WATER
TEST_CASE("engine-view: the walker's and a game module's water keep the baked answer under look") {
  // The scene read as engine-view reads it with the switch off and on: the same water descriptions
  // (the brook's sheet has no instance with it on, nothing else differs), and the same answer at
  // every point of the area and round it, from the walker's depth and a game module's query, built
  // as main.cpp's Wading builds them.
  struct Answers {
    renderer::SceneDesc desc;
    Vector<water::Body> bodies;
    std::unique_ptr<renderer::TerrainSampler> terrain;
    scene_gen::Ground ground;
    water::WaterQuery query;
  };
  const auto read = [](bool look, Answers& out) {
    renderer::SceneFileOptions options;
    options.live_water = true;
    options.live_water_look = look;
    std::string error;
    REQUIRE_MESSAGE(renderer::read_scene_file(fixture(), options, out.desc, error), error);
    for (const renderer::SceneMeshInfo& info : out.desc.mesh_info) {
      if (!info.water.has_value()) continue;
      water::Channel channel;
      if (info.water->channel && water::read_channel(info.water->channel_source, channel, nullptr))
        out.query.add_channel(std::move(channel));
      water::Body body;
      if (water::read_body(info.water->body, body, nullptr)) out.bodies.push_back(std::move(body));
    }
    out.terrain = std::make_unique<renderer::TerrainSampler>(out.desc.terrain);
    REQUIRE(out.terrain->ok());
    out.ground = out.terrain->provider().view();
    out.query.prepare(&out.ground);
  };
  Answers off, on;
  read(false, off);
  read(true, on);
  CHECK(off.desc.mesh_info.size() == on.desc.mesh_info.size());
  CHECK(on.desc.instances.size() + 1 == off.desc.instances.size());  // the brook's sheet
  CHECK(off.bodies.size() == on.bodies.size());
  u32 differ = 0;
  u32 wet = 0;
  for (f64 z = -4.0; z <= 20.0; z += 0.37) {
    for (f64 x = -20.0; x <= 20.0; x += 0.37) {
      const WorldPos at{x, 0.0, z};
      water::WaterPoint a, b;
      off.query.sample(at, a);
      on.query.sample(at, b);
      const f32 da = water::depth_at({off.bodies.data(), off.bodies.size()}, off.ground, at);
      const f32 db = water::depth_at({on.bodies.data(), on.bodies.size()}, on.ground, at);
      if (a.wet != b.wet || a.level != b.level || a.depth != b.depth || a.index != b.index ||
          a.source != b.source || da != db)
        ++differ;
      wet += a.wet ? 1u : 0u;
    }
  }
  CHECK(differ == 0u);
  CHECK(wet > 0u);  // the brook answers wet
  MESSAGE("queries: " << wet << " wet points, " << differ << " differ");
}
#endif
