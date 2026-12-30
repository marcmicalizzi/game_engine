#pragma once

// **The walk mode** of `engine-view --interactive` (docs/subsystems/apps.md, "Walking"): the camera
// at eye height on a walker that stands on the scene's ground, the look as in flight, W A S D along
// the ground in the look's heading, Shift to sprint and Space to jump.
//
// **Two walkers, one interface.** Where this build carries the physics and scene-collision
// capabilities, the walker is a `physics::CharacterBody` — a capsule with a slope limit, a step
// height, gravity and a jump — on the static bodies `scene_collision::SceneCollision` keeps round
// it: the ground as a heightfield a tile, the ruins' walls and rubble as a compound a tile. Where
// it does not (`ENGINE_WITH_PHYSICS=OFF`, the minimal build), it **follows the ground**: the feet
// on the scene's ground provider's height, a jump an arc over it, and nothing else in the way — the
// summary says which (`walk.collision`: "physics" or "ground-follow").
//
// **Why it is here and not in a module.** The walker turns a camera's yaw into a direction with
// `fly_sin_cos` (fly_camera.h: the C library's sine is not the same function on every compiler), it
// is fed by the fly session's tick, and it is the camera's, as `fly_camera.h` is: a game writes its
// own. The two modules underneath — the character and the collision round it — are the reusable
// half.
//
// **Determinism.** A walk is a function of the session's ticks and events, the header's numbers and
// the scene: the collision ring is updated once a tick from the walker's own feet, not once a frame
// from the camera, so the bodies are made and let go at the same ticks in a session and in its
// replay, and the character meets the same bodies with the same ids (physics.md, "The character").
// A ground the time-lapse moves is the exception: its drawn time is set once a frame from the
// renderer, whose clock a window's display drives.
//
// **The feet are a `WorldPos`** (ADR-0053): the character's own, or the ground-follow's, integrated
// in f64 from a float32 tick (fly_camera.h, "Where the camera is"), so a walk 10,000 km out moves
// as one by the origin does. Until 2026-10-05 they were float32, and 420 km out a 6 mm tick along
// x rounded away.

#include <core/base/types.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/scene_gen/ground_ask.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>

#include <memory>
#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::renderer {
struct SceneData;
struct FrameFlora;
class SceneRenderer;
}  // namespace engine::renderer
namespace engine::scene_collision {
class ProxySource;
}

