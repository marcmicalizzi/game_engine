// **A replay repeats and draws the characters a game moves** (roadmap S126;
// docs/subsystems/apps.md, "A character's defect from a log").
//
// With no GPU: one input log, saved and read back, replayed through what engine-view's replay runs
// — `FlySession` over the log's events, a module's observer, the animated world's clock and the
// actors' table — with a stand-in for the module that decides from the log's presses. Two replays
// hold the same record of the actor **at every tick** (where it stands, its clip, playhead and
// weight, and the pose), the same state file, report and world hash, and the same matrices handed
// to a frame; so does one whose frames take other numbers of ticks; and a log with one press moved
// parts from them at the tick of that press, so the comparison can tell.
//
// With a device, offscreen: marks pressed while the fixture's module walks the skinned bar round
// its circle. In each mark's id buffer the bar stands where its path had it **at that mark**. Until
// T378 every mark was drawn after the run, on the pose and at the place the run had ended with, and
// this case is what that would fail.

#include "../animation.h"
#include "../fly_camera.h"
#include "../game_props.h"
#include "view_process.h"

#include <core/hash/hash.h>
#include <core/json/json.h>
#include <foundation/input/input_log.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using namespace engine;

namespace engine::view_test {
bool write_skinned_bar_glb(const std::string& path);  // mesh_view_tests.cpp
}

namespace {

constexpr u32 k_key_e = 8;  // the default map's `interact`, an SDL scancode

void press(input::InputLog& log, u64 tick, u32 code) {
  log.record(input::RawEvent{SimTick{tick}, input::Source::Key, code, 1.0f, 0});
  log.record(input::RawEvent{SimTick{tick + 1}, input::Source::Key, code, 0.0f, 0});
}

// ---- with no GPU --------------------------------------------------------------------------------

// The module's part: it walks the bar on at 1.5 m/s along a heading that turns, and `interact`
// stops the clip over a quarter-second or starts it again. Everything it does comes from the tick
// and the log's presses, as a module's decisions do.
struct Game {
  view::GameActors* actors = nullptr;
  input::ActionId interact = input::k_invalid_action;
  f64 position[3] = {0.0, 0.0, 0.0};
  f64 heading = 0.0;
  bool playing = false;
  u32 presses = 0;
  u32 refused = 0;

  void answer(hotload::Result r) { refused += r == hotload::Result::Ok ? 0u : 1u; }
  static void observe(void* user, const view::FlySession& session, const input::InputState& input) {
    Game& self = *static_cast<Game*>(user);
    if (session.tick().value == 1) {
      self.answer(self.actors->play(0, "bend", 0.0f, true));
      self.playing = true;
    }
    if (input.pressed(self.interact)) {
      ++self.presses;
      self.answer(self.playing ? self.actors->stop(0, 0.25f)
                               : self.actors->play(0, "bend", 0.25f, true));
      self.playing = !self.playing;
    }
    self.heading += 0.004;
    self.position[0] += std::cos(self.heading) * 1.5 / 240.0;
    self.position[2] += std::sin(self.heading) * 1.5 / 240.0;
    self.answer(self.actors->place(0, self.position, static_cast<f32>(-self.heading)));
  }
};

// What the actor is after a tick, as bits: two records are equal when every bit is.
struct ActorTick {
  u64 x = 0, y = 0, z = 0;
  u32 yaw = 0, playhead = 0, weight = 0, speed = 0;
  u32 playing = 0, fading = 0;
  u64 pose = 0;
  std::string clip;
  bool operator==(const ActorTick&) const = default;
};

// Runs last at every tick: the animated world's observer, then the record of what it left.
struct Recorder {
  view::AnimationTicks* ticks = nullptr;
  view::GameActors* actors = nullptr;
  std::vector<ActorTick> seen;

