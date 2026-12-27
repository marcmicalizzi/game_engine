// The walk mode with no GPU and no window (walk.h; docs/subsystems/apps.md, "Walking"): a fly
// session over a scene with a small terrain of the renderer's own waves — a ground provider in
// every configuration — switched onto a walker and off it with F, stepping it with WASD, Shift and
// Space, the same events twice to the same trajectory, the walk block of a session header, the
// title. Where the build carries physics and scene collision the walker is a character on the
// collision's heightfields; in the minimal build it follows the ground; the cases hold either.

#include "../camera_door.h"
#include "../crouch_pose.h"
#include "../fly_camera.h"
#include "../time_controls.h"
#include "../walk.h"

#include <core/json/json_value.h>
#include <domain/geometry/cluster_lod.h>
#include <foundation/input/input.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_time.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
#include <cstring>
#include <string>

using namespace engine;

namespace {

constexpr u32 k_key_w = 26;
constexpr u32 k_key_s = 22;
constexpr u32 k_key_f = 9;
constexpr u32 k_key_space = 44;
constexpr u32 k_key_lshift = 225;
#if ENGINE_VIEW_WALK_PHYSICS
constexpr const char* k_collision = "physics";
// The character keeps the backend's 2 cm padding under its feet and sits a capsule's round bottom
// above the point under its centre on a slope; the ground follower is on the ground to the bit.
constexpr f32 k_feet_slack = 0.05f;
#else
constexpr const char* k_collision = "ground-follow";
constexpr f32 k_feet_slack = 1.0e-4f;
#endif

input::RawEvent key(u64 tick, u32 code, bool down) {
  return input::RawEvent{SimTick{tick}, input::Source::Key, code, down ? 1.0f : 0.0f, 0};
}

// A 120 m terrain of the renderer's own waves (the default ground, in every configuration), 1 m
// high: gentle slopes a walker stands on and follows.
renderer::SceneData waves_scene() {
  renderer::SceneData scene;
  scene.terrain.enabled = true;
  scene.terrain.size = 65;
  scene.terrain.extent = 60.0f;
  scene.terrain.seed = 4;
  scene.terrain.dune_height = 1.0f;
  return scene;
}

view::SessionHeader walk_header() {
  view::SessionHeader h;
  h.start.position = WorldPos{2.0, 20.0, 3.0};
  h.start.yaw = 0.0f;
  h.start.pitch = -0.3f;
  h.params.tick_hz = 240;
  h.params.speed = 4.0f;
  h.has_walk = true;
  h.walk = view::WalkParams{};
  return h;
}

struct Walked {
  u64 hash = 0;
  u64 walker_hash = 0;
  view::FlyState last;
  u32 mode_changes = 0;
  bool walking = false;
  f32 max_error = 0.0f;
};

// The session over `events` to `ticks`, a tick at a time, calling `each` after every tick.
template <typename Each>
Walked walk_session(const view::SessionHeader& header, const input::ActionMap& map,
                    std::span<const input::RawEvent> events, u64 ticks, Each&& each) {
  const renderer::SceneData scene = waves_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(header.walk, header.params.tick_hz, scene, &error), error);
  REQUIRE(walker.available());
  CHECK(std::string(walker.collision()) == k_collision);
  view::FlySession session;
  session.set_walker(&walker);
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  u32 cursor = 0;
  for (u64 t = 1; t <= ticks; ++t) {
    cursor = session.run(events, cursor, SimTick{t});
    each(session, walker);
  }
  Walked out;
  out.hash = session.trajectory().hash;
  out.walker_hash = walker.stats().hash;
  out.last = session.state();
  out.mode_changes = session.mode_changes();
  out.walking = session.walking();
  out.max_error = walker.stats().max_ground_error_m;
  return out;
}

// The waves by the origin, where a float32 metre is the provider's own argument.
f64 ground_under(f64 x, f64 z) {
  const renderer::SceneData scene = waves_scene();
  const renderer::TerrainSampler sampler(scene.terrain);
  return static_cast<f64>(sampler.height(static_cast<f32>(x), static_cast<f32>(z)));
}

}  // namespace

TEST_CASE("walk: F walks onto the ground under the camera, and F again flies from where it is") {
  const input::ActionMap map = view::default_fly_map();
  const input::RawEvent events[] = {
      key(5, k_key_f, true),    key(7, k_key_f, false),    // onto the ground
      key(20, k_key_w, true),   key(260, k_key_w, false),  // a second north at a walk
      key(270, k_key_w, true),  key(271, k_key_lshift, true),
      key(390, k_key_w, false), key(390, k_key_lshift, false),  // half a second's sprint
      key(400, k_key_f, true),  key(402, k_key_f, false),       // back into the air
      key(420, k_key_w, true),  key(540, k_key_w, false),       // and a half second's flight
  };
  const view::SessionHeader header = walk_header();
  f64 worst_feet = 0.0;
  WorldPos at_walk_end{};
  f64 walked_z = 0.0;
  const Walked a =
      walk_session(header, map, events, 560, [&](const view::FlySession& s, const view::Walker& w) {
        const u64 t = s.tick().value;
        if (t >= 5 && t < 400) {
          REQUIRE(s.walking());
          const WorldPos eye = s.state().position;
          const f64 feet = eye.y - static_cast<f64>(w.params().eye_height);
          worst_feet = std::max(worst_feet, std::fabs(feet - ground_under(eye.x, eye.z)));
        }
        if (t == 260) walked_z = s.state().position.z;
        if (t == 399) at_walk_end = s.state().position;
      });
  MESSAGE("walked: feet at most " << worst_feet << " m off the ground, a second's walk to z "
                                  << walked_z << ", the sprint to z " << at_walk_end.z
                                  << "; the walker's ground error " << a.max_error << " m");
  CHECK(worst_feet <= static_cast<f64>(k_feet_slack));
  // North is -z at yaw 0: a second at 1.5 m/s, and then half a second at 5 m/s.
  CHECK(walked_z < 3.0 - 1.3);
  CHECK(walked_z > 3.0 - 1.7);
  CHECK(at_walk_end.z < walked_z - 2.0);
  // Flying again: the camera flew on from where the walker stood, along its pitched look (down).
  CHECK_FALSE(a.walking);
  CHECK(a.mode_changes == 2);
  CHECK(a.last.position.y < at_walk_end.y);
  CHECK(a.last.position.z < at_walk_end.z - 1.0);
  // The ground the walker stood on against the ground as drawn (the scene's grid): centimetres.
  CHECK(a.max_error < 0.1f);

  // The same events again: the same camera at every tick, and the same walker.
  const Walked b = walk_session(header, map, events, 560, [](const auto&, const auto&) {});
  CHECK(a.hash == b.hash);
  CHECK(a.walker_hash == b.walker_hash);
}

TEST_CASE("walk: --walk starts on the ground, and a jump rises by v^2 / 2g and lands") {
  view::SessionHeader header = walk_header();
  header.walking = true;
  const input::ActionMap map = view::default_fly_map();
  const input::RawEvent events[] = {key(30, k_key_space, true), key(32, k_key_space, false)};
  f64 standing = 0.0;
  f64 top = -1.0e9;
  u64 landed = 0;
  const Walked w =
      walk_session(header, map, events, 300, [&](const view::FlySession& s, const view::Walker&) {
        const u64 t = s.tick().value;
        if (t == 29) standing = s.state().position.y;
        if (t >= 30) top = std::max(top, s.state().position.y);
        if (t > 60 && landed == 0 && std::fabs(s.state().position.y - standing) < 0.03) landed = t;
      });
  CHECK(w.walking);
  CHECK(w.mode_changes == 0);  // it started walking; nothing switched
  const f64 feet = standing - static_cast<f64>(header.walk.eye_height);
  CHECK(std::fabs(feet - ground_under(2.0, 3.0)) <= static_cast<f64>(k_feet_slack));
  const f64 expected = static_cast<f64>(header.walk.jump_speed * header.walk.jump_speed /
                                        (2.0f * header.walk.gravity));
  MESSAGE("jumped " << top - standing << " m (v^2/2g " << expected << "), back at tick " << landed);
  CHECK(std::fabs((top - standing) - expected) < 0.05);
  CHECK(landed > 30 + 180);  // 2v/g = 0.82 s, 196 ticks
  CHECK(landed < 30 + 215);
}

TEST_CASE("walk: a session whose map has no walk action flies as it always did") {
  // Revision 2 of the map has no `walk`: F presses nothing, so a session recorded against it
  // replays to exactly the trajectory it had before the walk mode existed.
  const input::ActionMap second = view::default_fly_map(2);
  const input::RawEvent with_f[] = {key(5, k_key_f, true), key(7, k_key_f, false),
                                    key(20, k_key_w, true), key(200, k_key_w, false)};
  const input::RawEvent without_f[] = {key(20, k_key_w, true), key(200, k_key_w, false)};
  const Walked a =
      walk_session(walk_header(), second, with_f, 240, [](const auto&, const auto&) {});
  const Walked b =
      walk_session(walk_header(), second, without_f, 240, [](const auto&, const auto&) {});
  CHECK_FALSE(a.walking);
  CHECK(a.mode_changes == 0);
  CHECK(a.hash == b.hash);

  // And with no walker, or one over a scene with no terrain, F switches nothing either.
  const input::ActionMap map = view::default_fly_map();
  view::FlySession session;
  std::string error;
  REQUIRE(session.start(map, walk_header(), &error));
  (void)session.run(std::span<const input::RawEvent>(with_f), 0, SimTick{240});
  CHECK_FALSE(session.walking());
  renderer::SceneData bare;
  view::Walker walker;
  REQUIRE(walker.start(view::WalkParams{}, 240, bare, &error));
  CHECK_FALSE(walker.available());
  CHECK(walker.why().find("no terrain") != std::string::npos);
  view::FlySession grounded;
  grounded.set_walker(&walker);
  REQUIRE(grounded.start(map, walk_header(), &error));
  (void)grounded.run(std::span<const input::RawEvent>(with_f), 0, SimTick{240});
  CHECK_FALSE(grounded.walking());
  CHECK(grounded.mode_changes() == 0);
}

