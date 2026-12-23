// S77 (2026-12-23): the two measures E19's fixture needed before its failing criteria could be
// answered (docs/experiments/e19-lattice-cage.md, "The fixture that can answer"), each checked on
// its own here so that the bench's rows rest on something a test holds.
//
//   - contact depth: how far a particle of a stated radius is into a capsule, against closed forms;
//   - a press by force: a plate of finite mass set on a cage comes to rest, and at rest the cage
//     carries the plate's weight.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <domain/physics/contact_depth.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <cmath>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

// Every coordinate below is under a metre, where one f32 step is at most 6e-8 m. The measure is a
// subtraction, a projection, a square root and a subtraction again, so a handful of those steps
// is all it can be out by; a micrometre is sixteen of them and three orders under the smallest
// depth anything is compared at (plan 09 §9.6's tenth of a cell is 5 to 8 mm).
constexpr f32 k_depth_tolerance_m = 1.0e-6f;

bool near(f32 measured, f32 expected) {
  return std::fabs(measured - expected) <= k_depth_tolerance_m;
}

}  // namespace

TEST_CASE("physics: a particle's depth into a capsule is the closed form, inside, on and outside") {
  // A capsule along x, half a metre up: axis from (-0.25, 0.5, 0) to (0.25, 0.5, 0), radius 1/8.
  // The particle's radius is 1/16, so the two surfaces touch at 3/16 from the axis. Every number
  // is a dyadic fraction, so the expected depths are exact and the tolerance is the measure's own.
  const Vec3 a(-0.25f, 0.5f, 0.0f);
  const Vec3 b(0.25f, 0.5f, 0.0f);
  constexpr f32 k_capsule = 0.125f;
  constexpr f32 k_particle = 0.0625f;
  const auto depth = [&](Vec3 p) { return capsule_contact_depth(p, k_particle, a, b, k_capsule); };

  SUBCASE("beside the cylinder, the depth is the two radii less the distance from the axis") {
    // Touching: the solver's own resting place for a particle (the backend puts the centre one
    // particle radius outside the surface).
    CHECK(near(depth(Vec3(0.0f, 0.5f + 0.1875f, 0.0f)), 0.0f));
    // Clear by a quarter of a metre.
    CHECK(near(depth(Vec3(0.125f, 0.5f + 0.4375f, 0.0f)), -0.25f));
    // Overlapping by 1/32, the centre still outside the capsule.
    CHECK(near(depth(Vec3(-0.125f, 0.5f, 0.15625f)), 0.03125f));
    // The centre exactly on the capsule's surface: the depth is the particle's radius, which is
    // the threshold the old centre-inside count is this measure read at.
    CHECK(near(depth(Vec3(0.0f, 0.5f - 0.125f, 0.0f)), k_particle));
    // The centre inside by 1/16.
    CHECK(near(depth(Vec3(0.0f, 0.5f, -0.0625f)), 0.125f));
    // On the axis: as deep as a particle can be.
    CHECK(near(depth(Vec3(0.0625f, 0.5f, 0.0f)), k_capsule + k_particle));
  }

  SUBCASE("past an end, the distance is to the end point: the cap is a hemisphere") {
    // Along the axis beyond b.
    CHECK(near(depth(Vec3(0.25f + 0.1875f, 0.5f, 0.0f)), 0.0f));
    CHECK(near(depth(Vec3(0.25f + 0.125f, 0.5f, 0.0f)), 0.0625f));
    CHECK(near(depth(Vec3(0.25f + 0.5f, 0.5f, 0.0f)), -0.3125f));
    // Off the axis beyond a: a 3-4-5 triangle from the end point, 5/16 away.
    CHECK(near(depth(Vec3(-0.25f - 0.1875f, 0.5f + 0.25f, 0.0f)), 0.1875f - 0.3125f));
    // The same point reflected: the measure is symmetric about the axis.
    CHECK(depth(Vec3(-0.25f - 0.1875f, 0.5f - 0.25f, 0.0f)) ==
          depth(Vec3(-0.25f - 0.1875f, 0.5f + 0.25f, 0.0f)));
  }

  SUBCASE("a slanted capsule measures across its own axis, not the world's") {
    // The axis along (3, 4, 0) / 5, five eighths long. A point 1/4 from its middle along the
    // normal (-4, 3, 0) / 5 is 1/4 from the axis.
    const Vec3 sa(0.0f, 0.0f, 0.0f);
    const Vec3 sb(0.375f, 0.5f, 0.0f);
    const Vec3 middle(0.1875f, 0.25f, 0.0f);
    const Vec3 normal(-0.8f, 0.6f, 0.0f);
    CHECK(near(capsule_contact_depth(middle + normal * 0.25f, k_particle, sa, sb, k_capsule),
               0.1875f - 0.25f));
    CHECK(near(capsule_contact_depth(middle + normal * 0.0625f, k_particle, sa, sb, k_capsule),
               0.1875f - 0.0625f));
    CHECK(near(segment_distance(middle + normal * 0.25f, sa, sb), 0.25f));
  }

  SUBCASE("a capsule of no length is a sphere, and a particle of no radius is a point") {
    const Vec3 centre(0.25f, 0.25f, 0.25f);
    CHECK(near(capsule_contact_depth(centre + Vec3(0.0f, 0.5f, 0.0f), k_particle, centre, centre,
                                     k_capsule),
               0.1875f - 0.5f));
    // With no radius the depth is past zero exactly when the centre is inside: the old count.
    CHECK(capsule_contact_depth(Vec3(0.0f, 0.5f + 0.0625f, 0.0f), 0.0f, a, b, k_capsule) > 0.0f);
    CHECK(capsule_contact_depth(Vec3(0.0f, 0.5f + 0.25f, 0.0f), 0.0f, a, b, k_capsule) < 0.0f);
  }
}

