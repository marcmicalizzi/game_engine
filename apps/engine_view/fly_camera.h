#pragma once

// **The interactive camera**: a fly camera driven by `input::InputState` at a fixed tick, and the
// session header that makes a recording of it replayable bit for bit (docs/subsystems/apps.md,
// "`--interactive`: a camera somebody flies").
//
// **Why a fixed tick and not the frame's dt.** A camera integrated over wall-clock frame times is
// a function of how long each frame happened to take, so the same keystrokes flown twice go to
// two different places — a replay could only ever be approximately where the session was, and a
// benchmark of a replay would be measuring a different path from the one that was flown. At a
// fixed tick the camera is a function of the tick sequence alone: every tick is the same `dt`,
// every event is stamped with the tick it is fed at, and the frames only *sample* the state at
// tick boundaries. So a session and its replay run the same ticks with the same events and land on
// the same floats, whatever either one's frame times were — which is the whole replay guarantee.
//
// **Why this is not in `systems/renderer` or `foundation/input`.** The camera is a consumer of
// input and a producer of a `renderer::Camera`, and neither module may depend on the other's
// half; the one place they meet is the host that owns both, which is this app — the same reason
// `anim_lod.h` lives beside `main.cpp`. A game writes exactly this: a map, an `InputState`, a
// fixed tick, and a state it integrates.
//
// **Where the camera is: a `WorldPos`, in f64** (ADR-0053; apps.md, "Far from the origin"). The
// look, the speeds and a tick's displacement are float32 as they always were — a tick moves a few
// centimetres at most, and a float holds that to a fraction of a micrometre — and the displacement
// is added to the position in f64. Until 2026-10-05 the position was a float32 too: 420 km out it
// stepped by 3.1 cm, so a walk along x at 1.5 m/s, a 6 mm tick, rounded back to where it was and
// did not move at all, and a sprint 22 degrees off +z went straight along +z at 3.75 m/s
// (docs/experiments/far-from-origin-2026-10-04.md). In f64 the same tick lands within 2 nm of
// where it should anywhere out to 10,000 km, and the camera goes to the renderer as it is.
//
// **Determinism across machines.** The integration is `+ - * /` and `sqrt` on `f32` and `f64`,
// which IEEE fixes and the tree's `-ffp-contract=off` keeps unfused (ADR-0035), plus sine and
// cosine — which the C library does *not* fix: MSVC's CRT and glibc disagree in the last bit for
// some arguments. So the trigonometry here is `fly_sin_cos`, a polynomial in `f64` that every
// compiler evaluates to the same bits, and the committed trajectory of
// `content/input-logs/sessions/` is the same on Windows, on both Linux compilers and at both CPU
// baselines. The C library appears exactly once, turning the start camera into a yaw and a pitch,
// and its answer is written into the session header so a replay reads the numbers instead of
// recomputing them.
//
// **Sign conventions** are the camera paths' (`engine.scene.CameraKey.rotation`: -z forward, +y
// up): yaw is a turn about +y, counter-clockwise seen from above, and pitch a turn about the
// camera's right axis, up positive, so the orientation is `quat(+y, yaw) * quat(+x, pitch)` and
// a recorded session's camera at any tick can be written as a camera path key without a sign
// flipping. Forward at zero is -z and right is +x, the same `forward` `--fly` and every
// `CameraPath` look along.

#include "walk.h"
#include "wind_controls.h"

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/time/time.h>
#include <foundation/input/input.h>
#include <systems/renderer/view_set.h>

#include <span>
#include <string>