namespace engine::view {

// **The walk integration's version.** Everything a walk is a function of besides the events, the
// header's numbers and the scene — the heading's arithmetic, the order of the ring, the refresh and
// the step, the ground-follow's jump — is this number. A session header records it, and a replay
// under another is refused rather than walked somewhere else.
//
// **2** (2026-10-05): the feet are f64 and hashed as doubles.
// **3** (2026-11-20, S91): the doors. A mesh prop of a size no prop used gets its body
// `scene_collision::k_walk_prop_build_updates` ticks after it appears (version 2 made it at once),
// a building's declared leaves are kinematic bodies made as their tiles come in (new body ids at
// a ring change), a house's leaf is no longer part of its static proxy, and the interact (E)
// opens the door in front. A version 2 or 1 walk over props or houses would go somewhere else
// under these rules, so both are refused, as every other version is.
// **4** (2026-12-13, W307): the water is measured to what the feet stand over (`WadeFloor`). A
// version 3 walk would wade elsewhere over a mesh, a placement, a prop or a door in a body on a
// terrain, on a scene with no terrain that has water (version 3 did not ask there), and wherever
// the chest's look a quarter metre ahead met a submerged mesh; so version 3 is refused too.
// **6** (2026-12-25, W286): a triangle of a mesh cut to its tiles is one tile's
// (`scene_collision::Config::own_reach_m`). A version 4 walk over such a mesh met a triangle at a
// tile's edge in up to four bodies and meets one no larger than the reach (8 m) in one under this
// rule (a larger one stays in every tile it reaches), so the solver would put its feet up to a
// millimetre elsewhere and its hash would be another; so version 4 is refused, and 5, its held
// twin (below), which is why 5 is no walk version of its own. The cut itself (W272, 2026-12-04)
// had moved the same walks' bits under version 3 without moving the number, as it should have;
// version 4 refuses what was recorded before it.
inline constexpr u32 k_walk_version = 6;
// **A walk that may hold is another version** (W200; scene_collision.md, "The walker held, not the
// frame"): a reader that does not know `hold_s` and `holds` passes over both, steps on the ticks
// the recording held, and ends somewhere else without saying so. So a block with a `hold_s` above 0
// is written under this number, which every reader of `k_walk_version` alone refuses, and a block
// without one stays the bytes it always was. Never equal to a `k_walk_version`, past or to come,
// and always above the one it stands beside: a change that moves that one changes a held walk too,
// so it takes a new number for each, and the case in walk_tests.cpp fails where it took one.
// 5 beside a `k_walk_version` of 4 (2026-12-22); 7 beside a `k_walk_version` of 6 (2026-12-25).
inline constexpr u32 k_walk_version_held = 7;

// The walker's numbers: the session header's `walk` block, read from the `view.walk.*` and
// `walk.collision.*` tunables when a live session starts, so a replay walks with the recording's.
struct WalkParams {
  f32 height = 1.8f;
  f32 radius = 0.3f;
  f32 eye_height = 1.65f;
  f32 speed = 1.5f;           // walking, metres a second
  f32 sprint = 5.0f;          // with the `fast` action held
  f32 max_slope_deg = 40.0f;  // steeper slides and cannot be walked up
  f32 step_height = 0.35f;
  f32 gravity = 9.81f;
  f32 jump_speed = 4.0f;
  // **Crouching** (apps.md, "Crouching"; roadmap P54): the capsule while the `crouch` action is
  // held, its eye, its speed (sprint or not) and the seconds the eye takes between the two heights.
  // The header's `crouch` object; a block without one was recorded before crouching existed,
  // against a map with no `crouch` action, and reads as `crouch_height` 0: a walker that cannot.
  f32 crouch_height = 1.25f;
  f32 crouch_eye_height = 1.1f;
  f32 crouch_speed = 1.0f;
  f32 crouch_time_s = 0.25f;
  // The collision's, when the build carries it (scene_collision.h).
  f32 spacing_m = 1.0f;
  f32 radius_tiles = 1.5f;
  u32 max_tiles = 2;
  f32 mesh_error_m = 0.05f;
  f32 ground_error_m = 0.05f;
  u32 max_refreshes = 2;
  // **A jump waits for its ground** (W239; tileset.md, "A jump waits for its ground"): the most a
  // drop or a game's teleport waits, seconds, for the landing's tiles to be read ahead before it
  // is taken (`FlySession`); 0 takes it at once, as every walk recorded before did. The block's
  // `landing_s`, written only when above 0, so a header without it is the bytes it always was.
  f32 landing_s = 0.0f;
  // **The walker held, not the frame** (W200; scene_collision.md, "The walker held, not the
  // frame"): the most seconds in a row the walker is kept where it stands while a tile its
  // collision ring wants is still being built on a worker (`FlySession`), before the tick builds or
  // waits for it as it always did; 0 never holds. The block's `hold_s`, written only when above 0,
  // and then under `k_walk_version_held`.
  f32 hold_s = 0.0f;
};
WalkParams walk_params_from_tunables();
// The version a walk with these numbers is written under, and the only one it is read under.
constexpr u32 walk_version(const WalkParams& params) noexcept {
  return params.hold_s > 0.0f ? k_walk_version_held : k_walk_version;
}
JsonValue walk_params_to_json(const WalkParams& params);
// False with the reason for a block this engine-view cannot walk with: another walk version, a
// missing or mistyped field.
bool walk_params_from_json(const JsonValue& value, WalkParams& out, std::string* error);

// One tick's intent: the `move` axis (x right, y forward, a stick's tilt or two keys' diagonal),
// the look's yaw it is along, sprint held, jump pressed on this tick.
struct WalkInput {
  Vec2 move{};
  f32 yaw = 0.0f;
  bool sprint = false;
  bool jump = false;
  bool crouch = false;  // held: crouch, and stand again where the standing capsule fits
  // Pressed: the walker's interact (S91; scene_collision.md, "Doors"): the nearest door in front
  // of it within `k_walk_door_reach_m` is asked to go to its other state, at this tick, before the
  // step. A walk recorded before the field never presses it.
  bool interact = false;
};
// Why a tick is held (`Walker::hold_still`): the first of a run waiting for the ring's tiles, one
// that goes on from the tick before, or one waiting for a teleport's ring to be built.
enum class WalkHold : u8 { first, goes_on, landing };
inline constexpr f32 k_walk_door_reach_m = 1.5f;
inline constexpr u32 k_walk_door_toggles = 16;
// A door as the walker's collision holds it (scene_collision.h `DoorBody`), what a game is told:
// its key, its hinge's foot, whether it heads open, its angle and the angle it opens to
// (millidegrees from shut, signed), whether a building declared it, and whether it stands (a
// streamed tile's, drawn at its declared angle: the interact and a game's toggle turn it not).
struct WalkDoor {
  u64 key = 0;
  WorldPos hinge{};
  bool open = false;
  i32 angle_mdeg = 0;
  i32 open_mdeg = 0;
  bool declared = false;
  bool fixed = false;
};

// **The orbit mode's heading** (apps.md, "Third person"; roadmap P14): the movement keys are read
// relative to the camera, and the body turns to the way it walks. `walk_move_heading` is the yaw
// of the direction `move` points (x right, y forward, as `WalkInput::move`) seen from a camera at
// `look_yaw` — W away from the camera, S toward it, A and D across it — wrapped into [-pi, pi], and
// false for no movement, when the heading keeps its last value. `walk_turn_toward` turns `heading`
// toward `target` the short way round by at most `max_step` radians and wraps the result into
// [-pi, pi]: the bounded turn, a fixed step a tick on the tick's state, so it replays bit for bit.
// Both are `+ - * / sqrt` and `fly_atan2` (fly_camera.h), never the C library's trigonometry.
bool walk_move_heading(Vec2 move, f32 look_yaw, f32& out) noexcept;
f32 walk_turn_toward(f32 heading, f32 target, f32 max_step) noexcept;
// `view.walk.turn_rate_deg_s` (180) now: the orbit mode's bounded turn, degrees a second, read
// once when a live session starts into its header's orbit block.
f32 walk_turn_rate_from_tunables();

// The ground as the frames draw it (renderer.md, "The dunes in time-lapse"): the lattice of the
// scene's terrain grid, and a still ground or the pair of fields and the blend the frames draw.
// Set once a frame, before its ticks. Where the frames draw the world's tiles (renderer.md, "The
// ground from the world's tiles"), `tiles` is their source and `lattice` the finest tile level's —
// the world's lattice at that level's spacing, without an edge — and the ground as drawn is read
// from the tiles.
struct DrawnGround {
  scene_gen::Lattice lattice;
  const scene_gen::TileSource* tiles = nullptr;
  bool moving = false;
  f64 time_a = 0.0;
  f64 time_b = 0.0;
  f64 blend = 0.0;
};

// The drawn ground inside one cell of its lattice, as the renderer triangulates a quad: corners
// h[0] (i, j), h[1] (i + 1, j), h[2] (i, j + 1), h[3] (i + 1, j + 1), split by the (i + 1, j)-(i, j
// + 1) diagonal, at fractions (u, v) of the cell. The walker and a live domain's bed both read it
// (water_live.md, "A domain over a scene's own ground"), so the two stand on one surface.
inline f32 drawn_triangle(const f32 h[4], f32 u, f32 v) noexcept {
  if (u + v <= 1.0f) return h[0] + u * (h[1] - h[0]) + v * (h[2] - h[0]);
  return h[3] + (1.0f - u) * (h[2] - h[3]) + (1.0f - v) * (h[1] - h[3]);
}

// **Wading** (docs/subsystems/water.md, "Wading"; roadmap S63): the depth of water at the walker's
// feet scales its speed by a declared curve — full speed to the ankle (0.3 m), halving by the waist
// (1 m), a slow wade to the chest (1.4 m) at a quarter — and **at the chest the water is a wall**:
// a step whose heading leads deeper (the depth a quarter metre ahead along it is greater than at
// the feet) is not taken, so the walker stops there and wades back the way it came. No swimming
// this stage (roadmap S86). The depth comes from whoever owns the water (engine-view asks the water
// capability, `water::depth_at` and `water::depth_over`), as a plain function of a position and of
// what the feet stand on (`WadeFloor`, below), so a walk through water replays bit for bit; a
// walker with no depth function, or at a depth of 0, takes the speeds it always did, to the bit
// (`x * 1.0f` is `x`).
inline constexpr f32 k_wade_ankle_m = 0.3f;
inline constexpr f32 k_wade_waist_m = 1.0f;
inline constexpr f32 k_wade_chest_m = 1.4f;
inline constexpr f32 k_wade_probe_m = 0.25f;  // how far ahead "deeper" is asked
// The curve: 1 to the ankle, falling linearly to 0.5 at the waist and to 0.25 at the chest, and
// 0.25 beyond (where only a step back is taken).
f32 wade_scale(f32 depth) noexcept;
// **What the depth is measured to** (W307; water.md, "Wading"): the first surface of the walker's
// collision straight down from just above the feet (`k_wade_lift_m`). Where that is the ground's
// heightfield, where nothing is met over a terrain, and always for the ground-follow (which stands
// on the terrain's own heights), `terrain`: the depth is the water's own, its level less the
// terrain's surface (`water::depth_at`), the floats every walk before W307 waded. Where it is
// anything else the collision holds (a scene's mesh, a streamed placement, a prop, a door),
// `terrain` is false and `height_m` is that surface's height: the depth is the level less it,
// whatever the terrain under it.
struct WadeFloor {
  bool terrain = true;
  f64 height_m = 0.0;
};
// How far over the feet the downward ray starts: over the backend's 2 cm padding under the feet and
// the drop's own 2 cm, so the surface the feet stand on is met however the capsule rests on it.
inline constexpr f32 k_wade_lift_m = 0.05f;
// The depth of water at a world position over `floor`, metres; 0 where there is none.
using DepthFn = f32 (*)(const void* context, WorldPos at, const WadeFloor& floor) noexcept;

struct WalkStats {
  u64 ticks = 0;         // ticks walked
  f64 distance_m = 0.0;  // horizontal distance walked
  f64 climb_m = 0.0;     // height gained, summed over every tick that gained any
  u32 drops = 0;         // times put on the ground (a switch to walking, or a teleport)
  u32 teleports = 0;     // of which a game's `walker_teleport`
  // The largest distance, at the walker's feet, between the ground it stands on — the collision
  // heightfield, or the provider's height when it follows the ground — and the ground as drawn (the
  // scene's grid, or the finest level of the world's tiles, as the renderer triangulates it, at the
  // drawn time), metres.
  f32 max_ground_error_m = 0.0f;
  u64 hash = 0;  // the walker's own state chain: the character's, or the ground-follow's
  // Wading (`Walker::set_water`): the deepest water the feet stood in, the ticks they stood in any,
  // and the ticks the chest's wall stopped a step.
  f32 max_depth_m = 0.0f;
  u64 wading_ticks = 0;
  u64 stopped_ticks = 0;
  // Crouching (`WalkInput::crouch`): the times the walker crouched, the ticks it walked crouched,
  // and the ticks a release was refused because the standing capsule did not fit (a ceiling).
  u32 crouches = 0;
  u64 crouched_ticks = 0;
  u64 stand_refusals = 0;
};

// **Where a walker's ticks spend wall time** (apps.md, "The frame record's walk"), over the walk:
// the steps, the ground asked for outside the collision (the drawn ground under the feet, the
// ground-follow's height, a game's `ground_height`) and the water's depth, the ring's update and
// the collision's refresh before each step (`ring_ns`, every activation inside it), and the
// collision's activations by stage. Counters only: nothing the walker computes reads them, so a
// replay walks the same whatever they say.
struct WalkTiming {
  u64 steps = 0;
  i64 step_ns = 0;
  i64 max_step_ns = 0;
  u64 ground_queries = 0;
  i64 ground_query_ns = 0;
  i64 max_ground_query_ns = 0;
  u64 water_queries = 0;
  i64 water_ns = 0;
  i64 ring_ns = 0;
  u64 activations = 0;
  i64 activate_ns = 0;
  i64 max_activate_ns = 0;
  i64 ground_sample_ns = 0;
  i64 placement_ns = 0;
  i64 body_ns = 0;
  // The ground built ahead of the ring (scene_collision.h, `prefetch`): activations that found
  // their tile's build finished, waited for it running, or built it themselves.
  u64 prefetched = 0;
  u64 prefetch_waits = 0;
  i64 prefetch_wait_ns = 0;
  u64 prefetch_inline = 0;
  // The most one step and one ground query took since `Walker::take_max_ns` last asked.
  i64 recent_max_step_ns = 0;
  i64 recent_max_query_ns = 0;
  // **The ground read ahead of the walker** (W235; tileset.md, "Reading ahead of a walker"): tiles
  // read from disk on the walker's own thread by its steps and exact queries (`frame_reads`, a
  // fault: zero while the read-ahead keeps up) and by its drops and teleports (`drop_reads`, the
  // jump's, W239); the drawn ground's asks refused because their tiles were not resident
  // (`unread`: the error statistic skips that tick); and the read-ahead threads' tiles read so far
  // and held now, with their payload. `frame_waits` and `frame_wait_ns` are the rest of the fault:
  // tiles the same steps and queries found in flight on a read-ahead thread and waited for, and
  // the time every wait for another's read took (a drop's are `drop_waits`/`drop_wait_ns`). Only
  // steps and `ground_height` are counted; the walker thread's other ground readers (the cast, the
  // supports, the sound's surface, the flying camera's physics prefetch) are in `reader_misses`.
  u64 frame_reads = 0;
  u64 frame_waits = 0;
  u64 frame_wait_ns = 0;
  u64 drop_reads = 0;
  u64 drop_waits = 0;
  u64 drop_wait_ns = 0;
  u64 unread = 0;
  u64 ahead_reads = 0;
  u32 ahead_tiles = 0;
  u64 ahead_bytes = 0;
  // **Whose reads** (W235; tileset.md, "Whose reads are on the frame's thread"): `frame_reads` by
  // who asked (`scene_gen::GroundAsk`: the step, the drawn ground, the ring, an activation's ground
  // and its placements, a game; `none` a read inside them nobody tagged, zero by construction), the
  // ones on the walker's own set (its provider's; the rest are the drawn set's, which the collision
  // reads too) and the ones of a level other than the finest; and of `ahead_tiles`, those held for
  // a game's asks (`walk.ground.asked_mib`).
  u64 frame_asks[scene_gen::k_ground_asks] = {};
  u64 frame_own_reads = 0;
  u64 frame_far_reads = 0;
  u32 ahead_asked = 0;
  // **The jumps that waited for their ground** (W239; `Walker::note_landing`): the drops and
  // teleports taken after a wait, the ticks they waited together, and those taken with their
  // ground not resident (at the bound, or where a replay's recorded tick said so).
  u64 landing_waits = 0;
  u64 landing_ticks = 0;
  u64 landing_unread = 0;
  // **The ticks the walker was held** (W200; `Walker::hold_still`): the runs begun, every held
  // tick, those of them that waited for a teleport's ring, and the waits a live session gave up at
  // the bound, whose tick then built or waited. `steps` counts none of the held ticks.
  u64 hold_runs = 0;
  u64 held_ticks = 0;
  u64 held_landing_ticks = 0;
  u64 holds_expired = 0;
};

// **What a cast met** (`Walker::cast`): `what` 0 nothing, 1 the ground, 2 a piece of the
// placements — a scene instance (`instance`) or a streamed entry's placement (`entry`), `mesh` its
// scene mesh where it has one; `covered` whether the whole cast lay over the tiles the collision
// holds. The indices are `k_no_walk_index` where they name nothing.
inline constexpr u32 k_no_walk_index = 0xFFFFFFFFu;
struct WalkCast {
  bool hit = false;
  WorldPos position{};
  Vec3 normal{0.0f, 1.0f, 0.0f};
  f32 distance = 0.0f;
  u8 what = 0;
  u32 mesh = k_no_walk_index;
  u32 instance = k_no_walk_index;
  u32 entry = k_no_walk_index;
  bool covered = false;
};
// **A support** (`Walker::supports`; scene_collision.h, `Support`): `kind` 1 a perch, 2 a limb, 3
// a top; `part` the limb's motion part or the perch's index.
struct WalkSupport {
  WorldPos position{};
  Vec3 up{0.0f, 1.0f, 0.0f};
  f32 size_m = 0.0f;
  f32 distance = 0.0f;
  u8 kind = 0;
  u32 mesh = k_no_walk_index;
  u32 instance = k_no_walk_index;
  u32 entry = k_no_walk_index;
  u32 part = k_no_walk_index;
  Vec3 along{};       // a limb's axis there, unit; zero for a perch or a top (A45)
  u64 placement = 0;  // the piece's name in the world (`scene_collision::support_placement`)
};
struct WalkSupports {
  u32 count = 0;
  u32 found = 0;
  bool covered = false;
};
// The most supports one `Walker::supports` call returns: its scratch, made once at `start`.
inline constexpr u32 k_max_walk_supports = 256;

// **A game's prop as the walker meets it** (roadmap P45; apps.md, "Props: the objects a game
// places"; scene_collision.h `PropBody`): the prop's id, its scene mesh, where it stands, its turn
// and scale, and the body its scene declared. A body while the walker's collision holds the tile
// it stands in, moved when the prop moves, so the walker stops at a cart a game set down.
struct WalkProp {
  u32 key = 0;
  u32 mesh = 0;
  WorldPos origin{};
  Quat rotation{};
  f32 scale = 1.0f;
  renderer::PropCollider collider{};
};
// What the walker asks for its props, on the tick: a count that moves whenever a prop is placed,
// moved or removed, and, when `out` is given, the live props into it.
using PropsFn = u64 (*)(void* context, Vector<WalkProp>* out);

class Walker {
 public:
  Walker();
  ~Walker();
  Walker(const Walker&) = delete;
  Walker& operator=(const Walker&) = delete;