namespace {

// What the force case reads back from one run.
struct PlateAtRest {
  f32 reaction_n = 0.0f;      // what the cage pushed the plate up with, mean over the last second
  f32 speed_mm_s = 0.0f;      // the plate's fastest speed in that second
  f32 plate_bottom_m = 0.0f;  // where the plate's underside came to rest above the ground
  f32 cage_rest_height_m = 0.0f;
  bool finite = true;
};

// A cage with no core on a ground plane, and a plate of `plate_mass_kg` set down on it with its
// weight ramped in over half a second. The cage is E19's material at a size a debug build steps
// quickly: 0.4 m on a side, 64 kg, five particles a side, ADR-0029's iterations and sub-steps.
PlateAtRest press_by_dead_weight(f32 plate_mass_kg) {
  constexpr u32 k_side = 5;
  constexpr f32 k_cube = 0.4f;
  constexpr f32 k_plate_half = 0.1f;
  const f32 spacing = k_cube / static_cast<f32>(k_side - 1);
  LatticeVolume lattice =
      build_lattice_volume(k_side, spacing, 1.0e-4f, volume_compliance_for(0.8f, spacing));
  const u32 vertex_count = static_cast<u32>(lattice.vertices.size());
  for (f32& inverse_mass : lattice.inverse_masses)
    inverse_mass = static_cast<f32>(vertex_count) / (1000.0f * k_cube * k_cube * k_cube);

  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  add_ground(world);
  const f32 dt = world.step_seconds();
  const f32 gravity = -world.options().gravity.y;

  SoftBodyDesc desc;
  desc.vertices = std::span<const Vec3>(lattice.vertices);
  desc.inverse_masses = std::span<const f32>(lattice.inverse_masses);
  desc.edges = std::span<const SoftEdge>(lattice.edges);
  desc.volumes = std::span<const SoftVolumeConstraint>(lattice.volumes);
  desc.faces = std::span<const u32>(lattice.faces);
  desc.transform.position = place(Vec3(0.0f, 0.5f * k_cube + 0.02f, 0.0f));
  desc.iterations = k_cage_iterations_default;
  desc.max_strain = 0.5f;
  desc.friction = 0.6f;
  desc.vertex_radius = 0.33f * spacing;
  desc.allow_sleeping = false;
  SoftBodyId cage;
  REQUIRE(world.create_soft_body(desc, cage) == Status::Ok);

  Vector<Vec3> points(vertex_count);
  const auto read_top = [&]() {
    REQUIRE(world.read_soft_body_vertices(cage, WorldPos::origin(), std::span<Vec3>(points)) ==
            vertex_count);
    f32 low = points[0].y;
    f32 high = points[0].y;
    for (const Vec3& p : points) {
      if (p.y < low) low = p.y;
      if (p.y > high) high = p.y;
    }
    return Vec3(low, high, 0.0f);
  };

  for (u32 i = 0; i < 150; ++i)
    REQUIRE(world.step(dt, k_cage_sub_steps_default) == Status::Ok);
  const Vec3 rest = read_top();

  PlateAtRest result;
  result.cage_rest_height_m = rest.y - rest.x;

  // The plate, clear of the particles' spheres by 5 mm, covering the whole top face.
  ShapeId shape;
  REQUIRE(world.create_box(Vec3(0.5f, k_plate_half, 0.5f), shape) == Status::Ok);
  BodyDesc plate_desc;
  plate_desc.shape = shape;
  plate_desc.transform.position =
      place(Vec3(0.0f, rest.y + desc.vertex_radius + 0.005f + k_plate_half, 0.0f));
  plate_desc.motion = MotionType::Dynamic;
  plate_desc.layer = Layer::Moving;
  plate_desc.mass = plate_mass_kg;
  plate_desc.friction = 0.6f;
  plate_desc.allow_sleeping = false;
  BodyId plate;
  REQUIRE(world.create_body(plate_desc, plate) == Status::Ok);

  // **The plate is guided**, as a press's platen is: after every step it is put back on the
  // vertical through the cage with no tilt, keeping its height and its vertical speed. Left free,
  // a metre-wide plate on a 0.4 m block of foam leans and walks off it (measured here at 5x: 17
  // mm/s sideways and rising after five seconds), which is a real thing a loose weight does and
  // not the press the criterion is about. The engine wraps no constraint yet, so the guide is the
  // harness's, through the same calls a game has.
  f32 plate_y = 0.0f;
  const auto step_guided = [&]() {
    REQUIRE(world.step(dt, k_cage_sub_steps_default) == Status::Ok);
    BodyTransform at;
    Vec3 linear;
    REQUIRE(world.body_transform(plate, at));
    REQUIRE(world.body_linear_velocity(plate, linear));
    plate_y = local_of(at.position).y;
    BodyTransform guided;
    guided.position = place(Vec3(0.0f, plate_y, 0.0f));
    REQUIRE(world.set_body_transform(plate, guided));
    REQUIRE(world.set_body_velocities(plate, Vec3(0.0f, linear.y, 0.0f), Vec3(0.0f, 0.0f, 0.0f)));
  };

  // The weight comes on over half a second: an upward impulse cancels the part of gravity that is
  // not applied yet, so the net force on the plate is `f * m * g` at step i.
  constexpr u32 k_ramp = 30;
  for (u32 i = 0; i < k_ramp; ++i) {
    const f32 f = static_cast<f32>(i + 1) / static_cast<f32>(k_ramp);
    REQUIRE(world.add_impulse(plate, Vec3(0.0f, (1.0f - f) * plate_mass_kg * gravity * dt, 0.0f)));
    step_guided();
  }
  // Ten seconds under the whole weight, then one second that is measured. The wait is the
  // ringing's: a 320 kg plate on this cage is a mass on a spring at 3.3 Hz that loses about an
  // eighth of its swing each oscillation (1.9 mm/s after five seconds, measured), since nothing
  // damps it but the bodies' own linear damping.
  for (u32 i = 0; i < 600; ++i)
    step_guided();

  // **Speed is read from where the plate is, not from the body's velocity.** The backend hands
  // the cage's push to the plate as an impulse at the end of a sub-step and takes gravity off at
  // the start of the next, so a plate standing still reads `g * dt_sub` upwards at every step
  // boundary (81.75 mm/s at two sub-steps, measured) while its height does not change.
  f32 previous_y = plate_y;
  step_guided();
  const f32 speed_before = (plate_y - previous_y) / dt;
  f32 speed_after = speed_before;
  constexpr u32 k_window = 60;
  for (u32 i = 0; i < k_window; ++i) {
    previous_y = plate_y;
    step_guided();
    speed_after = (plate_y - previous_y) / dt;
    const f32 speed = 1000.0f * std::fabs(speed_after);
    if (!std::isfinite(speed)) result.finite = false;
    if (speed > result.speed_mm_s) result.speed_mm_s = speed;
  }
  // Newton's second law for the plate over the window: the only vertical forces on it are its
  // weight and the cage, so the cage's mean push is m * (g + mean upward acceleration).
  const f32 mean_acceleration = (speed_after - speed_before) / (static_cast<f32>(k_window) * dt);
  result.reaction_n = plate_mass_kg * (gravity + mean_acceleration);

  result.plate_bottom_m = plate_y - k_plate_half;
  read_top();
  for (const Vec3& p : points)
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) result.finite = false;
  return result;
}

}  // namespace