namespace engine::view {

// **The integration's version.** Everything a trajectory is a function of besides the events and
// the header's numbers — `fly_tick`'s arithmetic and its order, `fly_sin_cos`, the clamp, the
// wrap, what `frame_index` means — is this number. A session log records the version it was flown
// with, and a replay under another is refused rather than misread: it would fly somewhere else
// and say nothing. Bump it with any such change, and regenerate the committed fixture's
// trajectory (`tests/fly_tests.cpp` writes the new one beside its failure).
//
// **2** (2026-10-05, ADR-0053): the position is a `WorldPos` integrated in f64 and hashed as three
// doubles, and the session and the trajectory write it as JSON doubles. A **version 1** session —
// float32 positions, every session recorded before — is not refused: it is read (its numbers are
// the same JSON numbers, its floats exact in a double) and flown under version 2: by the origin it
// lands within the float32 roundings version 1 made (the committed two-second synthetic session
// ends 31 um from where version 1 ended it), far out it goes where version 1 lost whole ticks, and
// its trajectory hash is not the recording's, which the summary says (`k_fly_version_f32`;
// apps.md, "The session format"). Any other version is refused.
inline constexpr u32 k_fly_version = 2;
// The last version whose positions were float32: still read, flown as `k_fly_version`.
inline constexpr u32 k_fly_version_f32 = 1;
inline constexpr const char* k_session_format = "engine.view.session";
inline constexpr const char* k_trajectory_format = "engine.view.trajectory";

// The frame rate the renderer's clock is read at: `FrameDesc::frame_index` drives the light orbit
// and the deformation phase at a nominal 60 Hz, so an interactive frame passes the *tick* as a
// frame index at that rate and the lights move with simulated time rather than with frame count.
inline constexpr u32 k_frame_index_hz = 60;

// What the integration is told. Every field is written into the session header and read back
// from it on replay, so a replay flies with the recording's numbers whatever the tunables say now.
struct FlyParams {
  u32 tick_hz = 240;
  f32 speed = 1.0f;      // metres per second, resolved (the `0 = scene` default is gone here)
  f32 fast = 4.0f;       // multiplies speed while `fast` is held
  f32 slow = 0.25f;      // multiplies speed while `slow` is held
  f32 look = 0.0022f;    // radians per pixel of pointer motion
  f32 turn_rate = 2.5f;  // radians per second at full stick
  f32 pitch_limit = 1.553343f;  // radians(89): short of the pole, where yaw stops meaning anything
};

// The camera between ticks. `yaw` is kept in [-pi, pi] and `pitch` in [-limit, limit]; `position`
// is the eye in the world, f64 (see the file comment).
//
// **`look_yaw`, the orbit mode's camera** (P14; apps.md "Third person"): in a session whose header
// says `orbit`, while it walks, `yaw` is the walker's heading — the way the body faces and turns
// toward — and `look_yaw` the camera's own, which the mouse turns round the body
// (`FlySession::view_state` puts it back in `yaw` for a drawn camera). Everywhere else the two are
// the same number. It is not in `hash_fly_state` or `state_json`: an orbit session adds it to its
// chain itself, so every other session hashes and writes what it always did.
struct FlyState {
  WorldPos position{};
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
  f32 look_yaw = 0.0f;
};

// **The viewer's controls** beside the camera's (docs/subsystems/apps.md): buttons the session
// counts presses of for its host and never flies with — the time-lapse's two rates, `[` and `]`
// for the sun's day and `,` and `.` for the dunes (time_controls.h). They move nothing the
// trajectory hashes, so they are not the integration's and `k_fly_version` does not change with
// them. A map without them — the first revision, which every session recorded before 2026-09-27
// carries — is still a map the camera flies with; the keys then do nothing. The last three are a
// sky's exposure (renderer.md, "Exposure"; revision 4): `-` half a stop darker, `=` half a stop
// brighter, `0` holds the exposure where it is or gives it back to the sky's rule.
enum class ViewControl : u8 {
  sun_slower,
  sun_faster,
  dunes_slower,
  dunes_faster,
  exposure_darker,
  exposure_brighter,
  exposure_hold,
  // Revision 8 (W151; wind_controls.h): the mean wind a Beaufort force down and up.
  wind_weaker,
  wind_stronger
};
inline constexpr u32 k_view_controls = 9;
// The time-lapse's four, the ones revision 2 of the map binds.
inline constexpr u32 k_rate_controls = 4;
// The exposure's three follow them, revision 4's: controls [4, 7).
inline constexpr u32 k_exposure_controls_end = 7;
inline constexpr bool wind_control(ViewControl control) noexcept {
  return control == ViewControl::wind_weaker || control == ViewControl::wind_stronger;
}
// "sun_slower", "sun_faster", "dunes_slower", "dunes_faster", "exposure_darker",
// "exposure_brighter", "exposure_hold", "wind_weaker", "wind_stronger": the actions' names in a
// map.
const char* view_control_name(ViewControl control) noexcept;

// The actions the camera reads, by id in one map. The map is data (`default_fly_map`, a file under
// content/input-maps/, or a player's rebind); these are the names it has to carry, and the
// viewer's controls, which it may.
struct FlyActions {
  input::ActionId move = input::k_invalid_action;  // Axis2: x right, y forward
  input::ActionId lift = input::k_invalid_action;  // Axis: up positive, along world +y
  input::ActionId look = input::k_invalid_action;  // Axis2, read as a delta: pixels, y up
  input::ActionId turn = input::k_invalid_action;  // Axis2, read as a rate: a stick, y up
  input::ActionId fast = input::k_invalid_action;  // Button
  input::ActionId slow = input::k_invalid_action;  // Button
  // Button: Escape. With the pointer held it gives it back; with the pointer already free it ends
  // the session (the host decides which: apps.md, "--interactive"). The name is the map's since
  // 2026-09-24, when the same key took the pointer as well, and stays so recordings replay.
  input::ActionId capture = input::k_invalid_action;
  input::ActionId marker = input::k_invalid_action;  // Button: remember this tick's camera
  // Buttons, by `ViewControl`; `k_invalid_action` where the map has none.
  input::ActionId controls[k_view_controls] = {
      input::k_invalid_action, input::k_invalid_action, input::k_invalid_action,
      input::k_invalid_action, input::k_invalid_action, input::k_invalid_action,
      input::k_invalid_action, input::k_invalid_action, input::k_invalid_action};
  // Button, the eighth revision's (W151): held, a forced gust rises and stands (wind_controls.h).
  input::ActionId gust = input::k_invalid_action;
  // Buttons, the walk mode's (walk.h); `k_invalid_action` where the map has none, and then the
  // session only flies. `walk` switches between flying and walking; `jump` jumps while walking.
  input::ActionId walk = input::k_invalid_action;
  input::ActionId jump = input::k_invalid_action;
  // Button, the sixth revision's (P53): while the session walks, a press switches the drawn camera
  // between first person and third person. `k_invalid_action` in a map of an earlier revision,
  // where the key presses nothing.
  input::ActionId camera = input::k_invalid_action;
  // Button, the seventh revision's (P54): held while the session walks, the walker crouches
  // (walk.h, `WalkInput::crouch`). `k_invalid_action` in an earlier revision's map.
  input::ActionId crouch = input::k_invalid_action;
  // Button, the game actions' `interact` (S91): pressed while the session walks, the walker asks
  // the nearest door in front of it to go to its other state (walk.h, `WalkInput::interact`). A map
  // without it presses nothing; the game module reads the same press as it always did.
  input::ActionId interact = input::k_invalid_action;
};

// **The map's revisions.** 1 is the eight actions the camera reads (2026-09-24); 2 appends the
// four viewer controls (2026-09-27); 3 appends the walk mode's two, `walk` (F) and `jump` (Space,
// the pad's South) (2026-09-28); 4 appends a sky's three exposure keys, `-`, `=` and `0`
// (2026-09-30); 5 appends the six game actions a `--game` module may read, `interact` (E, the
// pad's West), `use` (Q) and `game_1`..`game_4` (1 to 4) (2026-10-16), which the camera itself
// never reads; 6 appends `camera` (V, the pad's East), first person or third person while walking
// (2026-11-02, P53); 7 appends `crouch` (C and Left Ctrl, the pad's right stick click), held to
// crouch while walking (2026-11-17, P54); 8 appends the wind's three, `wind_weaker` (`;`),
// `wind_stronger` (`'`) and `gust` (G, held) (2026-11-20, W151). A revision appends and never
// reorders, and a log names
// the hash of the map it was recorded against, so a log recorded against an earlier revision is
// replayed with that revision (`default_fly_map_for`) rather than refused as a rebind: under it
// every key means what it meant when the session was flown, and a key a later revision binds — a
// `.` pressed before it meant anything, an F pressed before it walked — does nothing, as it did
// then.
inline constexpr u32 k_fly_map_revision = 8;
// The bindings engine-view ships (content/input-maps/engine-view.json is the latest revision, byte
// for byte, and a test holds the two together): WASD to move, E/Space up and Q/Ctrl down, pointer
// motion to look while the window holds the pointer, Shift fast, Alt slow, Escape to give back the
// pointer (or, with it given back, to end the session), M to drop a marker, `[` `]` the sun's day
// slower and faster and `,` `.` the dunes', F to walk or fly and Space to jump while walking, `-`
// `=` a sky's exposure darker and brighter and `0` to hold it, E to interact and Q to use while
// walking, 1 to 4 a game's own four, V first person or third person while walking and C or Ctrl
// held to crouch while walking, `;` and `'` the wind a Beaufort force down and up and G held for a
// gust; and on a gamepad the left stick to move, the triggers up and down,
// the right stick to turn, the stick clicks fast and slow (the right one crouching while walking),
// Back as Escape, North to mark, South to jump, West to interact and East to switch the camera.
// `revision` 1 is the map without the four time-lapse keys, 2 the map without the walk mode's, 3
// without the exposure's, 4 without the game actions, 5 without `camera`, 6 without `crouch`, 7
// without the wind's.
input::ActionMap default_fly_map(u32 revision = k_fly_map_revision);
// The shipped map, of whichever revision hashes to `hash`, into `out`: false when none does (a
// player's own map, which only `--input-map` can supply).
bool default_fly_map_for(u64 hash, input::ActionMap& out);
// Every camera action above by name and kind, and the viewer's controls where the map has them.
// False, naming the first camera action missing or any action of the wrong kind.
bool resolve_fly_actions(const input::ActionMap& map, FlyActions& out, std::string* error);

// Both are `core/math/portable_trig.h`'s `portable_sin_cos` and `portable_atan2` since 2026-11-19
// (moved there unchanged; these names forward), described as they were:
//
// sin and cos of `angle` from arithmetic alone (see the file comment): a Taylor polynomial in f64
// on [-pi/2, pi/2] after reduction by whole turns and by pi - x, good to about 1e-13 before the
// round to f32. Not a general replacement for the C library — slower, and meant for angles within
// a few turns of zero — but the same bits on every compiler and platform the tree builds for.
void fly_sin_cos(f32 angle, f32& sin_out, f32& cos_out) noexcept;
// atan2(y, x) the same way (P14's orbit mode): in [-pi, pi], from `+ - * / sqrt` in f64 — two
// half-angle reductions and a Taylor series good to about 1e-16 — so a stick's heading is the same
// bits on every compiler. 0 for (0, 0).
f32 fly_atan2(f32 y, f32 x) noexcept;

// Where the camera looks, and its right, from the state's yaw and pitch through `fly_sin_cos`.
Vec3 fly_forward(const FlyState& state) noexcept;
Vec3 fly_right(const FlyState& state) noexcept;

// One tick of the camera, from the tick's input: look and turn first, then move along the new
// orientation — forward and right in the look direction (pitch included, so W flies where the
// camera points), lift along world up — at `speed` times `fast` and/or `slow`, over one tick's
// `dt = 1 / tick_hz`. A diagonal of two keys is normalized; a stick's is already in its disc. The
// tick's displacement is float32 and is added to the position in f64.
void fly_tick(FlyState& state, const input::InputState& input, const FlyActions& actions,
              const FlyParams& params) noexcept;
// The look alone — the first half of `fly_tick`, the same arithmetic in the same order: what a
// walking tick turns the camera by before the walker moves it (walk.h).
void fly_look(FlyState& state, const input::InputState& input, const FlyActions& actions,
              const FlyParams& params) noexcept;

// The camera the renderer draws from: the state's position as it is (a `WorldPos`, which is what
// `renderer::Camera` holds), a target 100 m along forward added in f64 (the camera paths' reach for
// an orientation key), and the header's field of view and near plane.
renderer::Camera fly_view(const FlyState& state, f32 fov_y, f32 znear) noexcept;

// **The third-person boom** (P53; apps.md "The player's body"): how far behind the walker's eye the
// drawn camera stands, along the look, and how far above it. `view.camera.boom_m` (2.5) and
// `view.camera.boom_height_m` (0.4); drawn-only, so not part of a recording.
//
// **The boom pulls in** (P14, 2026-11-03): under `view.camera.collision=pull` (the default) a
// sphere of `view.camera.boom_radius_m` (0.25: the near plane, 0.1, and a margin, so the near plane
// never cuts what the camera stands against) is swept from the walker's eye back along the look
// against the static collision the walker stands among (`Walker::cast_boom`), and the boom is as
// long as the sphere travels before it touches something, never under `view.camera.boom_min_m`
// (0.3); the height is added after, at the end of the shortened boom. `off` keeps P53's boom, which
// the ground and the trees may cut through. All four are drawn-only, so not part of a recording.
struct FlyBoom {
  f32 back_m = 2.5f;
  f32 up_m = 0.4f;
  f32 radius_m = 0.25f;
  f32 min_m = 0.3f;
  bool pull = true;
};
// The tunables, read now (the caller reads them once, outside the frame loop).
FlyBoom fly_boom_from_tunables() noexcept;
// **The boom's length against the scene**: `boom.back_m`, or under `pull` and with a walker that
// has a collision world, the free length `Walker::cast_boom` finds from `drawn`'s position back
// along its look, held to at least `min_m` (or `back_m`, when that is shorter).
f32 fly_boom_length(const FlyState& drawn, const FlyBoom& boom, const Walker* walker) noexcept;
// The camera on the boom: `drawn`'s position moved back along its look by `back_m` and up (world
// +y) by `up_m`, with the look's own orientation. The caller that pulls the boom in puts
// `fly_boom_length`'s answer in `back_m` first.
renderer::Camera fly_boom_view(const FlyState& drawn, const FlyBoom& boom, f32 fov_y,
                               f32 znear) noexcept;

// **The camera between two ticks**, `t` of the way from `from` to `to` (0 is `from`, 1 is `to`):
// the position on the segment between them (in f64), the pitch between theirs, and the yaw the
// short way round, wrapped back into [-pi, pi]. It is what a *live* frame draws — see
// `FlySession::camera_at` — and never what a tick integrates from: the trajectory, its hash and
// every replay are the ticks' alone.
FlyState fly_interpolate(const FlyState& from, const FlyState& to, f32 t) noexcept;
// A start state from any camera. This is where the C library is used, once: its answer goes into
// the session header and a replay reads it back rather than calling this again.
FlyState fly_state_from_camera(const renderer::Camera& camera) noexcept;

// ---- the session header ----------------------------------------------------------------------

// A recorded jump that never landed (W239, `SessionHeader::landings`).
inline constexpr u32 k_landing_never = 0xFFFF'FFFFu;
// **A run of held ticks** (W200, `SessionHeader::holds`): the walker was not stepped on `ticks`
// ticks from `tick` on.
struct HoldRun {
  u64 tick = 0;
  u32 ticks = 0;
};
// The runs a live session has room for, made at its start so a tick that records one allocates
// nothing. A full list holds no more: what is not recorded could not be replayed. The ring takes
// in tiles at an edge every 16 m walked, so this is 65 km of a walk held at every one.
inline constexpr u32 k_hold_runs = 4096;

// The `session` block of a recorded `input::InputLog` (foundation/input/input_log.h): everything
// a replay needs besides the events and the map, whose hash the log's own header carries.
struct SessionHeader {
  // The integration the session was recorded with: `k_fly_version`, or `k_fly_version_f32` for a
  // session recorded before positions were f64, which is flown as `k_fly_version` all the same.
  u32 version = k_fly_version;
  std::string recorded_by = "engine-view";
  std::string engine_commit = "unknown";  // the build stamp of the binary that recorded it
  bool engine_dirty = false;
  // What was drawn: the command line's --scene or --mesh, the procedural scene an absent one
  // builds and its grid, and --grid-instances. A replay that names none draws this.
  std::string scene;
  std::string mesh;
  std::string procedural;
  u32 grid = 257;
  u32 grid_instances = 0;
  FlyState start;
  f32 fov_y = 0.9599310886f;
  f32 znear = 0.1f;
  FlyParams params;
  // How many ticks the session ran: a replay runs exactly these, so a camera still moving when
  // the recording stopped stops at the same place. A session its game's `end_run` ended holds the
  // tick that asked (W442, `run_until`); one that stayed on the result panel holds the panel's
  // ticks too, which its replay does not run (W443).
  u64 ticks = 0;
  // The walk mode (walk.h): whether the session started walking (`--walk`), and the walker's
  // numbers, written as the header's `walk` block when `has_walk` (every live session since
  // 2026-09-28). A header written before the walk mode existed has no `walk` block and reads as a
  // session that starts flying with the defaults; its map has no `walk` action, so it never walks
  // — and a header made without one writes none, so the committed fixtures stay their bytes.
  bool has_walk = false;
  bool walking = false;
  WalkParams walk;
  // **The ticks each jump waited for its ground** (W239; tileset.md, "A jump waits for its
  // ground"): a session whose walk block has a `landing_s` lands a drop or a game's teleport once
  // its ground is resident, which is a matter of timing, so a live session records how many ticks
  // each jump waited, in order, as the walk block's `landings`, and a replay of it lands each jump
  // after exactly those ticks whatever its own reads do. A jump the session forgot (a drop
  // cancelled by a second `walk`, a teleport taken as a flight's) is `k_landing_never`; one still
  // waiting at the recording's end has no entry, and a replay holds either to the bound, which the
  // recording's forget or end came before. `has_landings` false (a header written by hand, or
  // before the field): a replay decides as a live session does.
  bool has_landings = false;
  Vector<u32> landings;
  // **The ticks the walker was held** (W200; scene_collision.md, "The walker held, not the frame"):
  // a session whose walk block has a `hold_s` keeps the walker where it stands on a tick whose
  // collision ring wants a tile no worker has finished, which is a matter of timing, so a live
  // session records the runs of held ticks, in order, as the walk block's `holds` (`[tick, ticks]`
  // each), and a replay holds on exactly those ticks and no others, whatever its own builds do. The
  // landings above cannot say it: they are one number a jump, counted from its press, and a hold
  // falls on a tick of a walk with nothing pressed. A tick held because a teleport waits is in no
  // run (its landing's entry says it). `has_holds` false (a header written by hand, or before the
  // field): a replay decides as a live session does.
  bool has_holds = false;
  Vector<HoldRun> holds;
  // **The game module** a `--game` session ran (game_runner.h; apps.md, "The game contract"),
  // written as the header's `game` block when `has_game`: the module's name and the build it
  // started with. A module's calls can move the walker (`walker_set`, `walker_teleport`), so a
  // replay of such a recording is the same walk only with the same module: engine-view refuses a
  // replay without
  // `--game`, or with a module of another name (main.cpp). A header without the block — every
  // recording before 2026-10-17, and every session with no game — replays as it always did.
  bool has_game = false;
  std::string game_module;
  u32 game_build = 0;
  // **What the session restored before its first tick** (2026-10-18, roadmap P47): the
  // `--game-state` file's object as the runner read it — the module's state, its props, the
  // walker's pose and scales and the clock — written as the game block's `restored`, null when the
  // session started fresh. A replay of the recording restores from here and never from a state
  // file, which the live session overwrote at its end: so a replay from a restored state is a
  // replay.
  JsonValue game_restored;
  // **What the module was told of the frame accumulation at the session's start** (2026-12-25, ABI
  // 15, roadmap R496; game_accumulation.h): `{set, movable, reason}`, the game block's
  // `accumulation`. A replay draws native whatever it says and tells its module the same, so the
  // module's course is the recorded one. Null, and absent: a recording before it.
  JsonValue game_accumulation;
  // **The tick the module's first `game_tick` waited for** (2026-10-25, ABI 7, roadmap W79): a
  // module that asked for a later hand-over (`game_ready_milestone`) was held until its milestone,
  // and a replay holds it until this tick instead of its own milestones. 0, and absent: no hold.
  u64 game_release_tick = 0;
  // **The clocks the session ran on** (2026-10-20, roadmap R88; renderer/clocks.h), written as the
  // header's `clock` block when `has_clock` (every live session since): the day's rate (the sun
  // rate, `day_length_s` beside it for a reader), the world's rate and the dunes' time-lapse rate a
  // world second, and the `--time-of-day` hour when one was given (negative: none). A replay runs
  // on these unless its command line names its own, so it presses the keys from where the
  // recording did and draws every pose it drew. A header without the block replays at the flags'
  // rates, as every recording before it did, and a header made without one writes none, so the
  // committed fixtures stay their bytes.
  bool has_clock = false;
  f64 sun_rate = 0.0;
  f64 world_rate = 1.0;
  f64 time_rate = 0.0;
  f64 time_of_day_h = -1.0;
  // **The camera's mode** (P14, 2026-11-03; apps.md "Third person"): `follow` — the body faces the
  // look's yaw, every session before it — or `orbit`, where the mouse turns the camera round the
  // body, the movement keys go relative to the camera and the body turns to the way it walks at
  // `turn_rate_deg_s`. It changes what is simulated, so it is recorded: the header's `orbit` block
  // `{"turn_rate_deg_s"}`, written only for an orbit session, so a follow header is the bytes it
  // always was and a header without the block reads as `follow`.
  bool orbit = false;
  f32 turn_rate_deg_s = 180.0f;
  // **The wind the session started with** (W151, 2026-11-20; wind_controls.h), written as the
  // header's `wind` block when `has_wind` (every live session since): the scene's roughness the
  // gusts are taken at, and the base its first wind key stepped from (`wind_start`: the hand
  // tunable's mean, or a fixed scene wind's). A replay starts its wind from here, not from the
  // tunables it is run under, and its keys and its module's calls move it at the ticks the
  // recording did. A header without the block starts calm at grassland's roughness.
  bool has_wind = false;
  f64 wind_mean_m_s = 0.0;
  f64 wind_to_deg = 0.0;
  f64 wind_roughness_m = 0.03;
  // **How the session stepped its ground's rebuilds** (W247, 2026-12-03; tileset.md, "An
  // offscreen replay's long frames (F38)"), written as the header's `ground` block
  // `{"steps":"behind"|"waited"}` when `has_ground` (every live session since, all of them a
  // window's, which steps them behind its frames). A replay steps them the same way unless told
  // otherwise (replay_ground.h), so a replay read for time meets the walker's frames and not the
  // offscreen waits. A header without the block replays as it always did: offscreen, waiting for
  // every rebuild. It moves nothing the trajectory or the walk hashes (the walk reads no drawn
  // layout), so `k_fly_version` does not change with it.
  bool has_ground = false;
  bool ground_behind = false;
};

JsonValue session_to_json(const SessionHeader& header);
// False with the reason for anything that is not a session block this engine-view can fly —
// another format, a missing or mistyped field, a start outside the world (`world_cell_valid`), or
// **another integration version**, which is refused rather than misread. Version 1 is read and
// flown as version 2 (`k_fly_version`, above).
bool session_from_json(const JsonValue& value, SessionHeader& out, std::string* error);
// The header of a journal a session left when it died (T216; apps.md, "When the process faults"),
// run to `through`, the tick it last reached. **Its header was written as the session began, so it
// has none of the ticks its walker was held on** (W200): an empty list would hold the replay
// nowhere, so the lists are taken away and the replay decides its holds and its landings as a live
// session does. True when it does so, and the walk may then not be the recording's: a caller says
// so (`k_journal_holds_note`). A header with no holds has its `ticks` alone changed.
bool run_journal_to(SessionHeader& header, u64 through);
inline constexpr const char* k_journal_holds_note =
    "engine-view: this journal's session could hold its walker (hold_s), and a session that ends "
    "early leaves no record of the ticks it held: the replay holds by its own builds, so its walk "
    "may not be the recording's\n";
// Whether a session's recorded trajectory can be compared with what this build flies from it:
// false for a version 1 session, whose recording rounded every tick to float32.
inline bool trajectory_comparable(const SessionHeader& header) noexcept {
  return header.version == k_fly_version;
}

// ---- the trajectory ----------------------------------------------------------------------------

// A marker: the tick `marker` was pressed on, and the camera after that tick.
struct FlyMarker {
  u64 tick = 0;
  FlyState state;
  // Whether the session's drawn camera was in third person at that tick (P53): a marker capture
  // draws the mode of the tick it captures. Not part of the trajectory's hash or its JSON.
  bool third_person = false;
};

// What a session flew: its length, a hash over every tick's state bit for bit, where it ended,
// and its markers. Two runs with the same hash flew the same path to the last bit; the markers are
// the readable half, and the ticks `--marker-captures` draws.
struct Trajectory {
  u64 ticks = 0;
  u64 hash = 0;
  FlyState last;
  Vector<FlyMarker> markers;
};

// The start of a trajectory's hash chain.
u64 trajectory_seed(const FlyState& start) noexcept;
u64 hash_fly_state(u64 seed, const FlyState& state) noexcept;
// {"format","version","tick_hz","ticks","hash","last","markers":[{"tick","position","yaw","pitch"}]}
// with every position a JSON double and every angle the f64 of its f32, so the text reads back to
// the same bits.
// `look_yaw`: an orbit session's, which adds each state's `look_yaw` beside its `yaw` (the camera's
// beside the heading); every other session writes what it always did.
JsonValue trajectory_to_json(const Trajectory& trajectory, u32 tick_hz, bool look_yaw = false);
// `view.camera.mode` now: true for `orbit`. Read once when a live session starts, into its header.
bool fly_orbit_from_tunables();

// ---- the session -------------------------------------------------------------------------------

// One camera flown by one event stream. The live window loop and a replay drive the same object
// the same way — `run` a tick range over a span of events stamped with the ticks they are fed at
// — through `input::feed_ticks`, the loop `InputLog::replay` itself runs. Nothing here allocates
// once the input state has seen each bound code, except a marker and a live jump's landing or
// forget (W239), each a push onto a list.
class FlySession {
 public:
  // **The walker**, when the session may walk (walk.h): set before `start`, and it must outlive
  // the session. A session with none, or with one that has no ground to walk on, only flies, and
  // its `walk` presses change nothing.
  void set_walker(Walker* walker) noexcept { walker_ = walker; }
  // **Something that runs on every tick after the camera's** — the game runner (game_runner.h):
  // called at the end of each tick with the session (its state, mode and tick already this tick's)
  // and the tick's input state, in a live session, a replay and an injected run alike, so what it
  // computes is a function of the ticks as the trajectory is. It may read; it never moves the
  // camera, so a session with one and without one fly the same trajectory.
  using TickObserver = void (*)(void* user, const FlySession& session,
                                const input::InputState& input);
  void set_tick_observer(TickObserver observer, void* user) noexcept {
    observer_ = observer;
    observer_user_ = user;
  }
  // The observer set now, so a second one can chain it: the animated world's clock (animation.h,
  // `AnimationTicks`) runs after the game's on the same tick, and calls it first.
  TickObserver tick_observer() const noexcept { return observer_; }
  void* tick_observer_user() const noexcept { return observer_user_; }
  // The map must outlive the session. False when it lacks an action the camera reads. A header
  // that starts walking (`walking`) puts the walker on the ground under the start camera here, at
  // tick 0, as a replay of it does.
  bool start(const input::ActionMap& map, const SessionHeader& header, std::string* error);