  // Over `scene`'s terrain, and its placements where the build collides with them, stepping at
  // `tick_hz`. `scene` must outlive the walker. **A scene with no terrain** (W303; apps.md, "A
  // scene with no terrain") is walked on its collision alone where the build has physics and
  // something in it collides, that collision made at the first drop; otherwise `available()` is
  // false and says why, and nothing else here is called. False with `error` only
  // for a collision that cannot be made (a generator the build does not carry). `tiles`: the tile
  // source the renderer draws the world's tiles from, when it does, which the collision's ground is
  // then made of (renderer.md, "The ground from the world's tiles"): what is walked on is what is
  // drawn. It must outlive the walker. `proxies`: the collision's own copy (`CollisionCopy`), which
  // its proxies are cut from once the scene's floats are released; it must outlive the walker.
  bool start(const WalkParams& params, u32 tick_hz, const renderer::SceneData& scene,
             std::string* error, const scene_gen::TileSource* tiles = nullptr,
             const scene_collision::ProxySource* proxies = nullptr);
  bool available() const noexcept;
  // **Whether there is a player to wait for** (apps.md, "--startup-trace"): `available()` over a
  // terrain, but for a drop refused in a declared space until the next that finds ground (W323),
  // and on a scene with no terrain while the walker is put down — from a drop that found ground to
  // a drop refused (W310) — so a session there that only flies is ready as it always was.
  bool player() const noexcept;
  // "physics" or "ground-follow" (or "none" before `start` or with nothing to walk on), and the
  // sentence saying why a walker is not the physical one.
  const char* collision() const noexcept;
  const std::string& why() const noexcept;
  const WalkParams& params() const noexcept;

