#pragma once

// physics::CharacterBody: a walker (docs/subsystems/physics.md, "The character"; plan 05 §5.11,
// "Character controllers via Jolt's").
//
// **A capsule that moves by collision checks, not by the solver.** The backend's virtual character
// (Jolt's `CharacterVirtual`) is not a body the step integrates: it is swept through the world each
// tick by queries against the bodies that are there, slides along what it touches, climbs what is
// low enough to be a step, and stands on what is flat enough to stand on. So it moves exactly when
// the caller says, on the caller's thread, and a rigid body's contact solver never pushes a player
// through a wall because the step happened to be long. That is why plan 05 wants it for players and
// NPCs at LOD0/1, and why it is a class of its own rather than a `BodyDesc`: it has no body.
//
// **A fixed step and a plain state.** `step()` advances one tick of `1 / step_hz` — the
// simulation's tick, never a frame's duration — from a `CharacterInput`, so the same inputs over
// the same bodies land on the same floats, whatever the frame rate. `state()` is a plain struct
// (`CharacterState`) and `hash()` the chain of its bits over every step since `create`, which is
// what a replay compares. The backend is built with cross-platform determinism
// (physics.md, "Determinism"), and the character's own arithmetic is `+ - * /` and `sqrt` and the
// backend's own trigonometry, so the chain is the same number on every toolchain the tree builds
// for; the tests pin it.
//
// **What the caller decides, and what it does not.** The caller says which way to go (a horizontal
// direction in world space, at most unit length: a half-tilted stick walks at half speed), whether
// to sprint, and when jump is pressed; it does not turn a heading into a direction here, because
// the trigonometry that turns a yaw into one is the caller's (a camera's `fly_sin_cos`, a game's
// AI), and a physics module that called the C library's `sin` would give a different walk on
// another compiler. The rules — a capsule, a slope limit past which it slides, a step it climbs,
// gravity, a jump — are the config's, which a host fills from its tunables.
//
// Nothing from the backend is public (physics.md, "Why nothing from Jolt is public"): the character
// lives behind `CharacterBody::Impl` in src/.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/physics/types.h>

#include <memory>

namespace engine::physics {

class World;

// Where a character stands after a step: on something it can stand on, on something too steep to
// stand on (it slides), touching something that does not hold it up, or in the air. The backend's
// ground states, in the engine's words and order.
enum class Ground : u8 { OnGround, OnSteepGround, NotSupported, InAir };
const char* ground_name(Ground ground) noexcept;

// The rules of one character. Every length is metres, every speed metres a second; nothing here is
// read from a tunable — a host fills it from its own (engine-view's `view.walk.*`).
struct CharacterConfig {
  f32 height = 1.8f;       // the capsule, feet to crown
  f32 radius = 0.3f;       // at most half the height
  f32 eye_height = 1.65f;  // feet to eyes: where a first-person camera sits
  f32 walk_speed = 1.5f;   // a brisk walk
  f32 sprint_speed = 5.0f;
  // Past this a surface is too steep to stand on: the character slides down it and cannot walk up
  // it. Degrees from the horizontal.
  f32 max_slope_deg = 40.0f;
  f32 step_height = 0.35f;  // a ledge up to this high is climbed by walking into it
  f32 gravity = 9.81f;      // metres a second squared, down
  f32 jump_speed = 4.0f;    // straight up at the start of a jump: v^2 / 2g = 0.82 m high
  f32 mass = 80.0f;         // kg, what the character presses on what it stands on
  u32 step_hz = 60;         // the fixed step: 1 / step_hz seconds a `step()`
  // The backend sorts a character's contacts with other characters by an id, and its own default
  // is a process-wide counter, which would make a replay's result depend on how many characters the
  // process had made before. A character is given one here instead.
  u32 id = 1;
  // **Crouching** (physics.md, "Crouching"): a second, shorter capsule of the same radius the
  // character takes while `CharacterInput::crouch` is held, its eye at `crouch_eye_height`, at
  // `crouch_speed` whether or not sprint is held. 0 (the default) is a character that cannot
  // crouch; otherwise the height must hold the capsule (over twice the radius, over the step) and
  // stay under `height`, and the eye under it.
  f32 crouch_height = 0.0f;
  f32 crouch_eye_height = 0.0f;
  f32 crouch_speed = 1.0f;
};

// One tick's intent. `move` is a direction in world space, horizontal (its y is ignored), at most
// unit length — a direction scaled by how far a stick is pushed; the character goes at
// `walk_speed` (or `sprint_speed`) times its length.
struct CharacterInput {
  Vec3 move{};
  bool sprint = false;
  bool jump = false;  // pressed on this tick: a jump starts only from ground it can stand on
  // The speed's multiplier for this step: `walk_speed` (or `sprint_speed`) times it, so a game can
  // slow a tired character or hurry one past the configured speeds, which `move` cannot (it is held
  // to unit length). 1, the default, is the configured speed to the bit (`x * 1.0f` is `x`), so
  // every step before this field existed is the same step.
  f32 speed_scale = 1.0f;
  // Held: the character wants to crouch. It crouches at once (the shorter capsule fits wherever
  // the taller one did); released, it **stands only where the standing capsule fits** — under a
  // ceiling lower than `height` it stays crouched, and tries again every step it is not held.
  bool crouch = false;
};

// A character between two steps. `position` is the feet: the bottom of the capsule, which on flat
// ground is on the ground (a slope holds the capsule's round bottom a little above the point under
// its centre, radius * (1 / cos(slope) - 1)), and a world position in f64 (ADR-0053): a 240 Hz
// walk's step of 6 mm is lost on a float's 3 cm grid at 420 km. 64 bytes, compared and hashed bit
// for bit.
struct CharacterState {
  WorldPos position{};
  Vec3 velocity{};       // metres a second, what the last step moved at
  Vec3 ground_normal{};  // of what it stands on; zero in the air
  Ground ground = Ground::InAir;
  u8 crouched = 0;  // 1 while the crouching capsule is the character's
  u8 pad[6] = {};   // named and zeroed, so the struct has no byte nobody wrote
  u64 tick = 0;     // steps since `create`
};

// One state folded into a hash chain: every field by its bits, -0 as +0. `crouched` goes in with
// `ground`, as `ground | crouched << 8`: one word for the stance.
u64 hash_character_state(u64 seed, const CharacterState& state) noexcept;

class CharacterBody {
 public:
  CharacterBody() noexcept;
  ~CharacterBody();
  ENGINE_NON_COPYABLE(CharacterBody);

