#pragma once

// Floating: what `World::apply_buoyancy` takes (physics.h; physics.md, "Floating"; roadmap S157).
//
// The caller says where the water stands and how it moves; this module asks nobody. The volume
// under the surface and its centre are the backend's, exact for a sphere, a box and a convex hull
// cut by a plane, and for a compound of them.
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

  // How fast a bob dies, as a share of critical damping: 0.084 is a measured floating sphere's
  // (Kramer et al. 2021, Energies 14(2):269), a tenth of the first swing after about five bobs. It
  // acts only on a body the surface cuts, which is what makes the waves that carry a bob away.
  f32 bob_damping = 0.084f;

  // The same for rocking, about the axes that lie in the surface. No measured figure was found, so
  // it is the bob's. 0 lets a round log roll freely.
  f32 rock_damping = 0.084f;
};

}  // namespace engine::physics