  // Every tick from `next()` to `to`: feed the events stamped with it, integrate, hash, and note a
  // marker or a capture press. Events are read from `cursor` (anything stamped before `next()` is
  // skipped); the return value is the index of the first event not fed. Nothing runs when `to` is
  // before `next()`.
  u32 run(std::span<const input::RawEvent> events, u32 cursor, SimTick to);

  // The last tick run (0 before the first), and the one the next event must be stamped with.
  SimTick tick() const noexcept { return tick_; }
  SimTick next() const noexcept { return SimTick{tick_.value + 1}; }
  const FlyState& state() const noexcept { return state_; }
  // The state one tick before `state()`: the start camera until the first tick has run.
  const FlyState& previous() const noexcept { return previous_; }
  // The camera at the last tick boundary: what a replay's frames and every marker capture draw,
  // because they are tick-aligned by construction.
  renderer::Camera camera() const noexcept {
    return fly_view(view_state(state_), header_.fov_y, header_.znear);
  }
  // **The look a camera is drawn along** (P14): `state` itself, or in an orbit session `state`
  // with the camera's `look_yaw` in `yaw` — the heading is the body's, the look the camera's.
  FlyState view_state(const FlyState& state) const noexcept {
    if (!header_.orbit) return state;
    FlyState out = state;
    out.yaw = state.look_yaw;
    return out;
  }
  bool orbit() const noexcept { return header_.orbit; }
  // Orbit ticks whose turn the rate held short of the heading the keys asked for (the bounded turn
  // at work): the summary's.
  u64 turn_limited_ticks() const noexcept { return turn_limited_ticks_; }
  // **The camera a live frame draws**: `alpha` of a tick past `previous()`, where `alpha` is the
  // fraction of a tick the clock had accumulated past the last tick it ran when the frame sampled
  // it (`FixedStepClock::interpolation_alpha`). A frame that sampled the state at the last tick
  // boundary instead moved the camera by however many whole ticks happened to fall due — three,
  // then three, then two at 240 Hz against an 82 Hz display — and a near object under a turning,
  // strafing camera stuttered at the beat
  // (docs/experiments/first-interactive-session-2026-09-24.md). Drawing one tick behind,
  // interpolated, moves the drawn camera by exactly the frame's own time. It reads the state and
  // never writes it, so the trajectory and the replay guarantee are untouched.
  renderer::Camera camera_at(f32 alpha) const noexcept {
    return fly_view(view_state(fly_interpolate(previous_, state_, alpha)), header_.fov_y,
                    header_.znear);
  }
  // `FrameDesc::frame_index` for a frame drawn now: the tick at `k_frame_index_hz`.
  u64 frame_index() const noexcept {
    return tick_.value * k_frame_index_hz / header_.params.tick_hz;
  }
  // Presses of `capture` so far. The window owner compares it with the count it last acted on,
  // so it acts once per press, on the tick the press was fed.
  u32 capture_presses() const noexcept { return capture_presses_; }
  // Presses of a viewer control so far, the same way (0 for a map without it).
  u32 control_presses(ViewControl control) const noexcept {
    return control_presses_[static_cast<u32>(control)];
  }
  const Trajectory& trajectory() const noexcept { return trajectory_; }
  const input::InputState& input() const noexcept { return input_; }
  const SessionHeader& header() const noexcept { return header_; }
  // Whether the camera is on the walker now, and how often a `walk` press switched it.
  bool walking() const noexcept { return walking_; }
  u32 mode_changes() const noexcept { return mode_changes_; }
  // **First person or third person** (P53): session state, starting at first person, switched by
  // a press of `camera` at the tick it was pressed on while the session walks (a press while
  // flying switches nothing), so a recording replays to the mode it was flown in. It changes only
  // the camera a frame is drawn from — the state, the walker and the trajectory's hash never read
  // it. `third_person()` is the mode; the camera is third person only while `walking()` too.
  bool third_person() const noexcept { return third_person_; }
  u32 camera_toggles() const noexcept { return camera_toggles_; }
  // Ticks the session walked in third person (the ticks a boom camera was drawn for).
  u64 third_person_ticks() const noexcept { return third_person_ticks_; }
  const Walker* walker() const noexcept { return walker_; }
  // The walker's eye over its feet now — crouched, or eased toward it (P54, walk.h
  // `Walker::eye_height`) — and the header's standing eye without a walker: where a body worn
  // stands under the drawn eye.
  f32 eye_height() const noexcept;