  // Before a frame's ticks: the ground as that frame draws it.
  void set_drawn(const DrawnGround& drawn) noexcept;
  // **A game's scales on the speeds** (game_runner.h, `walker_set`): the header's `speed` and
  // `sprint` times these, each held to [0, 4], from the next step on. 1 is the header's number to
  // the bit — `x * 1.0f` is `x`, and contraction is off tree-wide (ADR-0035) — so a walk with no
  // game and a walk whose game never set them are the same floats, and every walk recorded before
  // the scales existed replays as it did.
  void set_speed_scale(f32 walk, f32 sprint) noexcept;
  f32 speed_scale() const noexcept;
  f32 sprint_scale() const noexcept;
  // **The water the walker wades in** (above, "Wading"): asked at the feet before every step, and a
  // quarter metre ahead along the heading at the chest, each over the floor found there
  // (`WadeFloor`). `context` must outlive the walker. Null: no water, the walker as it always was.
  void set_water(DepthFn depth, const void* context) noexcept;
  // **A game's props** (`WalkProp`, P45): asked at every tick the walker's collision is updated
  // (a step, a drop, a teleport), after its ring and before the step, so a prop a module set down
  // at a tick stops the walker from the next. `context` must outlive the walker; null: none. A
  // mesh prop of a size no prop used gets its body `scene_collision::k_walk_prop_build_updates`
  // ticks after it appears, except at a drop, a teleport and the first step after either, which
  // take every proxy in reach at once, so the walker is never dropped inside a prop.
  void set_props(PropsFn props, void* context) noexcept;
  // **The doors** (S91; scene_collision.md, "Doors"): a building's declared leaves and none other,
  // made by the walker's collision as their tiles come in and turned on every step before the
  // character moves, held where a leaf would enter it. `DoorAskFn` is a game's door service
  // (game_runner.h, `game_door`): asked when the walker's interact sends door `door` toward `open`,
  // and false refuses (a locked door); null lets every door go. `request_door_toggle` is a game's
  // own toggle (ABI 13 `door_toggle`), applied at the next step before the interact, asking no
  // one; false for a key no door has or past `k_walk_door_toggles` pending. `door` reads door
  // `index` of the collision's, in key order; `door_by_key` one by its key; `door_nearest` the
  // index of the one whose hinge is nearest `point` within `radius` (none: `k_no_walk_index`).
  // `context` must outlive the walker.
  using DoorAskFn = bool (*)(void* context, const WalkDoor& door, bool open);
  void set_door_service(DoorAskFn ask, void* context) noexcept;
  u32 door_count() const noexcept;
  bool door(u32 index, WalkDoor& out) const noexcept;
  bool door_by_key(u64 key, WalkDoor& out) const noexcept;
  u32 door_nearest(WorldPos point, f32 radius) const noexcept;
  bool request_door_toggle(u64 key) noexcept;
  u64 door_interacts() const noexcept;  // the interacts that reached a door and moved it
  u64 door_refusals() const noexcept;   // the ones a game's door service refused
  // **The drawn leaves** (S91; scene_collision.md, "What is drawn swings with what collides"): the
  // scene's leaves (`renderer::SceneData::leaves`) whose door turned since the last call, each its
  // leaf's instance placed at `door_leaf_pose` — what `flush_leaves` hands the renderer's
  // `move_instances` between frames. Both spans are empty after ticks on which no door turned, so a
  // standing door costs a comparison and writes nothing; neither allocates. `leaf_writes` counts
  // the leaves written.
  void leaf_moves(std::span<const u32>& indices,
                  std::span<const renderer::SceneInstance>& placements) noexcept;
  bool flush_leaves(renderer::SceneRenderer& renderer, std::string* error);
  u64 leaf_writes() const noexcept;
  // **A teleport** (game_runner.h, `walker_teleport`): the feet put at `at`'s x and z on the ground
  // under it — the highest surface below, or the ground's height — as a `drop` is, counted as one
  // and as a teleport; the eye returned.
  WorldPos teleport(WorldPos at);
  // The most one step and one ground query took since the last call, nanoseconds, and those
  // maxima started again: a frame record's own (`WalkProbe`).
  void take_max_ns(i64& step, i64& query) noexcept;
  // A switch to walking: the feet on the ground under `camera` — the highest surface below it, or
  // the ground's own height where there is none — and the eye returned. **With no terrain and
  // nothing under it** (W303) the drop is refused: `refused()` says so, the camera is returned as
  // it was and no walker is put down — one an earlier drop put down is taken up, `player()` false
  // (W310); a teleport refused leaves the walker standing where it stood. **From inside a space the
  // scene declares under its terrain** (W323; terrain.md, "Spaces under the ground") the same: the
  // highest surface below the camera, and with none the drop is refused rather than put on the
  // street overhead. The ground-follow, which knows no floor, is refused there always, and does not
  // step onto a place whose surface is inside one.
  WorldPos drop(WorldPos camera);
  bool refused() const noexcept;  // the last drop or teleport found nothing to stand on
  // **Whether a jump's ground is here** (W239; tileset.md, "A jump waits for its ground"): posts
  // the landing round `at` to both sets' read-ahead (slot 3, the larger of `walk.ground.ahead_m`
  // and the collision ring's reach) and answers whether every tile of it is resident now. True at
  // once with the read-ahead off or no authored ground. A question about timing: the session asks
  // it to choose the tick a drop or a teleport lands at and records that tick, so a replay lands
  // where the recording did whatever its own reads do. Reads nothing and changes no answer.
  bool landing_ready(WorldPos at) noexcept;
  // The session's word that a jump was taken after `ticks` of waiting, its ground resident or not:
  // the summary's counters (`WalkTiming::landing_*`).
  void note_landing(u32 ticks, bool resident) noexcept;
  // A jump that will not land (a drop forgotten, a teleport taken as a flight's): its landing's
  // post let go, as a drop lets it go when it lands.
  void forget_landing() noexcept;
  // A tick of flying: the collision tiles round the camera built ahead on the walker's workers
  // (scene_collision.md, "The placements built ahead"), so a switch to walking here finds them
  // ready instead of building them on its tick, and along the camera's velocity since a tick ago
  // (T166, "Ahead of a running walker"). It makes no body and changes no step, so a recorded
  // session replays the same with it.
  void look_ahead(WorldPos camera);
  // **The collision's workers parked, for a test** (T285; tileset.md, "A jump waits for its
  // ground"): `scene_collision::SceneCollision::pause_ahead` and `settle_ahead` on the walker's
  // collision, so a case that parks the sets' read-ahead threads while a frame's ticks run parks
  // the builds ahead with them. Nothing where the walker has no collision or no workers; nothing
  // but a test calls them.
  void pause_collision_ahead(bool paused);
  void settle_collision_ahead();
  // **The walker held, not the frame** (W200; scene_collision.md, "The walker held, not the
  // frame"). `step_ready`: whether the collision ring's tiles round the feet are made or their
  // builds ahead finished (`SceneCollision::ring_ready`), so a step now neither builds a tile nor
  // waits for one; true at once with no collision or nothing built ahead. A question about timing,
  // like `landing_ready`: the session asks it to choose the ticks it holds, and records them.
  bool step_ready();
  // One tick not walked, the eye returned: the feet, the speed of a fall, the stance, the eye's
  // height, the doors, the props and the walk's hash stay what the last step left, and a game's
  // door toggles wait for the next one. The tiles round the feet go on being built, as for a walker
  // standing still, except while a teleport waits (`WalkHold::landing`), when they are its target's
  // (`ring_ahead`).
  WorldPos hold_still(WalkHold why);
  // A jump's collision built ahead round `at`, as `look_ahead` builds a flying camera's, and
  // whether its ring is ready there. On a scene with no terrain the collision is made here when the
  // jump is the first (W303), as the drop would have made it. True with nothing to build ahead.
  bool ring_ahead(WorldPos at);
  // The session's word that a wait reached its bound with a tile not built (`holds_expired`).
  void note_hold_expired() noexcept;
  // One tick of walking; the eye.
  WorldPos step(const WalkInput& input);
  // The feet plus `eye_height()`.
  WorldPos eye() const noexcept;
  WorldPos feet() const noexcept;
  // **The stance** (apps.md, "Crouching"): whether the walker is crouched after the last step (the
  // character's capsule, or the ground-follow's held key), and the eye's height over the feet now,
  // which eases from the standing eye to the crouched one over `crouch_time_s` — a fixed step a
  // tick on the tick's state, so a replay eases the same — and `crouch_amount()`, how far along
  // that is, 0 standing to 1 crouched: what the body's crouch layer bends to. Read only.
  bool crouched() const noexcept;
  f32 eye_height() const noexcept;
  f32 crouch_amount() const noexcept;
  // Whether the feet stand on something after the last step: the character's `OnGround`, or the
  // ground-follow's not being in a jump. False before the first drop. Read only: a game asks it
  // (game_runner.h), and nothing the walker computes depends on it being asked.
  bool on_ground() const noexcept;
  // **Whether the ground under the feet is ready** (apps.md, "--startup-trace"): placed, and, for
  // the physical walker, a collision tile held under the feet (`SceneCollision::ground_under`
  // answers there, or, inside a declared space, where the ground overhead is not the feet's, a tile
  // covers them: W323); the ground-follow stands on the provider's heights, ready once placed. Read
  // only, like `on_ground`.
  bool ground_ready() const noexcept;
  // **The ground's height at (x, z)** (game_runner.h `ground_height`, module_abi.h ABI 5): the
  // provider's height at the nearest millimetre, the function the ground-follow stands on — at the
  // terrain's own time on still ground, the drawn pair blended as the frame draws it on moving
  // ground. False without a ground (no terrain). Asking changes nothing the walker computes.
  bool ground_height(f64 x, f64 z, f64& out);
  // **The third-person boom's cast** (apps.md, "Third person"; roadmap P14): a sphere of the radius
  // `view.camera.boom_radius_m` had when `start` ran, swept from `from` along `direction` (a unit
  // vector) for `length` metres against the static bodies the walker stands among — the ground's
  // heightfields, the placements' proxies, the scene's own meshes — and the distance its centre
  // travels before it touches one into `out`: `length` where it touches none, 0 where it starts in
  // one. False, `out` left alone, where there is no collision world to cast in (the ground-follow,
  // or before `start`). Drawn only: it reads the world at its state now and changes nothing a step
  // computes, so a session and its replay walk the same whether it is asked or not.
  bool cast_boom(WorldPos from, Vec3 direction, f32 length, f32& out) const noexcept;