TEST_CASE("physics: a plate pressed by its own weight comes to rest carried by the cage") {
  // The two dead weights plan 09 §9.6 and plan 10 §10.5 name for a sustained load (E22: "a rigid
  // body of 1x and of 5x its mass"), on E19's 64 kg cage: 627.8 N and 3,139 N.
  for (const f32 ratio : {1.0f, 5.0f}) {
    CAPTURE(ratio);
    const f32 mass = ratio * 64.0f;
    const f32 force = mass * 9.81f;
    const PlateAtRest rest = press_by_dead_weight(mass);
    CAPTURE(rest.reaction_n);
    CAPTURE(rest.speed_mm_s);
    CAPTURE(rest.plate_bottom_m);
    REQUIRE(rest.finite);
    // At rest: plan 09 §9.6's own bar for a settled volume (E22: "surface velocity below 1 mm/s").
    CHECK(rest.speed_mm_s < 1.0f);
    // And carried: the cage's push is the applied force to a thousandth. A plate moving at under
    // 1 mm/s at both ends of a one-second window has a mean acceleration under 2 mm/s^2, which is
    // 2e-4 of g, so a thousandth is five times what the speed bound alone already implies.
    CHECK(std::fabs(rest.reaction_n - force) <= 1.0e-3f * force);
    // By the cage and not by the ground: the plate's underside is still above half the cage's
    // rest height, so there is a cage between the two.
    CHECK(rest.plate_bottom_m > 0.5f * rest.cage_rest_height_m);
  }
}