  // **A game's requests at a tick** (game_runner.h, `walker_teleport` and `walker_set`): made from
  // the tick observer and applied by the session right after it, inside the same tick and before
  // the tick is hashed, so the trajectory holds what the module did and a recording replays to it
  // with the same module (the header's `game` block says which). `request_teleport` puts the
  // walker's feet at `position` on the ground under it when the session walks — the camera at its
  // eye — and the camera itself at `position` when it flies, looking along `heading` at `pitch`
  // (held to the header's limit), and cuts the frame's interpolation to the new place. The last
  // request of a tick stands. `set_walk_scale` goes to the walker (walk.h) and takes effect from
  // the next step.
  //
  // The request's number comes back, 1 for the session's first, for an asker that wants to know
  // how it ended (`watch_teleport`); a game does not ask.
  u64 request_teleport(const WorldPos& position, f32 heading, f32 pitch) noexcept {
    if (teleport_pending_) end_teleport(teleports_asked_, TeleportEnd::replaced);
    teleport_pending_ = true;
    teleport_position_ = position;
    teleport_heading_ = heading;
    teleport_pitch_ = pitch;
    return ++teleports_asked_;
  }
  // **How one request ended** (W354), for `--listen`'s door, whose client is owed the answer to
  // its own write: `teleports` and `teleports_refused` below count a game's beside it. A request
  // is `waiting` until the tick that ends it: `landed` moved the camera, `refused` found nothing
  // to stand on (W303), `replaced` gave way to a later request before it landed. The session keeps
  // the end of the last request watched, so the asker reads it after any number of ticks; watched
  // before the tick that takes it, none is missed.
  enum class TeleportEnd : u32 { waiting = 0, landed, refused, replaced };
  void watch_teleport(u64 number) noexcept {
    watched_teleport_ = number;
    watched_end_ = TeleportEnd::waiting;
  }
  TeleportEnd watched_teleport_end() const noexcept { return watched_end_; }
  void set_walk_scale(f32 speed, f32 sprint) noexcept;
  // **A camera from outside's lens** (camera_door.h, `camera.set`; T241): the field of view and
  // near plane the session draws with from now on, each kept where it is 0. Only a live session
  // takes one, and `--listen` refuses a recording, so no log is told of it.
  void set_lens(f32 fov_y, f32 znear) noexcept {
    if (fov_y > 0.0f) header_.fov_y = fov_y;
    if (znear > 0.0f) header_.znear = znear;
  }
  // A game's door toggle (game_runner.h, `door_toggle`; S91): to the walker, applied at its next
  // step before the interact. False with no walker, or as `Walker::request_door_toggle` is.
  bool request_door_toggle(u64 key) noexcept {
    return walker_ != nullptr && walker_->request_door_toggle(key);
  }
  // The teleports that moved the camera: a walker's refused over nothing (W303) is not one (W310).
  u32 teleports() const noexcept { return teleports_; }
  // Beside them, the walker's teleports refused over nothing (W353). Both count every asker's; who
  // asked for one reads its own end (`watched_teleport_end`, W354).
  u32 teleports_refused() const noexcept { return teleports_refused_; }
  // **The live wind** (W151; wind_controls.h): started from the header's `wind` block, stepped on
  // every tick by the wind keys' presses and the gust key held — before the tick observer, so a
  // module reads this tick's wind and its `wind_set` lands on this tick. Nothing of it is hashed.
  const WindControls& wind() const noexcept { return wind_; }
  WindControls& wind() noexcept { return wind_; }