  static void observe(void* user, const view::FlySession& session, const input::InputState& input) {
    Recorder& self = *static_cast<Recorder*>(user);
    view::AnimationTicks::observe(self.ticks, session, input);
    hotload::ActorState s;
    if (self.actors->state(0, s) != hotload::Result::Ok) return;  // the record's length shows it
    ActorTick t;
    t.x = std::bit_cast<u64>(s.position[0]);
    t.y = std::bit_cast<u64>(s.position[1]);
    t.z = std::bit_cast<u64>(s.position[2]);
    t.yaw = std::bit_cast<u32>(s.yaw);
    t.playhead = std::bit_cast<u32>(s.playhead_s);
    t.weight = std::bit_cast<u32>(s.weight);
    t.speed = std::bit_cast<u32>(s.speed);
    t.playing = s.playing;
    t.fading = s.fading;
    t.pose = s.pose_hash;
    t.clip = s.clip;
    self.seen.push_back(std::move(t));
  }
};

struct Replay {
  std::vector<ActorTick> ticks;  // [t - 1] is tick t
  std::vector<u64> drawn;        // by tick: a hash of the matrices a frame there is handed; 0 none
  std::string state;             // the state file's `actors`
  std::string report;            // the report's, with the path
  std::string world;             // the animation block's hash
  u64 trajectory = 0;
  u64 steps = 0;
  u32 presses = 0;
  u32 refused = 0;
};

// One replay of the log at `path`, its frames taking `frames`' numbers of ticks in turn.
Replay replay(const std::string& scene_path, const std::string& path, std::span<const u64> frames) {
  Replay out;
  std::string error;
  input::InputLog log;
  REQUIRE_MESSAGE(log.load(path, &error) == io::Status::Ok, error);
  const input::ActionMap map = view::default_fly_map();
  REQUIRE_MESSAGE(log.check_map(input::InputState(map), &error), error);
  view::SessionHeader header;
  REQUIRE_MESSAGE(view::session_from_json(log.session(), header, &error), error);

  // The scene as a run loads it, and nothing of the renderer but its (empty) set of views, which
  // the clock asks for and a world at one level of detail never reads.
  renderer::SceneDesc desc;
  REQUIRE_MESSAGE(renderer::read_scene_file(scene_path, desc, error), error);
  desc.cache = false;
  view::AnimationOptions options;
  options.lod = false;
  std::unique_ptr<view::AnimatedScene> animated;
  REQUIRE_MESSAGE(view::prepare_animation(animated, desc, options, error), error);
  REQUIRE(animated != nullptr);
  renderer::SceneData data;
  REQUIRE_MESSAGE(renderer::load_scene(desc, data, error), error);
  REQUIRE_MESSAGE(view::attach_instances(*animated, desc, data, options, error), error);
  Vector<view::DeclaredActor> declared;
  REQUIRE_MESSAGE(view::read_scene_actors(scene_path, false, declared, error), error);
  view::GameActors actors;
  REQUIRE_MESSAGE(actors.bind(*animated, desc, declared, header.params.tick_hz, error), error);
  REQUIRE(actors.count() == 1);
  const auto views_of = std::make_unique<renderer::SceneRenderer>();

  view::FlySession session;
  Game game;
  game.actors = &actors;
  game.interact = map.find_action("interact");
  REQUIRE(game.interact != input::k_invalid_action);
  session.set_tick_observer(&Game::observe, &game);
  view::AnimationTicks ticks;
  actors.hook(ticks);
  ticks.attach(session, *animated, *views_of, header.params.tick_hz);  // chains the game's
  Recorder recorder;
  recorder.ticks = &ticks;
  recorder.actors = &actors;
  session.set_tick_observer(&Recorder::observe, &recorder);
  REQUIRE_MESSAGE(session.start(map, header, &error), error);

  out.drawn.assign(header.ticks + 1, 0);
  u32 cursor = 0;
  for (usize f = 0; session.tick().value < header.ticks; ++f) {
    const u64 to = std::min(session.tick().value + frames[f % frames.size()], header.ticks);
    cursor = session.run(log.events(), cursor, SimTick{to});
    renderer::FrameDesc frame;
    view::set_frame_joints(*animated, frame);
    REQUIRE(frame.instance_joints.size() == 1);
    const renderer::InstanceJoints run = frame.instance_joints[0];
    if (animated->steps == 0) continue;  // no step is due yet: nothing is posed
    REQUIRE(run.count == 2);             // the bar's two joints, handed to the frame
    REQUIRE(usize{run.first} + run.count <= frame.joints.size());
    out.drawn[to] = hash_bytes(frame.joints.data() + run.first,
                               usize{run.count} * sizeof(anim::JointMatrix));
  }
  CHECK(cursor == log.size());
  out.ticks = std::move(recorder.seen);
  out.state = write_json(actors.to_json());
  out.report = write_json(actors.summary_json());
  out.world = view::animation_summary(*animated, 1).hash;
  out.trajectory = session.trajectory().hash;
  out.steps = animated->steps;
  out.presses = game.presses;
  out.refused = game.refused;
  return out;
}

// The first tick two records differ at; 0 when they are the same.
u64 first_difference(const Replay& a, const Replay& b) {
  const usize n = std::min(a.ticks.size(), b.ticks.size());
  for (usize i = 0; i < n; ++i) {
    if (!(a.ticks[i] == b.ticks[i])) return i + 1;
  }
  return a.ticks.size() == b.ticks.size() ? 0 : n + 1;
}

// Two seconds with `interact` pressed at `stop` and again at 330.
std::string save_log(const test::TempDir& tmp, const char* name, u64 stop) {
  input::InputLog log;
  log.set_map(view::default_fly_map());
  press(log, stop, k_key_e);
  press(log, 330, k_key_e);
  view::SessionHeader header;
  header.ticks = 480;
  log.set_session(view::session_to_json(header));
  const std::string path = tmp.file(name);
  REQUIRE(log.save(path) == io::Status::Ok);
  return path;
}

}  // namespace