TEST_CASE("walk: a session header's walk block reads back, and another walk version is refused") {
  view::SessionHeader h = walk_header();
  h.walking = true;
  h.walk.speed = 2.25f;
  h.walk.max_slope_deg = 33.0f;
  h.walk.spacing_m = 0.5f;
  const JsonValue json = view::session_to_json(h);
  view::SessionHeader back;
  std::string error;
  REQUIRE_MESSAGE(view::session_from_json(json, back, &error), error);
  CHECK(back.has_walk);
  CHECK(back.walking);
  CHECK(back.walk.speed == 2.25f);
  CHECK(back.walk.max_slope_deg == 33.0f);
  CHECK(back.walk.spacing_m == 0.5f);
  CHECK(back.walk.eye_height == h.walk.eye_height);
  // No landing's bound and no recorded landings (W239): neither written, and read as none.
  CHECK(json.find("walk")->find("landing_s") == nullptr);
  CHECK(json.find("walk")->find("landings") == nullptr);
  CHECK(back.walk.landing_s == 0.0f);
  CHECK_FALSE(back.has_landings);
  // With them, both read back: the bound and the ticks each jump waited, in order.
  view::SessionHeader landed = h;
  landed.walk.landing_s = 0.5f;
  landed.has_landings = true;
  for (const u32 ticks : {3u, 0u, 17u})
    landed.landings.push_back(ticks);
  REQUIRE_MESSAGE(view::session_from_json(view::session_to_json(landed), back, &error), error);
  CHECK(back.walk.landing_s == 0.5f);
  REQUIRE(back.has_landings);
  REQUIRE(back.landings.size() == 3);
  CHECK(back.landings[0] == 3);
  CHECK(back.landings[1] == 0);
  CHECK(back.landings[2] == 17);

  // A header from before the walk mode has no block, and reads as a session that starts flying.
  view::SessionHeader old = walk_header();
  old.has_walk = false;
  const JsonValue old_json = view::session_to_json(old);
  CHECK(old_json.find("walk") == nullptr);
  REQUIRE(view::session_from_json(old_json, back, &error));
  CHECK_FALSE(back.has_walk);
  CHECK_FALSE(back.walking);

  // A block from another walk integration would walk somewhere else: refused, saying so.
  JsonValue future = json;
  JsonValue walk = *future.find("walk");
  walk.set("version", static_cast<u64>(view::k_walk_version + 1));
  future.set("walk", std::move(walk));
  CHECK_FALSE(view::session_from_json(future, back, &error));
  CHECK(error.find("walk integration version") != std::string::npos);
  // So is one recorded before a cut mesh's triangle had one tile (W286, walk version 6): version 4,
  // and 5, the number a held walk had beside it. So is one from before the water was measured to
  // the floor stood on (W307, version 4), and one before the doors (S91, version 3): a mesh prop's
  // body twelve ticks after it appears, declared doors as kinematic bodies, E opening them. Version
  // 2 walked a house's leaf as part of its wall and a prop's body at once, and version 1 before it.
  for (const u64 past_version : {u64{5}, u64{4}, u64{3}, u64{2}, u64{1}}) {
    CAPTURE(past_version);
    JsonValue past = json;
    JsonValue old_walk = *past.find("walk");
    old_walk.set("version", past_version);
    past.set("walk", std::move(old_walk));
    error.clear();
    CHECK_FALSE(view::session_from_json(past, back, &error));
    CHECK(error.find("walk integration version") != std::string::npos);
  }

  // The crouch (P54) reads back; a block from before it, which has none, is a walker that cannot
  // crouch; a crouch missing a number is refused.
  CHECK(back.walk.crouch_height == h.walk.crouch_height);
  REQUIRE(view::session_from_json(json, back, &error));
  CHECK(back.walk.crouch_height == 1.25f);
  CHECK(back.walk.crouch_eye_height == 1.1f);
  CHECK(back.walk.crouch_speed == 1.0f);
  CHECK(back.walk.crouch_time_s == 0.25f);
  const JsonValue& block = *json.find("walk");
  JsonValue before = JsonValue::object();
  for (const char* k : {"version", "height", "radius", "eye_height", "speed", "sprint",
                        "max_slope_deg", "step_height", "gravity", "jump_speed", "collision"})
    before.set(k, *block.find(k));
  view::WalkParams p;
  REQUIRE_MESSAGE(view::walk_params_from_json(before, p, &error), error);
  CHECK(p.crouch_height == 0.0f);
  JsonValue torn = block;
  JsonValue crouch = JsonValue::object();
  crouch.set("height", JsonValue(1.2f));
  torn.set("crouch", std::move(crouch));
  CHECK_FALSE(view::walk_params_from_json(torn, p, &error));
  CHECK(error.find("crouch") != std::string::npos);
}

// **A log that may hold its walker is refused by a reader that does not know how** (W200; walk.h,
// `k_walk_version_held`): such a reader takes `k_walk_version` alone and would step on the ticks
// the recording held. Red when a held block is written under the version every reader takes, or an
// unheld one under any other, and when a block is read whose version and `hold_s` disagree.
TEST_CASE("walk: a held walk's log is written under a version of its own") {
  // Above the version it stands beside, never equal to it (walk.h): a change that moves one and
  // forgets the other fails here.
  CHECK(view::k_walk_version_held > view::k_walk_version);
  view::SessionHeader held = walk_header();
  held.walk.hold_s = 0.5f;
  held.has_holds = true;
  const JsonValue unheld_json = view::session_to_json(walk_header());
  const JsonValue held_json = view::session_to_json(held);
  u64 version = 0;
  REQUIRE(unheld_json.find("walk")->find("version")->get_u64(version));
  CHECK(version == view::k_walk_version);
  REQUIRE(held_json.find("walk")->find("version")->get_u64(version));
  CHECK(version == view::k_walk_version_held);
  CHECK(version != view::k_walk_version);
  view::SessionHeader back;
  std::string error;
  REQUIRE_MESSAGE(view::session_from_json(held_json, back, &error), error);
  CHECK(back.walk.hold_s == 0.5f);
  CHECK(back.has_holds);
  const auto refused_under = [&](const JsonValue& json, u32 as) {
    JsonValue changed = json;
    JsonValue walk = *changed.find("walk");
    walk.set("version", static_cast<u64>(as));
    changed.set("walk", std::move(walk));
    error.clear();
    return !view::session_from_json(changed, back, &error) &&
           error.find("walk integration version") != std::string::npos;
  };
  CHECK(refused_under(held_json, view::k_walk_version));
  CHECK(refused_under(unheld_json, view::k_walk_version_held));
  // Neither number is one a walk was written under before, held (5) or not, and a block of either
  // kind under one of those is refused. Red when a move takes a past number for today's.
  for (const u32 past : {1u, 2u, 3u, 4u, 5u}) {
    CAPTURE(past);
    CHECK(view::k_walk_version != past);
    CHECK(view::k_walk_version_held != past);
    CHECK(refused_under(held_json, past));
    CHECK(refused_under(unheld_json, past));
  }
}

// **A journal's header has no holds to replay, and its replay does not pretend to** (W200;
// fly_camera.h, `run_journal_to`): the header is written as the session begins, so a session that
// died left an empty list, which a replay would read as a walk never held. Red when the empty list
// is kept, and when a journal of a session that could not hold loses its landings or anything else.
TEST_CASE("walk: a journal of a held walk is replayed by the replay's own holds") {
  view::SessionHeader unheld = walk_header();
  unheld.walk.landing_s = 0.5f;
  unheld.has_landings = true;
  unheld.ticks = 7;
  view::SessionHeader run = unheld;
  CHECK_FALSE(view::run_journal_to(run, 900));
  CHECK(run.ticks == 900);
  CHECK(run.has_landings);
  view::SessionHeader held = unheld;
  held.walk.hold_s = 0.5f;
  held.has_holds = true;
  CHECK(view::run_journal_to(held, 900));
  CHECK(held.ticks == 900);
  CHECK_FALSE(held.has_holds);
  CHECK_FALSE(held.has_landings);
  CHECK(held.walk.hold_s == 0.5f);
  // Nothing goes back: a journal's last tick below the header's leaves the header's.
  CHECK_FALSE(view::run_journal_to(run, 12));
  CHECK(run.ticks == 900);
}

// **The crouch layer's pose** (crouch_pose.h; apps.md "The crouch layer"): on a body of its own in
// centimetres — hips at 95, knees at 50 a little ahead, ankles at 8, the trunk's pivot at 105, the
// eye at 165 and 8 ahead — a full crouch's 0.55 m: the turns put each ankle back where it stood
// once the shift is added, the eye goes down by the 0.55 asked, the sole stays level (the leg's
// three turns are the identity together), the knee bends forward, and a quarter of the way bends
// less.
TEST_CASE("walk: the crouch layer keeps the feet planted and lowers the eye by what is asked") {
  view::CrouchRig rig;
  rig.layer = true;
  rig.scale = 0.01f;
  rig.trunk = 30.0f * 0.0174532925f;
  rig.rest[0] = Vec3{0.0f, 105.0f, 0.0f};
  for (u32 leg = 0; leg < 2; ++leg) {
    const f32 x = leg == 0 ? 10.0f : -10.0f;
    rig.rest[1 + 3 * leg] = Vec3{x, 95.0f, 0.0f};
    rig.rest[2 + 3 * leg] = Vec3{x, 50.0f, 2.0f};
    rig.rest[3 + 3 * leg] = Vec3{x, 8.0f, 0.0f};
  }
  for (i32 i = 0; i < static_cast<i32>(view::k_crouch_pivots); ++i)
    rig.joints[i] = i;
  rig.eye = Vec3{0.0f, 165.0f, 8.0f};
  view::CrouchPose pose;
  view::crouch_pose(rig, 0.55f, 1.0f, pose);
  REQUIRE(pose.on);
  const auto about = [](Quat q, Vec3 p, Vec3 pivot) { return rotate(q, p - pivot) + pivot; };
  for (u32 leg = 0; leg < 2; ++leg) {
    const Vec3 h = rig.rest[1 + 3 * leg];
    const Quat hip = pose.turns[1 + 3 * leg];
    const Quat knee = pose.turns[2 + 3 * leg];
    const Quat foot = pose.turns[3 + 3 * leg];
    const Vec3 k = about(hip, rig.rest[2 + 3 * leg], h);
    const Vec3 a = about(knee, about(hip, rig.rest[3 + 3 * leg], h), k);
    const Vec3 planted = a + pose.shift;
    CHECK(std::fabs(planted.y - rig.rest[3 + 3 * leg].y) < 1e-3f);
    CHECK(std::fabs(planted.z - rig.rest[3 + 3 * leg].z) < 1e-3f);
    CHECK(k.z > rig.rest[2 + 3 * leg].z + 5.0f);  // the knee goes forward
    const Quat sole = foot * knee * hip;
    CHECK(std::fabs(sole.x) < 1e-5f);
    CHECK(std::fabs(std::fabs(sole.w) - 1.0f) < 1e-5f);
  }
  const Vec3 eye = about(pose.turns[0], rig.eye, rig.rest[0]) + pose.shift;
  MESSAGE("full crouch: the eye " << (rig.eye.y - eye.y) * rig.scale << " m down, the hips "
                                  << pose.pelvis_drop_m << " m, the knee bent "
                                  << pose.knee_rad * 57.29578f << " degrees");
  CHECK((rig.eye.y - eye.y) * rig.scale == doctest::Approx(0.55f).epsilon(1e-3));
  CHECK(pose.eye_drop_m == doctest::Approx(0.55f).epsilon(1e-3));
  CHECK(eye.z < rig.eye.z + 30.0f);  // the head kept over the feet: the hips went back
  view::CrouchPose quarter;
  view::crouch_pose(rig, 0.55f * 0.25f, 0.25f, quarter);
  REQUIRE(quarter.on);
  CHECK(quarter.knee_rad > 0.0f);
  CHECK(quarter.knee_rad < pose.knee_rad);
  view::CrouchPose standing;
  view::crouch_pose(rig, 0.0f, 0.0f, standing);
  CHECK_FALSE(standing.on);
  rig.layer = false;
  view::crouch_pose(rig, 0.55f, 1.0f, standing);
  CHECK_FALSE(standing.on);
}