  // ---- what a game module can ask the world (A43; apps.md, "What a module can ask the world")
  // ----
  // **A ray** (`radius` 0) **or a sphere** from `origin` along `direction` (unit) for `length`
  // metres against the static bodies the walker stands among, the same bodies `cast_boom` sweeps:
  // what it met into `out`. False where there is no collision world (the ground-follow, a build
  // without physics, before `start`). Read only, like `cast_boom`: a session and its replay walk
  // the same whether a module asks or not.
  bool cast(WorldPos origin, Vec3 direction, f32 length, f32 radius, WalkCast& out) const noexcept;
  // **The collision's ground at (x, z)** (S114, the ears' shelter): the height of the heightfield
  // the casts meet as `WalkCast::what` 1 (`SceneCollision::ground_height`), false where no tile the
  // collision holds covers the point, over a hole, and with no collision world. A place, not a
  // point: over a declared space it is still the ground's surface (W323). Read only, like `cast`;
  // unlike `ground_height` it asks no provider and counts no query.
  bool collision_ground(f64 x, f64 z, f64& out) const noexcept;
  // **The supports within `radius` of `at`** over the tiles the collision holds
  // (scene_collision.h, `supports_near`), at most `out.size()` of them and at most
  // `k_max_walk_supports`, nearest first. False where `cast` is.
  bool supports(WorldPos at, f32 radius, f32 min_size, std::span<WalkSupport> out,
                WalkSupports& answer) const noexcept;