TEST_CASE(
    "replay actors: two replays of one log hold the same character at every tick, whatever the "
    "frames, and a moved press is told apart at its tick") {
  const test::TempDir tmp("replay_actors");
  REQUIRE(view_test::write_skinned_bar_glb(tmp.file("bar.glb")));
  const std::string scene = tmp.file("scene.json");
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","name":"replay-actors",
      "meshes":[{"path":"bar.glb"}],
      "instances":[{"mesh":0,"name":"bar","translation":[0,0,0],
                    "animation":{"clip":"bend"}}]})") == io::Status::Ok);
  const std::string log = save_log(tmp, "walk.jsonl", 140);
  const std::vector<u64> four = {4};  // engine-view's offscreen replay at 240 Hz

  const Replay a = replay(scene, log, four);
  REQUIRE(a.ticks.size() == 480);
  CHECK(a.refused == 0);
  CHECK(a.presses == 2);
  CHECK(a.steps == 120);  // 60 a second
  // The record is of something that moves: the clip poses the bar anew at step after step, and it
  // ends metres from where it started.
  std::vector<u64> poses;
  for (const ActorTick& t : a.ticks)
    poses.push_back(t.pose);
  std::sort(poses.begin(), poses.end());
  poses.erase(std::unique(poses.begin(), poses.end()), poses.end());
  CHECK(poses.size() > 40);
  CHECK(a.ticks.front().x != a.ticks.back().x);
  REQUIRE(a.drawn[80] != 0);
  CHECK(a.drawn[80] != a.drawn[120]);  // and so are the matrices the frames are handed

  // The same log again.
  const Replay b = replay(scene, log, four);
  CHECK(first_difference(a, b) == 0);
  CHECK(b.drawn == a.drawn);
  CHECK(b.state == a.state);
  CHECK(b.report == a.report);
  CHECK(b.world == a.world);
  CHECK(b.trajectory == a.trajectory);

  // And in other frames, as a window's fall: the same at every tick, and the same matrices at
  // every tick both drew a frame on.
  const std::vector<u64> uneven = {1, 7, 3, 4, 12, 2};
  const Replay c = replay(scene, log, uneven);
  CHECK(first_difference(a, c) == 0);
  CHECK(c.state == a.state);
  CHECK(c.report == a.report);
  CHECK(c.world == a.world);
  CHECK(c.trajectory == a.trajectory);
  u32 shared = 0;
  for (usize t = 0; t < a.drawn.size(); ++t) {
    if (a.drawn[t] == 0 || c.drawn[t] == 0) continue;
    ++shared;
    CAPTURE(t);
    CHECK(c.drawn[t] == a.drawn[t]);
  }
  CHECK(shared > 10);

  // The first press eight ticks later is another run, from the tick of the press it lacks; its
  // report says so too, at the path's sample inside the two fades (tick 180). The two end alike:
  // both stood at rest when 330 started the clip again.
  const Replay d = replay(scene, save_log(tmp, "later.jsonl", 148), four);
  CHECK(first_difference(a, d) == 140);
  CHECK(d.report != a.report);
}