// **Crouching** (P54; apps.md "Crouching"): C held while walking lowers the eye from 1.65 m to
// 1.1 m over a quarter second, a fixed step a tick, walks at the crouch's 1 m/s with Shift held,
// and letting go raises the eye again; the same events twice are the same trajectory, and a log
// recorded against the map's sixth revision, which has no `crouch`, walks exactly as if C had
// never been pressed. (Standing refused under a ceiling is the character's: physics'
// character_tests.cpp, "a crouch passes under a low slab".)
TEST_CASE(
    "walk: C crouches the walker, its eye eased down and up, and a replay crouches the same") {
  constexpr u32 k_key_c = 6;
  const input::RawEvent events[] = {
      key(5, k_key_f, true),       key(7, k_key_f, false),         // onto the ground
      key(20, k_key_c, true),      key(20, k_key_w, true),         // crouch and walk north
      key(20, k_key_lshift, true),                                 // sprint held: ignored crouched
      key(500, k_key_c, false),    key(500, k_key_lshift, false),  // stand, walking on
      key(740, k_key_w, false),
  };
  const view::SessionHeader header = walk_header();
  f32 eye_at_eased = 0.0f;
  f32 eye_before = 0.0f;
  f32 eye_after = 0.0f;
  f64 z_start = 0.0;
  f64 z_crouched = 0.0;
  bool crouched_mid = false;
  f32 amount_mid = 0.0f;
  const Walked a = walk_session(
      header, view::default_fly_map(), std::span<const input::RawEvent>(events, std::size(events)),
      760, [&](const view::FlySession& session, const view::Walker& walker) {
        const u64 t = session.tick().value;
        if (t == 19) eye_before = walker.eye_height();
        if (t == 20 + 59) eye_at_eased = walker.eye_height();  // 60 ticks: a quarter second
        if (t == 140) z_start = walker.feet().z;
        if (t == 380) {
          z_crouched = walker.feet().z;
          crouched_mid = walker.crouched();
          amount_mid = walker.crouch_amount();
        }
        if (t == 760) eye_after = walker.eye_height();
      });
  CHECK(a.walking);
  CHECK(eye_before == 1.65f);
  CHECK(eye_at_eased == doctest::Approx(1.1f).epsilon(1e-4));
  CHECK(crouched_mid);
  CHECK(amount_mid == 1.0f);
  // A second (240 ticks) crouched, north, Shift held: the crouch's 1 m/s, not the sprint's 5.
  const f64 crouched_m = z_start - z_crouched;
  MESSAGE("crouched: " << crouched_m << " m north in a second, the eye " << eye_at_eased);
  CHECK(crouched_m == doctest::Approx(1.0).epsilon(0.03));
  CHECK(eye_after == 1.65f);
  const Walked b = walk_session(header, view::default_fly_map(),
                                std::span<const input::RawEvent>(events, std::size(events)), 760,
                                [](const view::FlySession&, const view::Walker&) {});
  CHECK(a.hash == b.hash);
  CHECK(a.walker_hash == b.walker_hash);

  // The sixth revision's map has no `crouch`: its C presses nothing, and the walk is the one
  // without them, to the bit.
  const input::RawEvent plain[] = {
      key(5, k_key_f, true),       key(7, k_key_f, false),        key(20, k_key_w, true),
      key(20, k_key_lshift, true), key(500, k_key_lshift, false), key(740, k_key_w, false),
  };
  const Walked sixth = walk_session(header, view::default_fly_map(6),
                                    std::span<const input::RawEvent>(events, std::size(events)),
                                    760, [](const view::FlySession&, const view::Walker&) {});
  const Walked none = walk_session(header, view::default_fly_map(6),
                                   std::span<const input::RawEvent>(plain, std::size(plain)), 760,
                                   [](const view::FlySession&, const view::Walker&) {});
  CHECK(sixth.hash == none.hash);
  CHECK(sixth.walker_hash == none.walker_hash);
  CHECK(sixth.hash != a.hash);
}

TEST_CASE("walk: the title says whether the camera flies or walks, and on what") {
  view::TitleStatus status;
  status.sun_rate = 0.0;
  status.live = false;
  char text[160];
  status.mode = view::TitleMode::walking;
  (void)view::format_status(status, text, sizeof(text));
  CHECK(std::string(text) ==
        "walking \xC2\xB7 day still \xC2\xB7 world \xC3\x97"
        "1");
  status.mode = view::TitleMode::walking_ground;
  (void)view::format_status(status, text, sizeof(text));
  CHECK(std::string(text).rfind("walking (ground only) \xC2\xB7 ", 0) == 0);
  status.mode = view::TitleMode::flying;
  (void)view::format_status(status, text, sizeof(text));
  CHECK(std::string(text).rfind("flying \xC2\xB7 day", 0) == 0);
  // The camera behind the walker (P53): `third person` after the mode, before the hour.
  status.mode = view::TitleMode::walking;
  status.third_person = true;
  (void)view::format_status(status, text, sizeof(text));
  CHECK(std::string(text) ==
        "walking \xC2\xB7 third person \xC2\xB7 day still \xC2\xB7 world \xC3\x97"
        "1");
  status.has_hour = true;
  status.hour = 7.5;
  (void)view::format_status(status, text, sizeof(text));
  CHECK(std::string(text).rfind("walking \xC2\xB7 third person \xC2\xB7 07:30 \xC2\xB7 day", 0) ==
        0);
}

#if ENGINE_VIEW_TESTS_DUNES && ENGINE_VIEW_WALK_PHYSICS
TEST_CASE("walk: standing on the erg's moving sand, the eye moves with it and never steps") {
  // The owner's start on the committed erg (x = 140, z = -60; the interdune floor at the
  // mega-draa's toe) with the dunes at 600 game seconds a real second, where on 2026-09-29 his eye
  // dropped 4.7 cm at a time every 0.7-4 s while the drawn sand under it sank 0.2-1.3 mm a frame
  // (docs/experiments/walk-in-time-lapse-2026-09-29.md): the walker the window runs, handed the
  // ground as the renderer's own model draws it a frame at a time (its cadence and its blend, the
  // fields waited for) and stepped four ticks a frame with nothing pressed. Its eye moves with the
  // drawn sand under it, a frame at a time and by what the sand moved give or take the collision's
  // millimetre (scene_collision.md, "The walker goes with the ground").
  const std::string committed =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/desert-erg/scene.json",
                      "content/test-scenes/desert-erg/scene.json");
  if (!test::path_exists(committed)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  renderer::SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(renderer::read_scene_file(committed, desc, error), error);
  renderer::SceneData scene;
  scene.terrain = desc.terrain;
  const renderer::TerrainSampler sampler(scene.terrain);
  REQUIRE(sampler.moves());
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  REQUIRE(std::string(walker.collision()) == "physics");
  const scene_gen::Lattice lattice = renderer::terrain_scene_lattice(scene.terrain);
  const f64 spacing = lattice.spacing;
  const renderer::TimeLapseConfig lapse;
  renderer::TerrainBlend blend;
  blend.time_a = blend.surface_s = scene.terrain.time_s;
  renderer::TerrainNextField next;
  const auto drawn = [&]() {
    view::DrawnGround d;
    d.lattice = lattice;
    d.moving = true;
    d.time_a = blend.time_a;
    d.time_b = blend.has_b ? blend.time_b : blend.time_a;
    d.blend = blend.blend();
    return d;
  };
  walker.set_drawn(drawn());
  WorldPos eye = walker.drop(WorldPos{140.0, 60.0, -60.0});
  for (u32 tick = 0; tick < 120; ++tick)  // settled
    eye = walker.step(view::WalkInput{});
  // The drawn sand under the feet: the pair at the feet's point, blended as drawn.
  const auto sand_at = [&](f64 x, f64 z) {
    const scene_gen::Lattice point = scene_gen::ring_lattice(1);
    const i32 i = static_cast<i32>(std::llround(x * 1000.0));
    const i32 j = static_cast<i32>(std::llround(z * 1000.0));
    f32 ha = 0.0f;
    f32 hb = 0.0f;
    const view::DrawnGround d = drawn();
    REQUIRE(sampler.provider().evaluate(d.time_a, point, i, j, 1, 1, 0, 1, std::span<f32>(&ha, 1)));
    REQUIRE(sampler.provider().evaluate(d.time_b, point, i, j, 1, 1, 0, 1, std::span<f32>(&hb, 1)));
    const f32 t = static_cast<f32>(d.blend);
    return ha * (1.0f - t) + hb * t;
  };
  f64 game = scene.terrain.time_s;
  f64 last_eye = eye.y;
  f32 last_sand = sand_at(eye.x, eye.z);
  const f32 first_sand = last_sand;
  f64 max_eye_step = 0.0;
  f32 max_sand_step = 0.0f;
  f64 worst_gap = 0.0;  // the eye's step over the sand's, in one frame
  for (u32 frame = 0; frame < 1'200; ++frame) {
    game += 600.0 / 60.0;
    if (!next.ready) {
      const f64 from = blend.has_b ? blend.time_b : blend.time_a;
      next.time_s = renderer::terrain_next_time(sampler, from, spacing, lapse.fraction,
                                                lapse.min_step_s, lapse.max_step_s);
      next.delta_m = 2.0;  // at 600 the rate, not the per-frame bound, sets the pace
      next.ready = true;
    }
    (void)renderer::terrain_blend_frame(blend, game, lapse.fraction * spacing, next);
    walker.set_drawn(drawn());
    for (u32 tick = 0; tick < 4; ++tick)
      eye = walker.step(view::WalkInput{});
    const f32 sand = sand_at(eye.x, eye.z);
    max_eye_step = std::max(max_eye_step, std::fabs(eye.y - last_eye));
    max_sand_step = std::max(max_sand_step, std::fabs(sand - last_sand));
    worst_gap =
        std::max(worst_gap, std::fabs((eye.y - last_eye) - static_cast<f64>(sand - last_sand)));
    last_eye = eye.y;
    last_sand = sand;
  }
  MESSAGE("standing on the erg at 600 for 1,200 frames: the sand under the feet moved "
          << last_sand - first_sand << " m, at most " << max_sand_step
          << " m a frame; the eye at most " << max_eye_step << " m a frame, and at most "
          << worst_gap << " m more or less than the sand; the ground under the feet at most "
          << walker.stats().max_ground_error_m << " m off the drawn grid");
  CHECK(last_sand - first_sand < -0.1f);  // it sinks, as it did under the owner
  // Until 2026-09-29 the eye stood still and then dropped 4.7 cm in one frame, three times here.
  CHECK(max_eye_step < 2.0e-3);
  CHECK(worst_gap < 1.5e-3);
}
#endif

TEST_CASE("walk: walking back and forth over the same ground is the same walk each time") {
  // Out and back, twice, in one session: the walker's hash chain differs between the legs (it
  // walked them at different ticks), but the feet at the two turning points are where the ground
  // puts them, and the whole session is a function of its events (two runs, one hash).
  const input::ActionMap map = view::default_fly_map();
  view::SessionHeader header = walk_header();
  header.walking = true;
  const input::RawEvent events[] = {key(10, k_key_w, true), key(490, k_key_w, false),
                                    key(500, k_key_s, true), key(980, k_key_s, false)};
  WorldPos out{};
  WorldPos back{};
  WorldPos start{};
  const Walked a =
      walk_session(header, map, events, 1000, [&](const view::FlySession& s, const view::Walker&) {
        if (s.tick().value == 1) start = s.state().position;
        if (s.tick().value == 490) out = s.state().position;
        if (s.tick().value == 1000) back = s.state().position;
      });
  MESSAGE("out to " << out.z << " and back to " << back.z << " from " << start.z);
  CHECK(out.z < start.z - 2.5);
  CHECK(std::fabs(back.z - start.z) < 0.1);
  CHECK(std::fabs(back.y - start.y) < 0.05);
  const Walked b = walk_session(header, map, events, 1000, [](const auto&, const auto&) {});
  CHECK(a.hash == b.hash);
}