 private:
  static void on_tick(void* user, SimTick tick, const input::InputState& state);
  bool can_walk() const noexcept;
  // **A jump waiting for its ground** (W239; tileset.md, "A jump waits for its ground"): a drop
  // (a press of `walk`) or a game's teleport while walking, posted to the walker's read-ahead and
  // taken at the head of the first tick its ground is resident, the header's bound reached, or —
  // replaying a recording — the recorded tick come. While a drop waits the camera holds where it
  // was pressed and only looks about; while a teleport waits the walker walks on where it is, or,
  // in a session that holds (W200), stands there: the jump then waits for its collision ring too,
  // and the builds ahead go round one place, the target.
  struct Landing {
    bool pending = false;
    bool teleport = false;
    WorldPos at{};
    f32 heading = 0.0f;
    f32 pitch = 0.0f;
    u64 since = 0;   // the tick it was asked for
    u64 number = 0;  // the teleport's (`request_teleport`); 0 for a drop
  };
  // Request `number` ended so: kept when it is the one watched (W354).
  void end_teleport(u64 number, TeleportEnd end) noexcept {
    if (number != 0 && number == watched_teleport_) watched_end_ = end;
  }
  void begin_landing(const Landing& landing, u64 since, u64 now);
  bool landing_due(u64 waited, bool& resident);
  void land(u64 waited, bool resident);
  void forget_landing();
  void teleport_view(f32 heading, f32 pitch) noexcept;
  // **Whether this walking tick is held** (W200), and why: asked only where `hold_most_` is not 0.
  bool hold_due(u64 tick, WalkHold& why);