TEST_CASE("replay actors: a log recorded against another map is refused, never replayed") {
  const test::TempDir tmp("replay_actors_map");
  input::InputLog log;
  std::string error;
  REQUIRE_MESSAGE(log.load(save_log(tmp, "walk.jsonl", 140), &error) == io::Status::Ok, error);
  const input::ActionMap other = view::default_fly_map(1);  // binds no `interact`
  CHECK_FALSE(log.check_map(input::InputState(other), &error));
  CHECK_FALSE(error.empty());
}

// ---- end to end, offscreen ----------------------------------------------------------------------
#if defined(WALK_POC_ACTOR_PATH)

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

const JsonValue* at(const JsonValue& v, std::initializer_list<const char*> path) {
  const JsonValue* p = &v;
  for (const char* key : path)
    p = p != nullptr && p->is_object() ? p->find(key) : nullptr;
  return p;
}

f64 number(const JsonValue* v) {
  f64 out = -1.0;
  return v != nullptr && v->get_f64(out) ? out : -1.0;
}

std::string bytes_of(const std::string& path) {
  std::string out;
  REQUIRE_MESSAGE(io::read_file(path, out) == io::Status::Ok, path);
  REQUIRE(!out.empty());
  return out;
}

constexpr u32 k_key_m = 16;  // the default map's `marker`
constexpr f64 k_two_pi = 6.28318530717958647692;
constexpr u32 k_width = 320;
constexpr u32 k_height = 200;
constexpr u64 k_ticks = 480;
// The marks: on their frame's last tick (four a frame), on the second tick of its frame, and on the
// last again; each where the bar shows its face to the camera, tens of pixels from the others.
constexpr u64 k_marks[] = {120, 198, 304};

// Where the picture has the bar's foot: the mean column of the lowest quarter of instance 0's
// pixels, which the clip's bend hardly moves (it turns the upper half).
struct Foot {
  u32 pixels = 0;  // the instance's, all of them
  f64 column = -1.0;
};
Foot foot_of(const std::string& ids_path) {
  const std::string ids = bytes_of(ids_path);
  constexpr usize k_pixel = 3 * sizeof(u32);  // instance, cluster, triangle (capture.cpp)
  REQUIRE(ids.size() == usize{k_width} * k_height * k_pixel);
  const auto is_bar = [&](u32 x, u32 y) {
    const usize at_byte = (usize{y} * k_width + x) * k_pixel;
    u32 instance = 0;
    for (u32 k = 0; k < 4; ++k)
      instance |= static_cast<u32>(static_cast<u8>(ids[at_byte + k])) << (8 * k);
    return instance == 0;  // the scene file's first instance, the actor
  };
  Foot foot;
  u32 top = k_height;
  u32 bottom = 0;
  for (u32 y = 0; y < k_height; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      if (!is_bar(x, y)) continue;
      ++foot.pixels;
      top = std::min(top, y);
      bottom = std::max(bottom, y);
    }
  }
  if (foot.pixels == 0) return foot;
  f64 sum = 0.0;
  u32 n = 0;
  for (u32 y = bottom - (bottom - top) / 4; y <= bottom; ++y) {
    for (u32 x = 0; x < k_width; ++x) {
      if (!is_bar(x, y)) continue;
      sum += static_cast<f64>(x) + 0.5;
      ++n;
    }
  }
  foot.column = sum / static_cast<f64>(n);
  return foot;
}

// The column the bar's foot stands at with the fixture's circle at `tick` (walk_poc.cpp: 3 m round
// the origin, once in 480 ticks), seen from (0, eye, 10) along -z at a pitch of -0.15.
f64 column_at(u64 tick, f32 fov_y) {
  const f64 angle = k_two_pi * static_cast<f64>(tick % 480) / 480.0;
  const f64 x = 3.0 * std::cos(angle);
  const f64 z = 3.0 * std::sin(angle);
  const f64 depth = (10.0 - z) * std::cos(0.15) + 1.65 * std::sin(0.15);
  const f64 half_width = depth * std::tan(static_cast<f64>(fov_y) * 0.5) *
                         static_cast<f64>(k_width) / static_cast<f64>(k_height);
  return (0.5 + 0.5 * x / half_width) * static_cast<f64>(k_width);
}

}  // namespace