  const WalkStats& stats() const noexcept;
  // The walk's wall time so far, by where it went (`WalkTiming`).
  WalkTiming timing() const noexcept;
  // The ground the walker follows and stands the placements on; null before `start` or without a
  // terrain.
  const scene_gen::GroundProvider* ground() const noexcept;
  // The summary's block (apps.md, "Walking"): the collision and its counts beside the stats.
  JsonValue summary_json() const;

 private:
  WorldPos drop_at(WorldPos at, bool stay);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// **The walker's capsule, handed to a frame** (renderer.md, "The flora stage"): while `walking`,
// the feet and the header's radius and height go into the frame's `flora` block, where the
// renderer bends aside the fronds, leaves and twigs the capsule reaches; otherwise the block says
// no walker. A frame's walker is the last tick's feet, so a replay hands every frame the capsule
// its recording did, and the trees' poses follow it bit for bit.
void set_frame_walker(const Walker& walker, bool walking, renderer::FrameFlora& out) noexcept;

// **A frame record's walk** (FrameRecord's `walk`, apps.md, "The frame record's walk"): the walk's
// counters, the frame thread's share of an authored ground's reader and every thread's, taken
// before a frame's ticks and after them, so a record says where a stalled frame's wall time went.
// Reads counters only; the walk is the same with or without one.
class WalkProbe {
 public:
  // `drawn`: the renderer's tile source, whose reader the terrain's workers share (null: none).
  void start(Walker& walker, const scene_gen::TileSource* drawn) noexcept;
  // Before the frame's ticks; `terrain_stage` is the terrain's re-centre then.
  void begin(u32 terrain_stage) noexcept;
  // After them: the frame's numbers.
  scene::FrameWalk end() noexcept;