namespace {

// **A scene with no terrain** (W303; apps.md, "A scene with no terrain"): a 20 m floor, its top at
// y = 0, and north of the start (-z) a stair of six 0.18 m risers on 0.3 m treads, from z = -2,
// up to a landing 1.26 m high that runs to z = -9.8 — every piece an instance of one 1 m cube
// declaring a box (scene_collision.md, "How an instance collides"), so the collision is the boxes.
renderer::SceneData stair_scene() {
  renderer::SceneData scene;
  const Vec3 corners[8] = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f},
                           {-0.5f, 0.5f, -0.5f},  {-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f},
                           {0.5f, 0.5f, 0.5f},    {-0.5f, 0.5f, 0.5f}};
  // Counter-clockwise seen from outside: -z, +z, -x, +x, -y, +y.
  const u32 faces[36] = {0, 3, 2, 0, 2, 1, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
                         1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
  std::string error;
  geometry::ClusterLodMesh cube;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(std::span<const Vec3>(corners, 8),
                                              std::span<const u32>(faces, 36),
                                              geometry::ClusterLodOptions{}, cube, &error),
                  error);
  REQUIRE_MESSAGE(
      geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(&cube, 1), scene.lod,
                                     scene.parts, &error),
      error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  u32 first = 0;
  const auto place = [&](Vec3 at, Vec3 half) {
    renderer::SceneInstance instance;
    instance.transform.position = at;
    gfx::InstanceDesc desc;
    REQUIRE_MESSAGE(renderer::make_instance(scene, instance, first, desc, &error), error);
    first += scene.parts[0].cluster_count;
    scene.instances.push_back(desc);
    renderer::PropCollider box;
    box.shape = renderer::PropShape::box;
    box.half_extents = half;
    box.center = Vec3{0.0f, half.y, 0.0f};  // standing on its instance's origin
    scene.colliders.push_back(box);
    scene.instance_colliders.push_back(static_cast<u16>(scene.colliders.size()));
  };
  place(Vec3{0.0f, -1.0f, 0.0f}, Vec3{10.0f, 0.5f, 10.0f});  // the floor, its top at 0
  for (u32 k = 1; k <= 6; ++k) {
    const f32 z = -2.0f - 0.3f * (static_cast<f32>(k) - 0.5f);
    place(Vec3{0.0f, 0.0f, z}, Vec3{1.0f, 0.09f * static_cast<f32>(k), 0.15f});
  }
  place(Vec3{0.0f, 0.0f, -6.8f}, Vec3{1.0f, 0.63f, 3.0f});  // the landing, z from -3.8 to -9.8
  scene.pair_count = first;
  return scene;
}

struct Stairs {
  u64 hash = 0;
  u64 walker_hash = 0;
  bool walking = false;
  WorldPos first{};  // the feet after the first tick
  WorldPos last{};
  view::WalkStats stats;
  JsonValue summary;
};

// A session over the stair scene from `start`, its `events` to `ticks`; `walker` is started by the
// caller, which reads what it says before the session runs.
Stairs climb(view::Walker& walker, WorldPos start, bool walking,
             std::span<const input::RawEvent> events, u64 ticks) {
  view::SessionHeader header = walk_header();
  header.start.position = start;
  header.start.pitch = 0.0f;
  header.walking = walking;
  const input::ActionMap map = view::default_fly_map();  // the session reads it every tick
  view::FlySession session;
  session.set_walker(&walker);
  std::string error;
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  Stairs out;
  u32 cursor = 0;
  for (u64 t = 1; t <= ticks; ++t) {
    cursor = session.run(events, cursor, SimTick{t});
    if (t == 1) out.first = walker.feet();
  }
  out.hash = session.trajectory().hash;
  out.walker_hash = walker.stats().hash;
  out.walking = session.walking();
  out.last = walker.feet();
  out.stats = walker.stats();
  out.summary = walker.summary_json();
  return out;
}

}  // namespace

TEST_CASE("walk: a scene with no terrain is walked on its collision, up a stair, the same twice") {
  const renderer::SceneData scene = stair_scene();
  const input::RawEvent hold_w[] = {key(10, k_key_w, true), key(1450, k_key_w, false)};
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    // A build with no physics has nothing to follow without a terrain, and says so.
    CHECK_FALSE(walker.available());
    CHECK(walker.why().find("nothing to walk on") != std::string::npos);
    return;
  }
  CHECK(walker.available());
  CHECK_FALSE(walker.player());  // nobody stands yet: the collision is made at the first drop
  CHECK(walker.why().find("no terrain") != std::string::npos);
  // `--walk` from 5 m over the floor, W held six seconds north: 9 m at a walk, up the stair.
  const Stairs a = climb(walker, WorldPos{0.0, 5.0, 3.0}, true, hold_w, 1500);
  MESSAGE("first feet y " << a.first.y << ", last (" << a.last.x << ", " << a.last.y << ", "
                          << a.last.z << "), climbed " << a.stats.climb_m << " m, walked "
                          << a.stats.distance_m << " m, hash " << a.hash << ", walker "
                          << a.walker_hash);
  CHECK(a.walking);
  CHECK_FALSE(walker.refused());
  CHECK(walker.player());
  CHECK(walker.ground_ready());
  CHECK(std::fabs(a.first.y) < 0.05);        // on the floor's top
  CHECK(std::fabs(a.last.y - 1.26) < 0.05);  // on the landing
  CHECK(a.last.z < -4.5);                    // past the stair's last riser
  CHECK(a.stats.climb_m > 1.2);
  CHECK(a.summary.find("max_ground_error_m")->is_null());  // no drawn ground: no number
  CHECK(a.summary.find("without_terrain") != nullptr);
  CHECK(a.summary.find("refusals") == nullptr);
  // The same events again over a new walker: the same camera at every tick and the same walker.
  view::Walker again;
  REQUIRE_MESSAGE(again.start(view::WalkParams{}, 240, scene, &error), error);
  const Stairs b = climb(again, WorldPos{0.0, 5.0, 3.0}, true, hold_w, 1500);
  CHECK(a.hash == b.hash);
  CHECK(a.walker_hash == b.walker_hash);
  CHECK(b.last.z == a.last.z);
}

TEST_CASE("walk: with no terrain, a start over nothing is refused by its place and flies") {
  const renderer::SceneData scene = stair_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  // `--walk` 40 m east of the floor's edge, then F pressed there: nothing under either.
  const input::RawEvent press_f[] = {key(5, k_key_f, true), key(7, k_key_f, false)};
  const Stairs s = climb(walker, WorldPos{50.0, 5.0, 0.0}, true, press_f, 60);
  CHECK_FALSE(s.walking);
  CHECK(walker.refused());
  CHECK_FALSE(walker.player());
  CHECK(s.stats.drops == 0);
  const JsonValue* refusals = s.summary.find("refusals");
  REQUIRE(refusals != nullptr);
  u64 count = 0;
  CHECK(refusals->get_u64(count));
  CHECK(count == 2);  // the start and the F
  const JsonValue* at = s.summary.find("refused_at");
  REQUIRE(at != nullptr);
  f64 x = 0.0;
  REQUIRE(at->size() == 3);
  CHECK((*at)[usize{0}].get_f64(x));
  CHECK(x == 50.0);
}

TEST_CASE("walk: with no terrain, a collision that cannot be made at the drop leaves it flying") {
  // The stair scene and a streamed entry no build carries a generator for: something collides, so
  // the walker is available until its first drop, where the collision cannot be made.
  renderer::SceneData scene = stair_scene();
  renderer::StreamedPlacements unknown;
  unknown.generator = "w303-no-such-placement-generator";
  unknown.where = "walk_tests: an unknown generator";
  scene.streamed.push_back(std::move(unknown));
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  CHECK(walker.available());
  // `--walk` over the floor, then F: the start's drop finds no collision and no walker is left, so
  // the session flies (never a walk with no walker, whose camera would stand at the origin) and F
  // switches nothing.
  const input::RawEvent press_f[] = {key(5, k_key_f, true), key(7, k_key_f, false)};
  const Stairs s = climb(walker, WorldPos{0.0, 5.0, 3.0}, true, press_f, 60);
  CHECK_FALSE(s.walking);
  CHECK_FALSE(walker.available());
  CHECK_FALSE(walker.player());
  CHECK_FALSE(walker.refused());
  CHECK(walker.why().find("could not be made") != std::string::npos);
  CHECK(s.stats.drops == 0);
}

// ---- W303's leftovers (W310; apps.md, "A scene with no terrain") ------------------------------

namespace {

// **A scene of props alone**: the stair scene's cube kept as a mesh with no instance of it, and
// declared a prop a game may place whose body is `body` — a box the floor's size, or `None`.
renderer::SceneData props_scene(renderer::PropShape body) {
  renderer::SceneData scene = stair_scene();
  scene.instances.clear();
  scene.instance_colliders.clear();
  scene.colliders.clear();
  scene.pair_count = 0;
  renderer::SceneProp prop;
  prop.name = "floor";
  prop.mesh = 0;
  prop.collider.shape = body;
  prop.collider.half_extents = Vec3{10.0f, 0.5f, 10.0f};
  prop.collider.center = Vec3{0.0f, 0.5f, 0.0f};
  scene.props.push_back(std::move(prop));
  return scene;
}

// The one prop a game has set down (walk.h `PropsFn`): that floor, its top at y = 0, as the stair
// scene's own floor is.
struct FloorProp {
  u64 version = 1;
};
u64 floor_prop(void* context, Vector<view::WalkProp>* out) {
  const FloorProp& set_down = *static_cast<const FloorProp*>(context);
  if (out != nullptr) {
    view::WalkProp prop;
    prop.key = 1;
    prop.mesh = 0;
    prop.origin = WorldPos{0.0, -1.0, 0.0};
    prop.collider.shape = renderer::PropShape::box;
    prop.collider.half_extents = Vec3{10.0f, 0.5f, 10.0f};
    prop.collider.center = Vec3{0.0f, 0.5f, 0.0f};
    out->push_back(prop);
  }
  return set_down.version;
}

// A game's two teleports, asked from the tick observer as game_runner.h's `walker_teleport` is.
struct GameTeleports {
  view::FlySession* session = nullptr;
  u64 tick[2] = {0, 0};
  WorldPos to[2] = {};
  f32 heading[2] = {0.0f, 0.0f};
  f32 pitch[2] = {0.0f, 0.0f};
};
void ask_teleports(void* user, const view::FlySession& session, const input::InputState&) {
  GameTeleports& asked = *static_cast<GameTeleports*>(user);
  for (u32 i = 0; i < 2; ++i) {
    if (session.tick().value == asked.tick[i])
      asked.session->request_teleport(asked.to[i], asked.heading[i], asked.pitch[i]);
  }
}

// A session over the stair scene from 5 m over the floor, started walking, with `asked`'s
// teleports. `map` is the caller's and outlives the session: the session's input state keeps its
// address (input.h `InputState::set_map`) and reads it every tick. `landings`, when given, are the
// ticks each jump waits before it lands, in order, as a recording's header gives them (W239): this
// scene has no ground to read, so without them every jump lands at once.
void start_on_floor(view::FlySession& session, view::Walker& walker, GameTeleports& asked,
                    const input::ActionMap& map, std::span<const u32> landings = {}) {
  view::SessionHeader header = walk_header();
  header.has_landings = !landings.empty();
  for (const u32 ticks : landings)
    header.landings.push_back(ticks);
  header.start.position = WorldPos{0.0, 5.0, 3.0};
  header.start.yaw = 0.0f;
  header.start.pitch = 0.0f;
  header.walking = true;
  session.set_walker(&walker);
  asked.session = &session;
  session.set_tick_observer(&ask_teleports, &asked);
  std::string error;
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
}

}  // namespace

