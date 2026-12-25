#pragma once

// Floating: what `World::apply_buoyancy` takes (physics.h; physics.md, "Floating"; roadmap S157).
//
// The caller says where the water stands and how it moves; this module asks nobody. The volume
// under the surface and its centre are the backend's, exact for a sphere, a box and a convex hull
// cut by a plane, and for a compound of them that do not overlap: where two do, the water they
// share is counted twice.
//
// **A log is a convex hull, never a capsule.** The backend measures a capsule by its bounding box,
// which holds over a quarter more than a long one displaces, and whose corners would roll the log
// as a square timber rolls. So a capsule is refused as a measured shape. A body that collides as a
// capsule still floats: its water piece names a hull.
//
// **A long body lies on more than one water.** A river's surface falls and its current turns along
// a 6 m log, so the call takes any number of pieces: each a hull that is a length of the body, with
// the surface and the velocity where that length lies. One piece with no shape is the whole body
// under one plane.
//
// **Two turns meet no water.** The drag is taken at the centre of what is under, so with one piece
// a turn about the surface's normal meets no resistance, and a body wholly under meets none about
// any axis. Pieces along a long body resist both, but for a roll about its length when it is under;
// what is left only `BodyDesc::angular_damping` stops.
//
// **When a floating body sleeps.** The backend lets a body sleep once it has stayed within 15 mm
// for half a second, which a small bob does while it still moves. So a body with any of it under
// stays awake while it moves faster than `BuoyancySettings::rest_speed`. The test is of its motion
// and not of its balance: the lift of a crate standing on the bed never equals its weight, and it
// would never sleep. So one at rest in a slow current sleeps before it is carried, unless
// `BuoyancySettings::carry_speed` says otherwise. A sleeper wakes for no water, risen or quickened:
// `activate_body` it **on the change**, never every tick, for that restarts an awake body's half
// second and none would sleep.
//
// **Added mass is left out**: the water a bobbing body drags along with it. A half-sunk sphere bobs
// 17 % quicker here than a measured one for want of it (buoyancy_tests.cpp). It would be one more
// field of `BuoyancySettings`, a share of the displaced water's mass.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/physics/types.h>

namespace engine::physics {

// The water at one length of a body, or at all of it.
struct WaterPiece {
  // What is measured, its points in the frame the body's own shape has them in. Null is the body's
  // own shape. Pieces are measured and collide with nothing, and together they are taken for the
  // whole body: cut its hull along its length, leaving no gap and no overlap.
  ShapeId shape{};
  WorldPos surface{};             // any point of the water's surface, best one near the body
  Vec3 normal{0.0f, 1.0f, 0.0f};  // out of the water; made a unit vector by the call
  Vec3 velocity{};                // the water's, metres a second in the world's axes
};

struct BuoyancySettings {
  f32 density = 1000.0f;  // the water's, kg/m^3

  // The coefficient of the quadratic drag towards the water's velocity, over the body's bounding
  // box as the flow meets it, by the share of the body that is under. 1 is a choice between two
  // published figures, a cube's 0.8 and a long box's 2.1 (physics.md says whose).
  f32 drag = 1.0f;

  // A body's own `linear_damping` stands for the resistance of what it moves through, and the step
  // takes it towards rest in the world. With this on it is taken towards the water's velocity
  // instead, by the share of the body the water holds, so a body made with `BodyDesc`'s defaults
  // takes the water's speed. Off, by arithmetic, a metre raft made so is carried at 0.73 m/s in a
  // current of 1 and a 6 m log end on at 0.50.
  //
  // The share is the volume under over the most the body needs under, its own or that of its weight
  // of water, whichever is less: nothing as it touches, and whole for anything afloat or wholly
  // under. In still water this changes no bit. It is exact for a step of one sub-step; with more it
  // leaves a term of the second order in damping times step, and a body carried settles too fast by
  // at most half that product, 0.04 % at 60 Hz. `angular_damping` stays towards rest.
  bool damping_follows_water = true;

  // How fast a bob dies, as a share of critical damping: 0.084 is a measured floating sphere's
  // (Kramer et al. 2021, Energies 14(2):269). Alone it leaves a tenth of the first swing after
  // about five bobs, and with a `drag` of 1 after about four. It acts only on a body the surface
  // cuts, which is what makes the waves that carry a bob away.
  f32 bob_damping = 0.084f;

  // How fast the spin about the axes that lie in the surface dies. It is taken at the rate the body
  // bobs at and not the rate it rocks at, so it is no share of rocking's own critical damping.
  // SOURCE-OWED: no measured figure was found, and this is the bob's. A round log must roll freely,
  // so its caller passes 0.
  f32 rock_damping = 0.084f;

  // The speed under which a floating body may fall asleep, metres a second: its own, and its spin's
  // half its box's diagonal out. A choice: a sixth of the 30 mm/s that the backend's own rule comes
  // to, which leaves a metre raft that bobs at 10 rad/s within half a millimetre of its waterline.
  // A current slower than this carries nothing for long: what drifts in it sleeps and stops. In
  // still water a body with no `linear_damping` may drift above it for a long while, for drag alone
  // never quite stops one. 0 keeps a body awake while it moves.
  f32 rest_speed = 0.005f;

  // The speed of the water past the body, metres a second, above which it may not fall asleep
  // either, so that one the water still pulls at is not stopped before it is carried. 0 is off, and
  // the default.
  //
  // Off leaves a limit: a body at rest joins a steady current only if it gains `rest_speed` in the
  // backend's half second, and else sleeps and is never carried. By arithmetic a raft a metre long
  // with no `linear_damping` starts from about 0.14 m/s, and one of another length from about that
  // times the root of its metres along the flow over `drag`: a 6 m log end on from 0.35.
  // `BodyDesc`'s damping pulls with the drag: 0.10 and 0.17, and never more than about 0.2. On
  // costs a solve a tick, for good, for every body aground or standing in water that passes it
  // faster than this. No such cost is measured, and the default waits for that measurement in a
  // scene with floating things in it. It wakes nothing already asleep.
  f32 carry_speed = 0.0f;
};

}  // namespace engine::physics
