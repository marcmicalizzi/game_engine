#pragma once

// Constraints between two rigid bodies, or between one and the world (roadmap S23; physics.md,
// "Constraints"): fixed, distance, hinge, slider, point, cone and swing-twist. Hinge, slider and
// swing-twist have limits and a motor, a cone its one limit. `World::create_constraint` takes any
// of the descriptions and hands back a `ConstraintId`. A description is plain data: numbers, flags
// and the two bodies' handles.
//
// **Everything about an end is in that body's own frame** — the frame its shape's points are given
// in, whose origin `body_transform` returns — so a description says nothing about where in the
// world its bodies are, and holds its precision wherever that is (ADR-0053). Only a constraint to
// the world names a place in the world, and that place is a `WorldPos`.
//
// **Signs.** An angle and an offset are of `a` seen from `b`: a hinge's angle is how far `a`'s
// normal has turned from `b`'s about `b`'s axis, right-handed, and a slider's offset is how far
// `a`'s anchor stands from `b`'s along `b`'s axis. So on a door (`a`) hung on a frame (`b`), a
// positive motor speed opens it the way the axis turns. A swing-twist joint's twist is how far `a`
// has turned about its own axis, right-handed, once that axis has been swung from `b`'s the
// shortest way.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/physics/types.h>

namespace engine::physics {

// The two ends. `a` is a body, `b` another or null, which is the world: then `world_anchor` is
// where `a` is held, `anchor_b` is not read, and `b`'s axes and frame below are the world's own.
// At least one of the two must be a dynamic body.
struct ConstraintEnds {
  BodyId a{};
  BodyId b{};
  Vec3 anchor_a{};          // the held point, in a's frame
  Vec3 anchor_b{};          // the point it is held to, in b's frame
  WorldPos world_anchor{};  // the point it is held to when `b` is null
};

// What a hinge's, a slider's or a twist's motor does. Off leaves the joint free between its limits.
enum class MotorMode : u8 { Off, Velocity, Position };

struct MotorDesc {
  MotorMode mode = MotorMode::Off;
  // Velocity: rad/s for a hinge or a twist, m/s for a slider. Position: rad or m, held inside the
  // limits.
  f32 target = 0.0f;
  // The most the motor may push with, newtons for a slider and newton metres for a hinge or a
  // twist. A motor that is on must name one (> 0): there is no unlimited motor by omission.
  f32 max_force = 0.0f;
  // Position only: the spring that drives there, as a frequency in hertz and a damping ratio (1 is
  // critical, and reaches the target without passing it).
  f32 frequency = 2.0f;
  f32 damping = 1.0f;
};

// Welds the ends: the anchors coincide and the two frames stay aligned.
struct FixedConstraintDesc {
  ConstraintEnds ends;
  // The joint's frame in each body; the bodies are held so that `rotation_a * frame_a` equals
  // `rotation_b * frame_b`. Both identity holds the two bodies' own axes parallel.
  Quat frame_a = Quat::identity();
  Quat frame_b = Quat::identity();
  bool enabled = true;
};

// Keeps the anchors between `min_distance` and `max_distance` apart, metres. Equal, it is a rigid
// rod; a minimum of zero is a rope of the maximum's length, which pulls and never pushes.
struct DistanceConstraintDesc {
  ConstraintEnds ends;
  f32 min_distance = 0.0f;
  f32 max_distance = 0.0f;
  bool enabled = true;
};

// Leaves one turn free. The angle is zero where the two normals line up, and lies in [-pi, pi]:
// a wheel's reading wraps there, and limits cannot reach past a half turn either way.
struct HingeConstraintDesc {
  ConstraintEnds ends;
  Vec3 axis_a{0.0f, 1.0f, 0.0f};  // any length but zero
  Vec3 axis_b{0.0f, 1.0f, 0.0f};
  Vec3 normal_a{1.0f, 0.0f, 0.0f};  // the part of it square to the axis counts, which must be some
  Vec3 normal_b{1.0f, 0.0f, 0.0f};
  f32 min_angle = -k_pi;  // in [-pi, 0]; both ends at pi is no limit
  f32 max_angle = k_pi;   // in [0, pi]
  MotorDesc motor;
  bool enabled = true;
};

// No limit at an end of a slider (FLT_MAX).
inline constexpr f32 k_slider_free = 3.402823466e+38f;

// Leaves one direction free and holds the rest, turning included. The offset is zero where the
// anchors coincide.
struct SliderConstraintDesc {
  ConstraintEnds ends;
  Vec3 axis_a{1.0f, 0.0f, 0.0f};
  Vec3 axis_b{1.0f, 0.0f, 0.0f};
  Vec3 normal_a{0.0f, 1.0f, 0.0f};
  Vec3 normal_b{0.0f, 1.0f, 0.0f};
  f32 min_offset = -k_slider_free;  // at most zero
  f32 max_offset = k_slider_free;   // at least zero
  MotorDesc motor;
  bool enabled = true;
};

// Holds the anchors together and leaves all turning free: a link of a chain, a ball in its socket.
struct PointConstraintDesc {
  ConstraintEnds ends;
  bool enabled = true;
};

// A point whose two axes may lean at most `half_angle` apart, whichever way, with turning about
// them free. **For a limit narrower than about a quarter of a radian use a swing-twist joint**: the
// backend takes back a share of a cone's overshoot that shrinks with the sine of its angle
// (physics.md, "Constraints").
struct ConeConstraintDesc {
  ConstraintEnds ends;
  Vec3 axis_a{1.0f, 0.0f, 0.0f};  // any length but zero
  Vec3 axis_b{1.0f, 0.0f, 0.0f};
  f32 half_angle = k_pi;  // in (0, pi]; pi is no limit
  bool enabled = true;
};

// A point that limits the lean of `a`'s axis and the turn about it apart: a shoulder, a hip, a
// neck. The lean may differ by direction, `swing_to_normal` towards `b`'s normal or away from it
// and `swing_to_side` square to that, with an ellipse between the two. Each limit at zero is a lock
// (as is anything under half a degree), at pi no limit.
struct SwingTwistConstraintDesc {
  ConstraintEnds ends;
  Vec3 axis_a{1.0f, 0.0f, 0.0f};  // the twist axis, along the limb
  Vec3 axis_b{1.0f, 0.0f, 0.0f};
  Vec3 normal_a{0.0f, 1.0f, 0.0f};  // as a hinge's: the twist is zero where the two line up
  Vec3 normal_b{0.0f, 1.0f, 0.0f};
  f32 swing_to_normal = k_pi;  // in [0, pi]
  f32 swing_to_side = k_pi;    // in [0, pi]
  f32 min_twist = -k_pi;       // in [-pi, 0]
  f32 max_twist = k_pi;        // in [0, pi]
  MotorDesc twist_motor;       // about the twist axis; the lean has no motor
  bool enabled = true;
};

}  // namespace engine::physics