TEST_CASE("walk: with no terrain, a scene of props alone has a walker, who stands on a prop") {
  // Declared `None`, the prop has no body: nothing collides, and there is nothing to walk on.
  {
    const renderer::SceneData none = props_scene(renderer::PropShape::none);
    view::Walker walker;
    std::string error;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, none, &error), error);
    CHECK_FALSE(walker.available());
    CHECK(std::string(walker.collision()) == "none");
    CHECK(walker.why().find("nothing to walk on") != std::string::npos);
  }
  const renderer::SceneData scene = props_scene(renderer::PropShape::box);
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  // A build with no physics has nothing to follow without a terrain. Asked of the build and not of
  // the walker, whose "none" is the very fault this case holds.
  if (std::string(k_collision) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  // Until W310 the walker's own test of what collides left the props out: "nothing in it
  // collides", and no walker.
  CHECK(walker.available());
  CHECK_FALSE(walker.player());
  // A game has set the floor down; `--walk` from 5 m over it stands on it.
  FloorProp set_down;
  walker.set_props(&floor_prop, &set_down);
  const Stairs s = climb(walker, WorldPos{0.0, 5.0, 3.0}, true, {}, 30);
  MESSAGE("feet (" << s.last.x << ", " << s.last.y << ", " << s.last.z << ")");
  CHECK(s.walking);
  CHECK_FALSE(walker.refused());
  CHECK(walker.player());
  CHECK(std::fabs(s.last.y) < 0.05);  // on the prop's top
  CHECK(s.stats.drops == 1);
}

TEST_CASE("walk: with no terrain, a teleport over nothing keeps the view and is no teleport") {
  const renderer::SceneData scene = stair_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  // At tick 10 a game teleports the walker 40 m past the floor's edge, looking elsewhere: nothing
  // is there. At tick 20 onto the landing, looking elsewhere again: it stands there.
  GameTeleports asked;
  asked.tick[0] = 10;
  asked.to[0] = WorldPos{50.0, 5.0, 0.0};
  asked.heading[0] = 1.0f;
  asked.pitch[0] = -0.4f;
  asked.tick[1] = 20;
  asked.to[1] = WorldPos{0.0, 5.0, -6.8};
  asked.heading[1] = 0.5f;
  asked.pitch[1] = -0.3f;
  const input::ActionMap map = view::default_fly_map();  // declared first: outlives the session
  view::FlySession session;
  start_on_floor(session, walker, asked, map);
  REQUIRE(session.walking());
  const std::span<const input::RawEvent> no_events;
  u32 cursor = 0;
  for (u64 t = 1; t <= 15; ++t)
    cursor = session.run(no_events, cursor, SimTick{t});
  // Refused: the walker stands where it stood, the view looks where it looked (until W310 the
  // refused teleport's heading and pitch), and neither the session nor the walker counts it.
  CHECK(walker.refused());
  CHECK(session.walking());
  CHECK(walker.player());
  CHECK(session.teleports() == 0);
  CHECK(walker.stats().teleports == 0);
  CHECK(session.state().yaw == 0.0f);
  CHECK(session.state().pitch == 0.0f);
  CHECK(std::fabs(walker.feet().y) < 0.05);
  CHECK(std::fabs(walker.feet().z - 3.0) < 0.05);
  for (u64 t = 16; t <= 30; ++t)
    cursor = session.run(no_events, cursor, SimTick{t});
  // Taken: the walker on the landing, the view the request's, one teleport.
  CHECK_FALSE(walker.refused());
  CHECK(session.walking());
  CHECK(session.teleports() == 1);
  CHECK(walker.stats().teleports == 1);
  CHECK(session.state().yaw == 0.5f);
  CHECK(session.state().pitch == -0.3f);
  CHECK(std::fabs(walker.feet().y - 1.26) < 0.05);
}

TEST_CASE("walk: with no terrain, a door's teleport over nothing is answered by its refusal") {
  // W353: until it, the refusal above was counted nowhere the door reads, so `--listen`'s
  // `camera.teleport` over nothing was answered `taken: false` after the handler's two seconds.
  const renderer::SceneData scene = stair_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  GameTeleports none;  // no game: the door's writes are the only teleports
  const input::ActionMap map = view::default_fly_map();  // declared first: outlives the session
  view::FlySession session;
  start_on_floor(session, walker, none, map);
  REQUIRE(session.walking());
  const std::span<const input::RawEvent> no_events;
  u32 cursor = 0;
  for (u64 t = 1; t <= 9; ++t)
    cursor = session.run(no_events, cursor, SimTick{t});
  view::CameraDoor door;
  door.configure(false, true);
  view::DoorFrame frame(&door);

  // 40 m past the floor's edge: nothing there. Answered at the frame that drew the tick, refused
  // by name, and counted beside the teleports, not as one.
  view::CameraWrite over;
  over.kind = view::CameraWriteKind::teleport;
  over.position = WorldPos{50.0, 5.0, 0.0};
  const u64 n = door.post(over);
  frame.before_ticks(session);
  for (u64 t = 10; t <= 15; ++t)
    cursor = session.run(no_events, cursor, SimTick{t});
  frame.drawn(session.camera(), 1, view::CameraMode::walk);
  CHECK(session.teleports() == 0);
  CHECK(session.teleports_refused() == 1);
  CHECK(door.last_answer().number == n);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_over_nothing);
  const std::string said =
      view::write_refusal_at(view::WriteOutcome::refused_over_nothing, over.position);
  MESSAGE(said);
  CHECK(said.find("(50.000, 5.000, 0.000)") != std::string::npos);
  CHECK(said.find("nothing is under that place") != std::string::npos);

  // Onto the landing: applied as before, and the refusal is not counted again.
  view::CameraWrite onto = over;
  onto.position = WorldPos{0.0, 5.0, -6.8};
  const u64 m = door.post(onto);
  frame.before_ticks(session);
  for (u64 t = 16; t <= 30; ++t)
    cursor = session.run(no_events, cursor, SimTick{t});
  frame.drawn(session.camera(), 2, view::CameraMode::walk);
  CHECK(session.teleports() == 1);
  CHECK(session.teleports_refused() == 1);
  CHECK(door.last_answer().number == m);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 2u);
}

TEST_CASE("walk: with no terrain, a door's teleport is answered by its own end beside a game's") {
  // W354: until it the door read the session's two counts, which a game's teleports move as well,
  // so a game's landing or refusal in the frame's ticks answered the door's write. Every frame
  // below but the last was answered wrongly; each says how.
  const renderer::SceneData scene = stair_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(k_collision) != "physics") {
    MESSAGE("no physics in this build: a scene with no terrain has no walker to teleport");
    CHECK_FALSE(walker.available());
    return;
  }
  const WorldPos over_nothing{50.0, 5.0, 0.0};  // 40 m past the floor's edge
  const WorldPos over_landing{0.0, 5.0, -6.8};  // the stair's landing, its top at 1.26
  const WorldPos over_floor{3.0, 5.0, 3.0};     // the floor, its top at 0
  const WorldPos over_west{-3.0, 5.0, 3.0};     // the floor again, 6 m away
  // The ticks each jump that begins to wait does wait, in the order they begin.
  const u32 waits[] = {0, 0, 0, 3, 4, 4, 4};
  GameTeleports asked;
  const input::ActionMap map = view::default_fly_map();  // declared first: outlives the session
  view::FlySession session;
  start_on_floor(session, walker, asked, map, waits);
  REQUIRE(session.walking());
  view::CameraDoor door;
  door.configure(false, true);
  view::DoorFrame frame(&door);
  u32 cursor = 0;
  u64 at = 0;
  const auto run_to = [&](u64 tick) {
    while (at < tick)
      cursor = session.run(std::span<const input::RawEvent>{}, cursor, SimTick{++at});
  };
  const auto post = [&](const WorldPos& to) {
    view::CameraWrite write;
    write.kind = view::CameraWriteKind::teleport;
    write.position = to;
    const u64 number = door.post(write);
    frame.before_ticks(session);
    return number;
  };
  const auto draw = [&](u64 index) {
    frame.drawn(session.camera(), index, view::CameraMode::walk);
  };
  run_to(9);

  // Frame 1: the door's is refused at tick 10, a game's lands at tick 12. Was `applied`.
  asked.tick[0] = 12;
  asked.to[0] = over_landing;
  const u64 refused = post(over_nothing);
  run_to(15);
  draw(1);
  CHECK(session.teleports() == 1);
  CHECK(session.teleports_refused() == 1);
  CHECK(door.last_answer().number == refused);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_over_nothing);
  CHECK(std::fabs(walker.feet().y - 1.26) < 0.05);

  // Frame 2: a game asks at the tick that would have taken the door's, and stands in its place;
  // the game's is refused. Was `refused_over_nothing`, of a place that has ground.
  asked.tick[0] = 16;
  asked.to[0] = over_nothing;
  const u64 replaced = post(over_floor);
  run_to(16);
  draw(2);
  CHECK(session.teleports() == 1);
  CHECK(session.teleports_refused() == 2);
  CHECK(door.last_answer().number == replaced);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_replaced);

  // Frame 3: a game's teleport asked at tick 20 is refused at tick 23, the tick that takes the
  // door's, which waits four ticks more. Was `refused_over_nothing`, before it had landed.
  asked.tick[0] = 20;
  run_to(22);
  CHECK(session.teleports_refused() == 2);
  const u64 waiting = post(over_floor);
  run_to(23);
  draw(3);
  CHECK(session.teleports_refused() == 3);
  CHECK(session.teleports() == 1);
  CHECK(door.last_answer().number == replaced);  // no answer yet
  // Frame 4: landed at tick 27, and answered so. Was left at frame 3's refusal.
  run_to(26);
  CHECK(session.teleports() == 1);
  run_to(30);
  draw(4);
  CHECK(session.teleports() == 2);
  CHECK(door.last_answer().number == waiting);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 4u);
  CHECK(std::fabs(walker.feet().x - 3.0) < 0.05);
  CHECK(std::fabs(walker.feet().y) < 0.05);

  // Frame 5: the door's, taken at tick 31, waits; a game's at tick 33 moves where the jump lands,
  // at tick 35, four ticks after it was first asked for. Was `applied`, at the game's place.
  asked.tick[0] = 33;
  asked.to[0] = over_west;
  const u64 moved = post(over_landing);
  run_to(32);
  draw(5);
  CHECK(door.last_answer().number == waiting);  // no answer yet
  run_to(36);
  draw(6);
  CHECK(session.teleports() == 3);
  CHECK(door.last_answer().number == moved);
  CHECK(door.last_answer().outcome == view::WriteOutcome::refused_replaced);
  CHECK(std::fabs(walker.feet().x + 3.0) < 0.05);

  // Frame 7: the walk is left while the door's waits. Taken at tick 37 and due at tick 41, it lands
  // at tick 39, the press's, as a flight's does: the camera at the place asked for, 5 m up and not
  // at an eye's height over the landing, and the write `applied`. The counts answered this one
  // rightly too; it fails if the walk's leaving does not tell the request its end (`on_tick`'s
  // `end_teleport` beside `forget_landing`), which leaves the door waiting and frame 6's answer.
  const input::RawEvent leave[] = {key(39, k_key_f, true), key(40, k_key_f, false)};
  const u64 left = post(over_landing);
  run_to(38);
  draw(7);
  CHECK(session.walking());
  CHECK(door.last_answer().number == moved);  // no answer yet
  u32 pressed = 0;
  while (at < 40)
    pressed = session.run(leave, pressed, SimTick{++at});
  draw(8);
  CHECK_FALSE(session.walking());
  CHECK(session.teleports() == 4);
  CHECK(session.teleports_refused() == 3);
  CHECK(door.last_answer().number == left);
  CHECK(door.last_answer().outcome == view::WriteOutcome::applied);
  CHECK(door.last_answer().frame == 8u);
  CHECK(std::fabs(session.state().position.y - 5.0) < 0.05);
  CHECK(std::fabs(session.state().position.z + 6.8) < 0.05);
}