  input::InputState input_;
  FlyActions actions_;
  SessionHeader header_;
  FlyState state_;
  FlyState previous_;  // before the last tick; what `camera_at` interpolates from
  SimTick tick_;
  Trajectory trajectory_;
  u32 capture_presses_ = 0;
  u32 control_presses_[k_view_controls] = {};
  Walker* walker_ = nullptr;
  bool walking_ = false;
  u32 mode_changes_ = 0;
  bool third_person_ = false;
  u32 camera_toggles_ = 0;
  u64 third_person_ticks_ = 0;
  u64 turn_limited_ticks_ = 0;
  TickObserver observer_ = nullptr;
  void* observer_user_ = nullptr;
  bool teleport_pending_ = false;
  WorldPos teleport_position_{};
  f32 teleport_heading_ = 0.0f;
  f32 teleport_pitch_ = 0.0f;
  u32 teleports_ = 0;
  u32 teleports_refused_ = 0;
  u64 teleports_asked_ = 0;  // the pending request's number, while one is pending
  u64 watched_teleport_ = 0;
  TeleportEnd watched_end_ = TeleportEnd::waiting;
  Landing landing_;
  u32 landing_most_ = 0;           // ticks; 0 lands every jump at once
  bool landing_recorded_ = false;  // a replay of a recording: the header's `landings` rule
  u32 next_landing_ = 0;
  u32 hold_most_ = 0;           // ticks in a row; 0 never holds
  bool hold_recorded_ = false;  // a replay of a recording: the header's `holds` rule
  bool hold_spent_ = false;     // a run reached the bound: none until a step finds its ring whole
  u32 next_hold_ = 0;
  WindControls wind_;
};

// **Whether a live session is over because its game's run is** (W442; apps.md, "Ending"): `ended`
// and `failed` are the game runner's, `panel` whether this session stays on the result panel when
// a run ends (`--on-end`). A failure never stays there.
constexpr bool run_leaves(bool ended, bool failed, bool panel) noexcept {
  return ended && (failed || !panel);
}

// **A live frame's share of ticks, cut where the session is over** (W442). A live frame runs as
// many ticks as the wall clock gave it, and a game may end its run on any of them; a replay's
// frames are cut elsewhere. So `session.run(events, cursor, to)` a tick at a time, `leaves()` asked
// before each: no tick runs after the one that made it true, none at all when it was true already,
// and the session's tick is then the count its recording holds and its replay runs. While it stays
// false the ticks and the return value are `run`'s own, since a trajectory does not depend on how
// its ticks are cut into calls.
template <class Leaves>
u32 run_until(FlySession& session, std::span<const input::RawEvent> events, u32 cursor, SimTick to,
              const Leaves& leaves) {
  while (session.tick() < to && !leaves())
    cursor = session.run(events, cursor, session.next());
  return cursor;
}

}  // namespace engine::view