TEST_CASE(
    "engine-view: a replay's marks have the game's walking character where its path stood it, and "
    "two replays draw the same bytes") {
  if (!test::bundle_root().empty()) {
    MESSAGE("replay actors: game modules are not part of a test bundle; skipped");
    return;
  }
  const test::TempDir tmp("engine_view_replay_actors");
  REQUIRE(view_test::write_skinned_bar_glb(tmp.file("bar.glb")));
  const std::string scene = tmp.file("scene.json");
  // game_actors_view_tests.cpp's scene: 20 cm waves and the bar on them, named.
  REQUIRE(io::write_file(scene, R"({"format":"engine.scene.v1","name":"replay-actors",
      "terrain":{"size":65,"extent":64,"seed":3,"dune_height":0.2,"dune_wavelength":30},
      "meshes":[{"path":"bar.glb"}],
      "instances":[{"mesh":0,"name":"bar","translation":[0,0,0],"ground":true,
                    "animation":{"clip":"bend"}}]})") == io::Status::Ok);
  const std::filesystem::path built(WALK_POC_ACTOR_PATH);
  const std::string module = tmp.file("walk_poc_actor" + built.extension().string());
  std::error_code ec;
  std::filesystem::copy_file(built, std::filesystem::path(module),
                             std::filesystem::copy_options::overwrite_existing, ec);
  REQUIRE_MESSAGE(!ec, ec.message());

  input::InputLog keys;
  keys.set_map(view::default_fly_map());
  for (const u64 tick : k_marks)
    press(keys, tick, k_key_m);
  view::SessionHeader header;
  header.ticks = k_ticks;
  header.scene = scene;
  header.start.position = WorldPos{0.0, 3.0, 10.0};
  header.start.yaw = 0.0f;
  header.start.pitch = -0.15f;
  header.has_walk = true;
  header.walking = true;
  keys.set_session(view::session_to_json(header));
  const std::string log = tmp.file("walk.jsonl");
  REQUIRE(keys.save(log) == io::Status::Ok);

  const auto replayed = [&](const std::vector<std::string>& extra) {
    std::vector<std::string> args = {"--replay-input", log,
                                     "--scene",        scene,
                                     "--game",         module,
                                     "--width",        std::to_string(k_width),
                                     "--height",       std::to_string(k_height),
                                     "--ddc",          tmp.file("ddc"),
                                     // The finest animation at every distance, so no tier moves a
                                     // hash.
                                     "--anim-lod-scale", "100000",
                                     // A history, so that a second draw would show (T378).
                                     "--tunable", "renderer.reconstruction.accumulation=on",
                                     "--offscreen"};
    args.insert(args.end(), extra.begin(), extra.end());
    return run_view(args);
  };
  const auto mark_file = [&](const char* dir, u64 tick, const char* end) {
    const std::string digits = std::to_string(tick);
    return tmp.file(std::string(dir) + "/tick-" + std::string(7 - digits.size(), '0') + digits +
                    end);
  };

  const Run first = replayed({"--marker-captures", tmp.file("first"), "--capture-channels", "ids",
                              "--capture", tmp.file("first.png")});
  if (first.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << first.output.substr(0, 300));
    return;
  }
  REQUIRE_MESSAGE(first.exit_code == 0, first.output);
  JsonValue a;
  REQUIRE_MESSAGE(summary_of(first, a), first.output);
  // The offscreen summary's own names for what the window's line calls `anim`: the character, and a
  // world stepped by the session's ticks.
  CHECK(number(at(a, {"animation", "instances"})) == 1.0);
  CHECK(number(at(a, {"animation", "steps"})) == 120.0);
  const JsonValue* bar = at(a, {"interactive", "game", "actors"});
  REQUIRE(bar != nullptr);
  REQUIRE(bar->is_array());
  REQUIRE(bar->size() == 1);
  CHECK(number((*bar)[0].find("instance")) == 0.0);

  // The bar in each mark's id buffer, against its circle. A frame draws an actor where the ticks of
  // the frame before left it (apps.md, "Actors"), so the place is that of the last tick before the
  // mark's frame. Eight pixels: the bar is a metre wide, 11 to 27 pixels across at these places,
  // and the bend and the slant's nearer end pull the foot's rows a little to one side.
  const f64 end_column = column_at(k_ticks, header.fov_y);
  for (const u64 tick : k_marks) {
    CAPTURE(tick);
    const Foot foot = foot_of(mark_file("first", tick, ".ids.bin"));
    const f64 expected = column_at((tick - 1) / 4 * 4, header.fov_y);
    MESSAGE("mark " << tick << ": the bar's foot at column " << foot.column << ", its path's "
                    << expected << ", the run's end " << end_column << ", " << foot.pixels
                    << " pixels");
    CHECK(foot.pixels > 50);
    CHECK(std::abs(foot.column - expected) < 8.0);
    CHECK(std::abs(foot.column - end_column) > 40.0);  // where every mark had it before T378
  }

  // The same log again: every picture, every id buffer and the character's whole report.
  const Run second = replayed({"--marker-captures", tmp.file("second"), "--capture-channels", "ids",
                               "--capture", tmp.file("second.png")});
  REQUIRE_MESSAGE(second.exit_code == 0, second.output);
  JsonValue b;
  REQUIRE_MESSAGE(summary_of(second, b), second.output);
  const JsonValue* bar_again = at(b, {"interactive", "game", "actors"});
  REQUIRE(bar_again != nullptr);
  CHECK(write_json(*bar_again) == write_json(*bar));
  const JsonValue* world_a = at(a, {"animation", "hash"});
  const JsonValue* world_b = at(b, {"animation", "hash"});
  REQUIRE(world_a != nullptr);
  REQUIRE(world_b != nullptr);
  CHECK(write_json(*world_b) == write_json(*world_a));
  for (const u64 tick : k_marks) {
    CAPTURE(tick);
    // Compared outside the CHECK: doctest would print the files.
    const bool picture =
        bytes_of(mark_file("second", tick, ".png")) == bytes_of(mark_file("first", tick, ".png"));
    const bool ids = bytes_of(mark_file("second", tick, ".ids.bin")) ==
                     bytes_of(mark_file("first", tick, ".ids.bin"));
    CHECK(picture);
    CHECK(ids);
  }
  const std::string first_last = bytes_of(tmp.file("first.png"));
  const bool last = bytes_of(tmp.file("second.png")) == first_last;
  CHECK(last);

  // **`view.replay.marks_as_frames`**: the mark in the middle of its frame is the frame that ran it
  // (ticks 197 to 200, the run's 50th), and the run is the run without marks to its last picture.
  const Run frames = replayed({"--tunable", "view.replay.marks_as_frames=true", "--marker-captures",
                               tmp.file("frames"), "--capture", tmp.file("frames.png")});
  REQUIRE_MESSAGE(frames.exit_code == 0, frames.output);
  const Run plain = replayed({"--capture", tmp.file("run.png"), "--capture-every", "50"});
  REQUIRE_MESSAGE(plain.exit_code == 0, plain.output);
  const std::string plain_last = bytes_of(tmp.file("run.png"));
  const std::string run_frame = bytes_of(tmp.file("run-00049.png"));
  const bool is_frame = bytes_of(mark_file("frames", 198, ".png")) == run_frame;
  // Whether the check above can tell the two answers apart here: the default's own draw is another
  // frame of the history, so its bytes should not be the run's.
  const bool own_is_frame = bytes_of(mark_file("first", 198, ".png")) == run_frame;
  const bool undisturbed = bytes_of(tmp.file("frames.png")) == plain_last;
  if (!is_frame || !undisturbed) tmp.keep();
  CHECK_MESSAGE(is_frame, "the mark is not the run's frame of its tick; kept in " << tmp.path());
  CHECK_MESSAGE(undisturbed, "the marks changed the run's last picture; kept in " << tmp.path());
  MESSAGE("with the default, the draw of its own at 198 "
          << (first_last == plain_last ? "left" : "changed") << " the run's last picture and "
          << (own_is_frame ? "is the run's frame byte for byte: the tunable's check tells nothing"
                           : "is not the run's frame"));
}
#endif