TEST_CASE("walk: with no terrain, a refused drop leaves no player, and the next drop stands") {
  const renderer::SceneData scene = stair_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  // Walking from the start; F at 5 flies; a flight's teleport at 10 takes the camera 40 m past the
  // floor's edge; F at 15 drops there onto nothing; a flight's teleport at 20 brings the camera
  // back over the floor; F at 25 drops onto it.
  GameTeleports asked;
  asked.tick[0] = 10;
  asked.to[0] = WorldPos{50.0, 5.0, 0.0};
  asked.tick[1] = 20;
  asked.to[1] = WorldPos{0.0, 5.0, 3.0};
  const input::ActionMap map = view::default_fly_map();  // declared first: outlives the session
  view::FlySession session;
  start_on_floor(session, walker, asked, map);
  REQUIRE(session.walking());
  const input::RawEvent presses[] = {key(5, k_key_f, true),  key(6, k_key_f, false),
                                     key(15, k_key_f, true), key(16, k_key_f, false),
                                     key(25, k_key_f, true), key(26, k_key_f, false)};
  u32 cursor = 0;
  for (u64 t = 1; t <= 8; ++t)
    cursor = session.run(presses, cursor, SimTick{t});
  // Flying after a walk: the walker is still put down where it stood, as over a terrain.
  CHECK_FALSE(session.walking());
  CHECK(walker.player());
  for (u64 t = 9; t <= 18; ++t)
    cursor = session.run(presses, cursor, SimTick{t});
  // The drop over nothing is refused and the session flies on: no player now (until W310 the walk
  // before it left `player()` true while the camera flew).
  CHECK(walker.refused());
  CHECK_FALSE(session.walking());
  CHECK_FALSE(walker.player());
  CHECK_FALSE(walker.on_ground());
  CHECK_FALSE(walker.ground_ready());
  CHECK(walker.stats().drops == 1);
  CHECK(std::fabs(session.state().position.x - 50.0) < 1.0e-6);  // the camera where it flew
  for (u64 t = 19; t <= 40; ++t)
    cursor = session.run(presses, cursor, SimTick{t});
  // The next drop finds the floor: the walker is put down again.
  CHECK_FALSE(walker.refused());
  CHECK(session.walking());
  CHECK(walker.player());
  CHECK(walker.stats().drops == 2);
  CHECK(std::fabs(walker.feet().y) < 0.05);
  CHECK(std::fabs(walker.feet().z - 3.0) < 0.05);
}

// **The collision is told the walk's ring with nothing built ahead** (W286; scene_collision.md, "A
// triangle has one tile"). It holds a cut triangle's one tile to what the ring keeps: at a ring of
// 0.9 tiles the reach is (0.9 - 0.7071) * 32 - 1 = 5.17 m, and 8 m if the ring is left unsaid. The
// walker stands 5 m inside the corner (32, 32) of its tile on both sides, on a sheet 400 m across:
// the tile past the corner is 7.07 m off and its middle 29.7 m, past the ring's 28.8, so it is
// never held, and the ground is ready only if the reach asked for is under 7.07 m.
//
// What makes it fail: `Config::ring_radius_tiles` said only when tiles are built ahead
// (`walk.collision.prefetch_tiles` above 0), which leaves triangles in no held tile.
TEST_CASE("walk: the collision is told the walk's ring with nothing built ahead") {
  struct Reset {
    tunables::Tunable* tunable;
    ~Reset() {
      if (tunable != nullptr) tunable->reset();
    }
  };
  renderer::SceneData scene;
  const Vec3 corners[4] = {{-200.0f, 0.0f, -200.0f},
                           {-200.0f, 0.0f, 200.0f},
                           {200.0f, 0.0f, 200.0f},
                           {200.0f, 0.0f, -200.0f}};
  const u32 faces[6] = {0, 1, 3, 1, 2, 3};  // counter-clockwise seen from above
  std::string error;
  geometry::ClusterLodMesh sheet;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(std::span<const Vec3>(corners, 4),
                                              std::span<const u32>(faces, 6),
                                              geometry::ClusterLodOptions{}, sheet, &error),
                  error);
  REQUIRE_MESSAGE(
      geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(&sheet, 1),
                                     scene.lod, scene.parts, &error),
      error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  gfx::InstanceDesc desc;
  REQUIRE_MESSAGE(renderer::make_instance(scene, renderer::SceneInstance{}, 0, desc, &error),
                  error);
  scene.instances.push_back(desc);
  scene.pair_count = scene.parts[0].cluster_count;

  tunables::Tunable* prefetch = tunables::find("walk.collision.prefetch_tiles");
  const Reset reset{prefetch};
  view::WalkParams params;
  params.radius_tiles = 0.9f;
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(params, 240, scene, &error), error);
  if (std::string(walker.collision()) != "physics") {
    CHECK_FALSE(walker.available());
    return;
  }
  REQUIRE(prefetch != nullptr);
  REQUIRE(prefetch->set_from_text("0", nullptr));  // read at the drop, which makes the collision
  (void)walker.drop(WorldPos{27.0, 5.0, 27.0});
  REQUIRE(walker.player());
  CHECK(std::fabs(walker.feet().y) < 0.05);
  CHECK(walker.ground_ready());
}

namespace {

// Water deepening eastwards from x = 2 at half a metre a metre: the chest's 1.4 m at x = 4.8. A
// function of the position alone, as every depth was before W307: what the feet stand on is not
// read.
f32 shelving(const void*, WorldPos at, const view::WadeFloor&) noexcept {
  return std::max(0.0f, 0.5f * (static_cast<f32>(at.x) - 2.0f));
}
f32 dry(const void*, WorldPos, const view::WadeFloor&) noexcept { return 0.0f; }
// The same shore where the walker says it stands on the terrain, and 9 m deep (past the chest)
// where it says anything else: a walker on the heightfield that read a floor would stop at once.
f32 shelving_on_terrain(const void* context, WorldPos at, const view::WadeFloor& under) noexcept {
  return under.terrain ? shelving(context, at, under) : 9.0f;
}

struct Waded {
  WorldPos feet{};
  view::WalkStats stats;
};

// A walker dropped at the origin of the waves, walking east for `east` ticks and then west for
// `west`, with the water `depth` (none when null).
Waded wade(view::DepthFn depth, u32 east, u32 west) {
  const renderer::SceneData scene = waves_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  if (depth != nullptr) walker.set_water(depth, nullptr);
  (void)walker.drop(WorldPos{0.0, 10.0, 0.0});
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // forward (-sin yaw, 0, -cos yaw): +x
  for (u32 t = 0; t < east; ++t)
    (void)walker.step(in);
  in.yaw = 1.5707963f;  // -x
  for (u32 t = 0; t < west; ++t)
    (void)walker.step(in);
  return Waded{walker.feet(), walker.stats()};
}

}  // namespace

TEST_CASE("walk: wading slows the walker by the declared curve, and the chest's water stops it") {
  // The curve: full speed to the ankle, half by the waist, a quarter at the chest and beyond.
  CHECK(view::wade_scale(0.0f) == 1.0f);
  CHECK(view::wade_scale(0.3f) == 1.0f);
  CHECK(view::wade_scale(0.65f) == doctest::Approx(0.75f));
  CHECK(view::wade_scale(1.0f) == doctest::Approx(0.5f));
  CHECK(view::wade_scale(1.2f) == doctest::Approx(0.375f));
  CHECK(view::wade_scale(1.4f) == doctest::Approx(0.25f));
  CHECK(view::wade_scale(3.0f) == 0.25f);
  // Twenty seconds east at a walk, 30 m on dry ground: into the water, slower and slower, and
  // stopped where it reaches the chest — and no further however long W is held.
  const Waded in_water = wade(&shelving, 4800, 0);
  MESSAGE("waded east to x = " << in_water.feet.x << ", " << in_water.stats.max_depth_m
                               << " m deep, " << in_water.stats.stopped_ticks << " ticks stopped");
  CHECK(in_water.feet.x > 4.7);
  CHECK(in_water.feet.x < 4.9);
  CHECK(in_water.stats.max_depth_m >= view::k_wade_chest_m);
  CHECK(in_water.stats.max_depth_m < view::k_wade_chest_m + 0.05f);
  CHECK(in_water.stats.stopped_ticks > 3000u);
  CHECK(in_water.stats.wading_ticks > in_water.stats.stopped_ticks);
  // The wall is one way: a walker at the chest wades back out.
  const Waded back = wade(&shelving, 4800, 960);
  CHECK(back.feet.x < in_water.feet.x - 0.5);
  // The same walk twice is the same walk.
  const Waded again = wade(&shelving, 4800, 960);
  CHECK(again.feet == back.feet);
  CHECK(again.stats.hash == back.stats.hash);
  // Where there is no water the walker is the one it always was, to the bit: no depth function,
  // and a depth function that answers 0 everywhere, walk the same floats.
  const Waded none = wade(nullptr, 4800, 0);
  const Waded zero = wade(&dry, 4800, 0);
  CHECK(none.feet.x > 25.0);
  CHECK(zero.feet == none.feet);
  CHECK(zero.stats.hash == none.stats.hash);
  CHECK(none.stats.wading_ticks == 0u);
}

// **On the heightfield the water is the terrain's** (W307; water.md, "Wading"): a walker standing
// on the terrain is told so, and wades the floats the old rule — the depth a function of the
// position alone — gives: the same feet, the same hash, the same wading counts, in either walker.
TEST_CASE("walk: on the heightfield the depth is the terrain's, the floats the old rule waded") {
  const Waded old_rule = wade(&shelving, 4800, 960);
  const Waded on_terrain = wade(&shelving_on_terrain, 4800, 960);
  CHECK(on_terrain.feet == old_rule.feet);
  CHECK(on_terrain.stats.hash == old_rule.stats.hash);
  CHECK(on_terrain.stats.max_depth_m == old_rule.stats.max_depth_m);
  CHECK(on_terrain.stats.wading_ticks == old_rule.stats.wading_ticks);
  CHECK(on_terrain.stats.stopped_ticks == old_rule.stats.stopped_ticks);
  CHECK(old_rule.stats.stopped_ticks > 0u);  // it did reach the chest, so the walk is a wade
}