 private:
  struct Reader {
    u64 locks = 0, wait_ns = 0, max_wait_ns = 0, hold_ns = 0, hits = 0, misses = 0, io_bytes = 0,
        io_ns = 0, load_waits = 0;
  };
  Reader thread_reader() const noexcept;
  Reader all_readers() const noexcept;
  Walker* walker_ = nullptr;
  const void* sets_[2] = {nullptr, nullptr};
  i64 started_ns_ = 0;
  i64 ticks_ns_ = 0;
  u32 stage_ = 0;
  WalkTiming timing_;
  Reader thread_;
  Reader all_;
};

// **The collision's own copy** (T138; scene_collision.md, "The collision's own copy"): what a
// walker's and `--collision-draw`'s proxies are cut from once the scene's float geometry is gone.
// Empty in a build without the walker's collision. It must outlive the walker and the draw.
class CollisionCopy {
 public:
  CollisionCopy();
  ~CollisionCopy();
  const scene_collision::ProxySource* get() const noexcept;

 private:
  friend void copy_collision_geometry(const renderer::SceneData&, const WalkParams*, bool,
                                      CollisionCopy&);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};
// Before anything gives the scene's floats back (`attach_page_source`, `release_host_geometry`):
// the copy, at the smaller of the walk's `mesh_error_m` (`walk`, null with no walker) and the
// draw's tunable (`collision_draw`), or nothing when neither will cut a proxy.
void copy_collision_geometry(const renderer::SceneData& scene, const WalkParams* walk,
                             bool collision_draw, CollisionCopy& out);
// **The scene's host geometry once every `GpuScene::create` of the run is done** (T129, T138;
// renderer.md, "The scene's host copy after the upload"): what nothing reads again is given back
// (`renderer::release_uploaded_streams` with `HostReaders::none`), the float positions, triangles
// and source indices included, walk or not: the collision cuts from its copy. Returns the bytes.
u64 release_host_geometry(renderer::SceneData& scene);

}  // namespace engine::view