  // A character in `world` with its feet at `feet`. The world must outlive it (or `destroy` must
  // come first). InvalidArgument for a config that describes no capsule (a radius over half the
  // height, an eye above the crown, a step taller than the capsule, a speed or rate not above
  // zero), and for a second `create` without a `destroy`.
  Status create(World& world, const CharacterConfig& config, WorldPos feet);
  void destroy() noexcept;
  bool valid() const noexcept { return impl_ != nullptr; }
  const CharacterConfig& config() const noexcept;

  // One fixed step of `1 / step_hz`: the velocity the input asks for on the ground it stands on,
  // gravity, a jump when asked for from ground it can stand on, then the sweep — sliding along what
  // it hits, stepping up what is under `step_height`, sticking to the floor as it walks down a
  // slope, and holding still on a slope under the limit when it is asked to go nowhere.
  Status step(const CharacterInput& input);

  // Moves the feet to `feet` with no velocity and finds what it stands on there: a camera's
  // "walk from here", and a respawn. Not a step; the hash chain notes it.
  Status teleport(WorldPos feet);

  CharacterState state() const noexcept;
  WorldPos feet() const noexcept;
  // The feet plus `eye_height` straight up, or `crouch_eye_height` while crouched.
  WorldPos eye() const noexcept;
  // Whether the crouching capsule is the character's after the last step, and the steps a release
  // of `crouch` was refused because the standing capsule did not fit (a ceiling), since `create`.
  bool crouched() const noexcept;
  u64 stand_refusals() const noexcept;
  // The chain over the state after `create`, every `step` and every `teleport`, in order.
  u64 hash() const noexcept;
  // **What the last step met, counted** (W286; physics.md, "A step's contacts"). The contacts the
  // backend holds for the character where the last `step` (or `create`, or `teleport`) left it: one
  // for every triangle or convex piece of every body within its reach — the capsule's padding and
  // the backend's predictive distance, about a decimetre — so one surface held by two bodies is
  // counted twice. The backend sorts a step's contacts by body and then by the piece within it, so
  // their order is a function of the bodies; **past its cap on hits (`contact_cap()`, 256) it stops
  // collecting, and which contacts it kept is then the broad phase's order, not the world's**.
  // `contacts_capped()` says the last collection reached the cap. Reads only: neither is part of
  // the state or the hash.
  u32 contact_count() const noexcept;
  bool contacts_capped() const noexcept;
  u32 contact_cap() const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace engine::physics