namespace {

// **The depth over what the feet stand on** (W307): a pond at `level_m` over a flat ground of the
// double's own at `terrain_m`, answering as engine-view's water does — the level less that ground
// where the walker says it stands on the terrain, less the floor's height where it says anything
// else. Each case picks `terrain_m` so that reading it by mistake gives an answer the case refuses.
struct Pond {
  f64 level_m = 0.0;
  f64 terrain_m = 0.0;
};
f32 pond_depth(const void* context, WorldPos, const view::WadeFloor& under) noexcept {
  const Pond& pond = *static_cast<const Pond*>(context);
  const f64 to = under.terrain ? pond.terrain_m : under.height_m;
  return static_cast<f32>(std::max(0.0, pond.level_m - to));
}

// A 20 m floor of one declared box, its top at `top` (the stair scene's cube, as its floor is
// built), over the waves' terrain — about a metre either side of 0 — or over no terrain.
renderer::SceneData floor_scene(bool terrain, f32 top) {
  renderer::SceneData scene = terrain ? waves_scene() : renderer::SceneData{};
  const Vec3 corners[8] = {{-0.5f, -0.5f, -0.5f}, {0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, -0.5f},
                           {-0.5f, 0.5f, -0.5f},  {-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f},
                           {0.5f, 0.5f, 0.5f},    {-0.5f, 0.5f, 0.5f}};
  const u32 faces[36] = {0, 3, 2, 0, 2, 1, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
                         1, 2, 6, 1, 6, 5, 0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2};
  std::string error;
  geometry::ClusterLodMesh cube;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(std::span<const Vec3>(corners, 8),
                                              std::span<const u32>(faces, 36),
                                              geometry::ClusterLodOptions{}, cube, &error),
                  error);
  REQUIRE_MESSAGE(
      geometry::merge_cluster_meshes(std::span<const geometry::ClusterLodMesh>(&cube, 1), scene.lod,
                                     scene.parts, &error),
      error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  renderer::SceneInstance instance;
  instance.transform.position = Vec3{0.0f, top - 1.0f, 0.0f};
  gfx::InstanceDesc desc;
  REQUIRE_MESSAGE(renderer::make_instance(scene, instance, 0, desc, &error), error);
  scene.instances.push_back(desc);
  renderer::PropCollider box;
  box.shape = renderer::PropShape::box;
  box.half_extents = Vec3{10.0f, 0.5f, 10.0f};
  box.center = Vec3{0.0f, 0.5f, 0.0f};  // standing on its instance's origin: the top at `top`
  scene.colliders.push_back(box);
  scene.instance_colliders.push_back(static_cast<u16>(scene.colliders.size()));
  scene.pair_count = scene.parts[0].cluster_count;
  return scene;
}

struct PondWalk {
  bool physical = false;
  WorldPos feet{};
  view::WalkStats stats;
};

// A walker over `scene` dropped from 5 m over its floor's middle, walking east for `ticks` in
// `pond`. A build without physics has no floor to stand on (`physical` false): it follows the
// terrain, or with none has no walker, and the depth is the terrain's as before.
PondWalk walk_pond(const renderer::SceneData& scene, f32 top, const Pond& pond, u32 ticks) {
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  PondWalk out;
  out.physical = std::string(walker.collision()) == "physics";
  if (!out.physical) return out;
  walker.set_water(&pond_depth, &pond);
  (void)walker.drop(WorldPos{0.0, static_cast<f64>(top) + 5.0, 0.0});
  REQUIRE_FALSE(walker.refused());
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // +x
  for (u32 t = 0; t < ticks; ++t)
    (void)walker.step(in);
  out.feet = walker.feet();
  out.stats = walker.stats();
  return out;
}

}  // namespace

// **The depth is measured to the floor stood on** (W307; water.md, "Wading"; apps.md, "A scene with
// no terrain"): a floor 0.5 m under a pond's level wades 0.5 m with the terrain 20 m below it, 20 m
// above it, and with no terrain, two seconds east at every step. The bound: the floor's top is a
// float sum of the instance's origin and its box (an ulp at 20 m is 1.9e-6 m) and the ray's hit is
// its start plus 20 km times an f32 fraction near 3.5e-6 (an ulp of 2.3e-13, 5e-9 m), so 1e-5 m
// holds both five times over and refuses the 2 cm the feet stand above the floor by.
TEST_CASE("walk: the water is measured to the floor stood on, whatever the terrain under it") {
  constexpr u32 k_ticks = 480;
  struct Place {
    bool terrain;
    f32 top;
    f64 double_terrain;  // read by mistake: 50.5 m, 20.5 m (both past the chest) and dry
    const char* what;
  };
  const Place places[3] = {{false, 0.0f, -50.0, "no terrain"},
                           {true, 20.0f, 0.0, "the terrain 20 m below"},
                           {true, -20.0f, 0.0, "the terrain 20 m above"}};
  for (const Place& place : places) {
    INFO(std::string(place.what));  // a char pointer is printed as its address
    const renderer::SceneData scene = floor_scene(place.terrain, place.top);
    const Pond pond{static_cast<f64>(place.top) + 0.5, place.double_terrain};
    const PondWalk walked = walk_pond(scene, place.top, pond, k_ticks);
    if (!walked.physical) {
      MESSAGE("no physics in this build: no floor to stand on over " << std::string(place.what));
      continue;
    }
    MESSAGE(std::string(place.what) << ": feet (" << walked.feet.x << ", " << walked.feet.y << "), "
                                    << walked.stats.max_depth_m << " m deep, "
                                    << walked.stats.wading_ticks << " ticks wading");
    CHECK(std::fabs(walked.feet.y - static_cast<f64>(place.top)) < static_cast<f64>(k_feet_slack));
    CHECK(std::fabs(walked.stats.max_depth_m - 0.5f) < 1.0e-5f);
    CHECK(walked.stats.wading_ticks == k_ticks);
    CHECK(walked.stats.stopped_ticks == 0u);
    // Slowed by the half metre (`wade_scale(0.5)`, 0.857) and no more: 2 s at 1.5 m/s is 3 m.
    CHECK(walked.feet.x > 2.3);
    CHECK(walked.feet.x < 2.9);
  }
}

// **A floor over the level is dry** (W307): the floor 20 m over the waves, the pond's level 10 m
// over the terrain under it, which the depth measured to the terrain would wade chest deep and
// stop.
TEST_CASE("walk: a walker on a floor above the water's level stays dry over flooded terrain") {
  const renderer::SceneData scene = floor_scene(true, 20.0f);
  const Pond pond{10.0, 0.0};
  const PondWalk walked = walk_pond(scene, 20.0f, pond, 480);
  if (!walked.physical) {
    MESSAGE("no physics in this build: the walker follows the terrain, under the pond");
    return;
  }
  MESSAGE("over flooded terrain: feet (" << walked.feet.x << ", " << walked.feet.y << "), "
                                         << walked.stats.max_depth_m << " m deep, "
                                         << walked.stats.wading_ticks << " ticks wading");
  CHECK(walked.stats.wading_ticks == 0u);
  CHECK(walked.stats.max_depth_m == 0.0f);
  CHECK(walked.feet.x > 2.9);  // full speed: 3 m in 2 s
}

namespace {

// The room of the two cases below, under the waves' terrain (about a metre either side of 0): 20 m
// a side, its floor's top at -12 m and its ceiling 3 m over it.
constexpr f64 k_room_floor = -12.0;
constexpr f64 k_room_ceiling = -9.0;

// The space that holds it, declared a tenth of a metre under its floor.
void declare_space(renderer::SceneData& scene, f64 x0, f64 x1, f64 floor_m, f64 roof_m,
                   const char* name) {
  scene::TerrainSpace space;
  space.name = name;
  space.polygon = {WorldPos{x0, 0.0, -10.0}, WorldPos{x1, 0.0, -10.0}, WorldPos{x1, 0.0, 10.0},
                   WorldPos{x0, 0.0, 10.0}};
  space.floor_m = floor_m;
  space.roof_m = roof_m;
  std::string error;
  REQUIRE_MESSAGE(scene.terrain.spaces.build({&space, 1}, {}, &error), error);
}

// The floor (`floor_scene`'s box) and a second instance of the same mesh as the ceiling.
renderer::SceneData room_scene(bool declared) {
  renderer::SceneData scene = floor_scene(true, static_cast<f32>(k_room_floor));
  std::string error;
  renderer::SceneInstance ceiling;
  ceiling.transform.position = Vec3{0.0f, static_cast<f32>(k_room_ceiling), 0.0f};
  gfx::InstanceDesc desc;
  REQUIRE_MESSAGE(renderer::make_instance(scene, ceiling, scene.pair_count, desc, &error), error);
  scene.instances.push_back(desc);
  // Copied first: a push of the vector's own element would read it after the vector has moved.
  const u16 collider = scene.instance_colliders[0];
  scene.instance_colliders.push_back(collider);
  scene.pair_count += scene.parts[0].cluster_count;
  if (declared) declare_space(scene, -10.0, 10.0, k_room_floor - 0.1, k_room_ceiling, "platform");
  return scene;
}

struct RoomWalk {
  bool physical = false;
  bool refused = false;
  bool ready = false;    // `ground_ready` at every tick
  f64 worst_m = 0.0;     // the feet's largest distance from the floor's top
  f64 overhead_m = 0.0;  // `collision_ground` over the room, at the end
  bool overhead = false;
  WorldPos feet{};
  view::WalkStats stats;
};

// Put down from the middle of the room's air, then four seconds east.
RoomWalk walk_room(const renderer::SceneData& scene) {
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  RoomWalk out;
  out.physical = std::string(walker.collision()) == "physics";
  (void)walker.drop(WorldPos{-4.0, -10.5, 0.0});
  out.refused = walker.refused();
  if (!out.physical || out.refused) return out;
  out.ready = walker.ground_ready();
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // +x
  for (u32 t = 0; t < 960; ++t) {
    (void)walker.step(in);
    out.ready = out.ready && walker.ground_ready();
    out.worst_m = std::max(out.worst_m, std::fabs(walker.feet().y - k_room_floor));
  }
  out.feet = walker.feet();
  out.stats = walker.stats();
  out.overhead = walker.collision_ground(out.feet.x, out.feet.z, out.overhead_m);
  return out;
}

}  // namespace

// **A room under the street** (W323; terrain.md, "Spaces under the ground"): the terrain overhead
// is still, so nothing moves a walker off its floor, and the declaration moves nothing either: the
// walk is the one the same scene without it gives, to the bit.
TEST_CASE(
    "walk: a walker stands in a declared room under a still terrain and walks it to the same end "
    "twice") {
  const renderer::SceneData scene = room_scene(true);
  const RoomWalk a = walk_room(scene);
  if (!a.physical) {
    // Following the ground there is no floor to know of: refused, not put on the street.
    MESSAGE("no physics in this build: the drop inside the space is refused");
    CHECK(a.refused);
    return;
  }
  REQUIRE_FALSE(a.refused);
  MESSAGE("feet (" << a.feet.x << ", " << a.feet.y << "), at most " << a.worst_m
                   << " m off the floor, walked " << a.stats.distance_m << " m, hash "
                   << a.stats.hash);
  CHECK(a.ready);
  CHECK(a.worst_m < static_cast<f64>(k_feet_slack));
  CHECK(a.feet.x > 1.8);  // six metres from -4 at a walk
  CHECK(a.stats.climb_m < 0.05);
  // The place's ground is still the street: what the ears' shelter and a game ask by (x, z).
  REQUIRE(a.overhead);
  CHECK(a.overhead_m > -2.0);
  const RoomWalk b = walk_room(scene);
  CHECK(a.stats.hash == b.stats.hash);
  CHECK(a.feet == b.feet);
  const RoomWalk undeclared = walk_room(room_scene(false));
  CHECK(a.stats.hash == undeclared.stats.hash);
  CHECK(a.feet == undeclared.feet);
}

