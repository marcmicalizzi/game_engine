#pragma once

// How far a soft-body particle is into a capsule: the measure E19's "no element passes through the
// core" is read by since S77 (docs/experiments/e19-lattice-cage.md, "The fixture that can answer",
// 2026-12-23), and the form plan 09 §9.6's later rows ask for in as many words (E21: "max
// penetration <= 10% of the mean cage cell size").
//
// **A measure, not a contact.** Nothing in the solver calls it; a harness or a validator does,
// over positions it read back. It is here rather than in a bench file because a measure nobody
// can test is a number nobody can trust, and a test cannot include a bench.
//
// **Why the particle's radius is in it.** The backend resolves a particle against a rigid shape
// by moving its *centre* until it is `SoftBodyDesc::vertex_radius` outside the shape's surface
// (the collision plane's signed distance plus the vertex radius, in the backend's collision
// pass). So the solver's own contact surface for a particle is the capsule grown by that radius,
// and a particle whose centre is closer than `capsule_radius + particle_radius` to the capsule's
// axis is one the contact has not resolved. Counting centres inside the capsule — what E19 did
// first — reads zero until the particle is a whole radius past the point the solver calls
// touching, and then counts a micrometre the same as a centimetre.
//
// Header-only and float32: these are a fixture's local coordinates, metres from its own origin
// (ADR-0053), never world positions.

#include <core/base/types.h>
#include <core/math/math.h>

namespace engine::physics {

// The distance from `p` to the segment from `a` to `b`. A segment of no length is its one point.
inline f32 segment_distance(Vec3 p, Vec3 a, Vec3 b) noexcept {
  const Vec3 ab = b - a;
  const f32 len_sq = length_squared(ab);
  const f32 t = len_sq > 0.0f ? clamp(dot(p - a, ab) / len_sq, 0.0f, 1.0f) : 0.0f;
  return length(p - (a + ab * t));
}

// The depth of a particle — a sphere of `particle_radius` round `centre` — into the capsule whose
// axis runs from `a` to `b` with radius `capsule_radius`, in the units of its arguments.
//
//   > 0   the sphere overlaps the capsule by this much: what the contact has left unresolved
//   = 0   the sphere touches the capsule's surface, which is where the solver puts it
//   < 0   clear of it by this much
//
// The centre is inside the capsule exactly when the depth is past `particle_radius`, so the old
// centre-inside count is this measure read at one threshold. The deepest a particle can be is
// `capsule_radius + particle_radius`, on the axis.
inline f32 capsule_contact_depth(Vec3 centre, f32 particle_radius, Vec3 a, Vec3 b,
                                 f32 capsule_radius) noexcept {
  return capsule_radius + particle_radius - segment_distance(centre, a, b);
}

}  // namespace engine::physics