// **No floor in a space is nothing to stand on** (W323), as no collision is with no terrain (W303):
// the street overhead is not what a camera in a tunnel is put down on.
TEST_CASE("walk: a drop in a declared space with nothing under it is refused, naming the place") {
  const WorldPos inside{2.0, -11.5, 3.0};
  renderer::SceneData scene = waves_scene();
  std::string error;
  {
    // Undeclared, the same drop comes up to the surface: what the declaration is for.
    view::Walker walker;
    REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
    (void)walker.drop(inside);
    CHECK_FALSE(walker.refused());
    CHECK(walker.feet().y > -2.0);
  }
  declare_space(scene, -10.0, 10.0, -14.0, -9.0, "bore");
  view::Walker walker;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  REQUIRE(walker.available());
  CHECK(std::string(walker.collision()) == k_collision);
  CHECK(walker.player());  // over a terrain there is one to wait for before its first drop
  // Put down outside it first: on the street over it, and beside it at its own height.
  for (const WorldPos outside : {WorldPos{2.0, 20.0, 3.0}, WorldPos{20.0, -11.5, 3.0}}) {
    (void)walker.drop(outside);
    CHECK_FALSE(walker.refused());
    CHECK(walker.player());
    CHECK(walker.feet().y > -2.0);
  }
  CHECK(walker.summary_json().find("refusals") == nullptr);
  const WorldPos back = walker.drop(inside);
  CHECK(walker.refused());
  CHECK_FALSE(walker.player());
  CHECK(back == inside);  // the camera flies on from where it was
  CHECK(walker.stats().drops == 2u);
  const JsonValue summary = walker.summary_json();
  const JsonValue* refusals = summary.find("refusals");
  REQUIRE(refusals != nullptr);
  u64 count = 0;
  CHECK(refusals->get_u64(count));
  CHECK(count == 1u);
  const JsonValue* at = summary.find("refused_at");
  REQUIRE(at != nullptr);
  REQUIRE(at->size() == 3);
  const f64 expected[3] = {inside.x, inside.y, inside.z};
  for (usize k = 0; k < 3; ++k) {
    f64 value = 0.0;
    CHECK((*at)[k].get_f64(value));
    CHECK(value == expected[k]);
  }
  // Refused is not stopped: the next drop that finds ground stands on it.
  (void)walker.drop(WorldPos{2.0, 20.0, 3.0});
  CHECK_FALSE(walker.refused());
  CHECK(walker.player());
  // A teleport refused leaves the walker standing where it stood, a player still.
  (void)walker.teleport(inside);
  CHECK(walker.refused());
  CHECK(walker.player());
}

// A space open to the sky, a dry dock whose heights hold the surface and 0 m (W323). A question by
// place is asked at y = 0 (`collision_ground`) and is still answered there. The ground-follow has
// no floor to meet, so the dock is an edge it stops at rather than a ground it walks over.
TEST_CASE(
    "walk: over a space open to the sky a place has its ground, and the ground-follow stops") {
  renderer::SceneData scene = waves_scene();
  declare_space(scene, 1.5, 10.0, -6.0, 5.0, "dock");
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  (void)walker.drop(WorldPos{0.0, 20.0, 0.0});
  REQUIRE_FALSE(walker.refused());
  if (std::string(walker.collision()) == "physics") {
    f64 height = 0.0;
    REQUIRE(walker.collision_ground(5.0, 0.0, height));
    CHECK(std::fabs(height) < 2.0);
    MESSAGE("physics in this build: the walker stands on what its collision holds");
    return;
  }
  view::WalkInput in;
  in.move = Vec2{0.0f, 1.0f};
  in.yaw = -1.5707963f;  // +x
  for (u32 t = 0; t < 480; ++t)
    (void)walker.step(in);
  CHECK(walker.feet().x > 1.45);
  CHECK(walker.feet().x <= 1.5005);  // the edge itself is outside, to the nearest millimetre
  (void)walker.drop(WorldPos{4.0, 20.0, 0.0});
  CHECK(walker.refused());
}

#if ENGINE_VIEW_WALK_PHYSICS
namespace {

constexpr u32 k_key_e = 8;  // `interact` (fly_camera.cpp, revision 5)

struct DoorMesh {
  Vector<Vec3> positions;
  Vector<u32> indices;
};

// A box standing on y = y0 round (cx, cz), faces wound outwards.
void door_box(DoorMesh& m, Vec3 half, f32 cx, f32 cz) {
  const u32 base = m.positions.size();
  for (u32 k = 0; k < 8; ++k) {
    m.positions.push_back(Vec3{cx + ((k & 1) ? half.x : -half.x), (k & 2) ? 2.0f * half.y : 0.0f,
                               cz + ((k & 4) ? half.z : -half.z)});
  }
  const u32 faces[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1},
                           {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
  for (const auto& f : faces) {
    const u32 tri[6] = {f[0], f[1], f[2], f[0], f[2], f[3]};
    for (const u32 v : tri)
      m.indices.push_back(base + v);
  }
}

// The waves made flat, a wall across z = 20 with a 0.9 m doorway at x = 0 that declares its leaf
// (section 53: hung at x = -0.45 on the wall's south face, shut across the gap, swinging north),
// and the leaf drawn as the scene's instance 1 standing shut in the doorway (`SceneData::leaves`),
// which the collision must leave out: the door's box is what stops the walker.
renderer::SceneData door_scene() {
  renderer::SceneData scene = waves_scene();
  scene.terrain.dune_height = 0.0f;
  DoorMesh wall;
  door_box(wall, Vec3{2.275f, 1.0f, 0.05f}, -2.725f, 20.05f);
  door_box(wall, Vec3{2.275f, 1.0f, 0.05f}, 2.725f, 20.05f);
  DoorMesh leaf;
  door_box(leaf, Vec3{0.45f, 1.0f, 0.025f}, 0.0f, 19.975f);
  Vector<geometry::ClusterLodMesh> lods;
  std::string error;
  for (const DoorMesh* m : {&wall, &leaf}) {
    geometry::ClusterLodMesh lod;
    REQUIRE_MESSAGE(
        geometry::build_cluster_lod(std::span<const Vec3>(m->positions.data(), m->positions.size()),
                                    std::span<const u32>(m->indices.data(), m->indices.size()),
                                    geometry::ClusterLodOptions{}, lod, &error),
        error);
    lods.push_back(std::move(lod));
  }
  REQUIRE_MESSAGE(geometry::merge_cluster_meshes(
                      std::span<const geometry::ClusterLodMesh>(lods.data(), lods.size()),
                      scene.lod, scene.parts, &error),
                  error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  scene.terrain_mesh = ~0u;
  u32 first = 0;
  for (u32 mesh = 0; mesh < 2; ++mesh) {
    renderer::SceneInstance placed;
    placed.mesh = mesh;
    gfx::InstanceDesc desc;
    REQUIRE(renderer::make_instance(scene, placed, first, desc, &error));
    first += scene.parts[mesh].cluster_count;
    scene.instances.push_back(desc);
  }
  scene.pair_count = first;
  scene.sources.resize(scene.parts.size());
  geometry::ClusterFileDoor r;
  r.pivot = Vec3{-0.45f, 0.0f, 20.0f};
  r.shut_x = 1.0f, r.shut_z = 0.0f;
  r.swing_x = 0.0f, r.swing_z = 1.0f;
  r.width_m = 0.9f;
  r.height_m = 2.0f;
  r.thickness_m = 0.05f;
  r.flags = geometry::k_door_flag_door;
  scene.sources[0].doors.push_back(r);
  scene.leaves.push_back(renderer::SceneLeaf{1, 0, 0, 1, 1.0f, 0});
  return scene;
}

bool refuse_doors(void* refused, const view::WalkDoor&, bool) {
  ++*static_cast<u32*>(refused);
  return false;
}

struct DoorWalk {
  f64 end_z = 0.0;
  i32 angle_mdeg = 0;
  u64 interacts = 0, refusals = 0;
  u32 moving_ticks = 0;  // ticks whose flush wrote the leaf
  u32 first_moving = 0, last_moving = 0;
  u32 stray_writes = 0;  // writes of another instance, or more than one a tick
  Quat last_rotation{};
  WorldPos last_origin{};
  WorldPos hinge{};
  u64 hash = 0;
};

// Walking north (yaw pi) from z = 16 toward the shut door with W held, E pressed against it at
// tick 600, through the session and its input log as every other walk here; the leaf's moves read
// after every tick, as engine-view's frames flush them.
DoorWalk walk_to_door(bool refuse) {
  const renderer::SceneData scene = door_scene();
  view::Walker walker;
  std::string error;
  REQUIRE_MESSAGE(walker.start(view::WalkParams{}, 240, scene, &error), error);
  REQUIRE(std::string(walker.collision()) == "physics");
  u32 refused = 0;
  if (refuse) walker.set_door_service(&refuse_doors, &refused);
  view::SessionHeader header = walk_header();
  header.start.position = WorldPos{0.0, 3.0, 16.0};
  header.start.yaw = 3.14159265f;
  header.start.pitch = 0.0f;
  header.walking = true;
  view::FlySession session;
  session.set_walker(&walker);
  const input::ActionMap map = view::default_fly_map();
  REQUIRE_MESSAGE(session.start(map, header, &error), error);
  const input::RawEvent events[] = {key(10, k_key_w, true), key(600, k_key_e, true),
                                    key(602, k_key_e, false), key(1400, k_key_w, false)};
  DoorWalk out;
  u32 cursor = 0;
  for (u64 t = 1; t <= 1500; ++t) {
    cursor = session.run(events, cursor, SimTick{t});
    std::span<const u32> indices;
    std::span<const renderer::SceneInstance> placements;
    walker.leaf_moves(indices, placements);
    if (indices.empty()) continue;
    if (indices.size() != 1 || indices[0] != 1 || placements[0].mesh != 1) ++out.stray_writes;
    if (out.moving_ticks++ == 0) out.first_moving = static_cast<u32>(t);
    out.last_moving = static_cast<u32>(t);
    out.last_rotation = placements[0].transform.rotation;
    out.last_origin = placements[0].origin;
  }
  REQUIRE(walker.door_count() == 1);
  view::WalkDoor door;
  REQUIRE(walker.door(0, door));
  out.end_z = walker.feet().z;
  out.angle_mdeg = door.angle_mdeg;
  out.hinge = door.hinge;
  out.interacts = walker.door_interacts();
  out.refusals = walker.door_refusals();
  CHECK(refused == out.refusals);
  out.hash = session.trajectory().hash;
  return out;
}

}  // namespace

// **The walker's interact opens the door it faces, and the leaf is drawn as it turns** (S91;
// scene_collision.md, "What is drawn swings with what collides"; apps.md, "Doors a module answers
// for"): a walk at the shut door stops at its face; E against it opens it, the leaf's instance is
// written on each tick the door turns and on no other, standing at the door's pose, and the walker
// goes through. A game's door service that answers no keeps it shut and writes nothing.
TEST_CASE(
    "walk: the interact opens the door in front, its leaf drawn as it turns, and a no holds it") {
  const DoorWalk open = walk_to_door(false);
  MESSAGE("opened: the walker ended at z " << open.end_z << ", the leaf written on "
                                           << open.moving_ticks << " ticks, " << open.first_moving
                                           << " to " << open.last_moving);
  CHECK(open.interacts == 1);
  CHECK(open.refusals == 0);
  CHECK(open.angle_mdeg == -90000);  // a quarter turn toward +z
  CHECK(open.end_z > 21.0);          // through the doorway
  CHECK(open.stray_writes == 0);
  // 375 millidegrees a tick: 240 ticks from shut to open, every one a write and none after.
  CHECK(open.moving_ticks == 240);
  CHECK(open.first_moving >= 600);
  CHECK(open.last_moving == open.first_moving + 239);
  // At the end it stands where the door's box does: its hinge, a quarter turn about +y.
  CHECK(std::fabs(open.last_rotation.y + 0.70710678f) < 1e-5f);
  CHECK(std::fabs(open.last_rotation.w - 0.70710678f) < 1e-5f);
  CHECK(length(Vec3{relative(open.last_origin, open.hinge)}) < 1e-6f);

  const DoorWalk held = walk_to_door(true);
  MESSAGE("refused: the walker ended at z " << held.end_z);
  CHECK(held.interacts == 0);
  CHECK(held.refusals == 1);
  CHECK(held.angle_mdeg == 0);
  CHECK(held.end_z < 19.8);  // stopped at the shut leaf's face (19.95) less its radius
  CHECK(held.moving_ticks == 0);
  // The same walk again is the same walk.
  CHECK(walk_to_door(false).hash == open.hash);
}
#endif
