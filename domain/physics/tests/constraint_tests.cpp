// Constraints: the four kinds, their limits and motors, what destroying a body does to them, the
// table's limit, and a hinge far from the origin.
//
// **Where the tolerances come from.** The step integrates velocities and then positions, each body
// along a straight line, so a point held at a distance c from a body turning at w leaves its
// anchor by c * (w * dt)^2 / 2 a step, outwards. The position solve that follows takes back a fifth
// of what is left (the backend's Baumgarte factor, 0.2) in each of its two iterations, so what is
// left after a step is 0.64 of (what was + what was added), which settles at 0.64 / 0.36 = 1.78
// times the step's own error. Every bound below is that arithmetic on the case's own numbers.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <cmath>
#include <span>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

constexpr f64 k_gravity = 9.81;
// What the position solve leaves of an error in one step, and what a constant error a step
// settles at (above).
constexpr f64 k_left_after_step = 0.8 * 0.8;
constexpr f64 k_settled = k_left_after_step / (1.0 - k_left_after_step);

// How far a point `arm` metres from a body's centre strays in one step at `speed` rad/s.
f64 step_error(f64 arm, f64 speed, f64 dt) { return arm * (speed * dt) * (speed * dt) / 2.0; }

WorldOptions floating_options() {
  WorldOptions options = small_world_options();
  options.gravity = Vec3::zero();
  return options;
}

// A dynamic body that nothing slows and that never sleeps, so what a case measures is the joint.
BodyId add_free_body(World& world, ShapeId shape, WorldPos position, f32 mass = 1.0f) {
  BodyDesc desc;
  desc.shape = shape;
  desc.transform.position = position;
  desc.mass = mass;
  desc.linear_damping = 0.0f;
  desc.angular_damping = 0.0f;
  desc.allow_sleeping = false;
  BodyId body;
  REQUIRE(world.create_body(desc, body) == Status::Ok);
  return body;
}

ShapeId add_box_shape(World& world, Vec3 half_extent) {
  ShapeId shape;
  REQUIRE(world.create_box(half_extent, shape) == Status::Ok);
  return shape;
}

ShapeId add_sphere_shape(World& world, f32 radius) {
  ShapeId shape;
  REQUIRE(world.create_sphere(radius, shape) == Status::Ok);
  return shape;
}

// A point of a body's own frame, in the world.
WorldPos point_of(const World& world, BodyId body, Vec3 local) {
  BodyTransform transform;
  REQUIRE(world.body_transform(body, transform));
  return transform.position + DVec3{rotate(transform.rotation, local)};
}

f32 angle_of(const World& world, ConstraintId hinge) {
  f32 angle = 0.0f;
  REQUIRE(world.hinge_angle(hinge, angle));
  return angle;
}

f32 offset_of(const World& world, ConstraintId slider) {
  f32 offset = 0.0f;
  REQUIRE(world.slider_offset(slider, offset));
  return offset;
}

// The rod of the hinge cases: a metre long, held at its left end, turning about z.
constexpr Vec3 k_rod_half{0.5f, 0.05f, 0.05f};
constexpr Vec3 k_rod_end{-0.5f, 0.0f, 0.0f};

HingeConstraintDesc rod_hinge(BodyId rod, WorldPos anchor) {
  HingeConstraintDesc desc;
  desc.ends.a = rod;
  desc.ends.anchor_a = k_rod_end;
  desc.ends.world_anchor = anchor;
  desc.axis_a = Vec3::unit_z();
  desc.axis_b = Vec3::unit_z();
  return desc;
}

struct RodRun {
  f64 worst_slop = 0.0;    // the furthest the held end was from its anchor, metres
  f64 lowest = 0.0;        // the lowest the rod's centre came, from the anchor
  f32 angle_early = 0.0f;  // the hinge's angle a sixth of a second in
  Vec3 last_position{};    // the rod's centre at the end, in the site's frame
  Quat last_rotation{};
};

// The rod let go level and left to swing for `steps`, at a site.
RodRun swing_rod(WorldPos site, u32 steps) {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const ShapeId shape = add_box_shape(world, k_rod_half);
  // Whole 1024ths, so the anchor is the same place at every site, and not whole 32nds, which is
  // all a float can say of a coordinate at 420 km.
  const WorldPos anchor = site + DVec3{307.0 / 1024.0, 5.0 + 211.0 / 1024.0, 0.0};
  const BodyId rod = add_free_body(world, shape, anchor + DVec3{0.5, 0.0, 0.0});
  ConstraintId hinge;
  REQUIRE(world.create_constraint(rod_hinge(rod, anchor), hinge) == Status::Ok);

  RodRun run;
  for (u32 i = 0; i < steps; ++i) {
    REQUIRE(world.step() == Status::Ok);
    const f64 slop = length(point_of(world, rod, k_rod_end) - anchor);
    if (slop > run.worst_slop) run.worst_slop = slop;
    BodyTransform transform;
    REQUIRE(world.body_transform(rod, transform));
    const f64 height = (transform.position - anchor).y;
    if (height < run.lowest) run.lowest = height;
    if (i == 9) run.angle_early = angle_of(world, hinge);
  }
  BodyTransform transform;
  REQUIRE(world.body_transform(rod, transform));
  run.last_position = local_of(transform.position, site);
  run.last_rotation = transform.rotation;
  return run;
}

// The most the rod's held end may stand off its anchor. A uniform rod let go level passes the
// bottom at sqrt(3 g / l); the step adds gravity before it moves, so the speed runs ahead of the
// fall by at most one step's worth of the greatest angular acceleration, 3 g / (2 l).
f64 rod_slop_bound(f64 dt) {
  const f64 fastest = std::sqrt(3.0 * k_gravity) + 1.5 * k_gravity * dt;
  return k_settled * step_error(0.5, fastest, dt);
}

}  // namespace

TEST_CASE("physics: a pendulum on a rod keeps the period of its length") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  constexpr f64 k_swing = 0.05;  // rad, let go at rest

  // Held at its centre of mass, the ball feels no torque and is a point on a one-metre rod.
  const ShapeId ball_shape = add_sphere_shape(world, 0.1f);
  const WorldPos anchor{0.0, 3.0, 0.0};
  const BodyId ball = add_free_body(
      world, ball_shape, anchor + DVec3{std::sin(k_swing), -std::cos(k_swing), 0.0});
  DistanceConstraintDesc rod;
  rod.ends.a = ball;
  rod.ends.world_anchor = anchor;
  rod.min_distance = 1.0f;
  rod.max_distance = 1.0f;
  ConstraintId id;
  REQUIRE(world.create_constraint(rod, id) == Status::Ok);

  // Ten whole periods between the first pass through the bottom and the twenty-first.
  constexpr u32 k_passes = 21;
  f64 first_pass = 0.0;
  f64 last_pass = 0.0;
  u32 passes = 0;
  f64 before = std::sin(k_swing);
  for (u32 step = 1; step <= 1600 && passes < k_passes; ++step) {
    REQUIRE(world.step() == Status::Ok);
    BodyTransform transform;
    REQUIRE(world.body_transform(ball, transform));
    const f64 now = transform.position.x;
    if ((before > 0.0) != (now > 0.0)) {
      // The motion is straight to third order where it passes the bottom, so a line finds the pass.
      const f64 at = (static_cast<f64>(step - 1) + before / (before - now)) * dt;
      if (passes == 0) first_pass = at;
      last_pass = at;
      ++passes;
    }
    before = now;
  }
  REQUIRE(passes == k_passes);

  const f64 omega = std::sqrt(k_gravity);
  const f64 expected = 2.0 * 3.14159265358979323846 / omega;
  const f64 measured = (last_pass - first_pass) / 10.0;
  // Two effects the formula leaves out: a swing this wide takes longer by its amplitude squared
  // over 16, and the step's integrator is quicker by (w dt)^2 / 24. They pull opposite ways, and
  // twice their sum is allowed.
  const f64 allowed = 2.0 * (k_swing * k_swing / 16.0 + (omega * dt) * (omega * dt) / 24.0);
  INFO("period " << measured << " s, formula " << expected << " s, allowed " << allowed);
  CHECK(std::abs(measured / expected - 1.0) <= allowed);
}

TEST_CASE("physics: a hinge holds its anchor while a rod swings on it") {
  const RodRun run = swing_rod(WorldPos::origin(), 600);
  const f64 allowed = rod_slop_bound(1.0 / 60.0);
  MESSAGE("worst slop " << run.worst_slop * 1000.0 << " mm of " << allowed * 1000.0);
  CHECK(run.worst_slop <= allowed);
  // It did swing: the centre hung half a metre under the anchor, and the angle's sign is the
  // axis's (about +z a rod falling from +x turns the other way).
  CHECK(run.lowest < -0.49);
  CHECK(run.angle_early < -0.05f);
}

TEST_CASE("physics: a hinge far from the origin holds as one beside it") {
  const RodRun here = swing_rod(k_sites[0], 600);
  const RodRun there = swing_rod(k_sites[1], 600);
  const f64 allowed = rod_slop_bound(1.0 / 60.0);
  INFO("slop here " << here.worst_slop << " m, there " << there.worst_slop << " m");
  CHECK(there.worst_slop <= allowed);
  // The bound every far case on the page is held to: positions step by 58 pm there, and a rod's
  // swing does not magnify it.
  const f64 apart = length(DVec3{there.last_position} - DVec3{here.last_position});
  MESSAGE("after 600 steps the two rods are " << apart * 1000.0 << " mm apart");
  CHECK(apart <= 1.0e-4);
  CHECK(std::abs(std::abs(static_cast<f64>(dot(here.last_rotation, there.last_rotation))) - 1.0) <=
        1.0e-6);
}

TEST_CASE("physics: a hinge's limits hold at both ends") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  const ShapeId shape = add_box_shape(world, k_rod_half);
  const WorldPos anchor{0.0, 2.0, 0.0};
  const BodyId rod = add_free_body(world, shape, anchor + DVec3{0.5, 0.0, 0.0});
  HingeConstraintDesc desc = rod_hinge(rod, anchor);
  desc.min_angle = -0.5f;
  desc.max_angle = 0.75f;
  ConstraintId hinge;
  REQUIRE(world.create_constraint(desc, hinge) == Status::Ok);

  constexpr f32 k_speed = 3.0f;  // rad/s
  // A limit is seen once it is passed, so the rod may pass it by one step's turn.
  const f32 overshoot = static_cast<f32>(static_cast<f64>(k_speed) * dt) + 1.0e-4f;
  // Turning about the anchor, the centre moves at w x r, r the rod's own half.
  //
  // **A motor presses the rod onto its limit.** Thrown free, the rod comes off it again at a
  // twentieth of its speed: the backend starts a step from the last one's impulses, and the blow is
  // not resolved in one step's iterations (physics.md, "How well a joint holds"). The motor's speed
  // is the throw's, so it adds nothing before the limit, and it would carry the rod far past the
  // limit in these steps if the limit let it. What is not shown is a free throw coming to rest.
  const auto turn = [&](f32 speed) {
    MotorDesc press;
    press.mode = MotorMode::Velocity;
    press.target = speed;
    press.max_force = 1.0f;
    REQUIRE(world.set_motor(hinge, press) == Status::Ok);
    BodyTransform transform;
    REQUIRE(world.body_transform(rod, transform));
    const Vec3 arm = rotate(transform.rotation, -k_rod_end);
    const Vec3 spin = Vec3(0.0f, 0.0f, speed);
    REQUIRE(world.set_body_velocities(rod, cross(spin, arm), spin));
    f32 lowest = angle_of(world, hinge);
    f32 highest = lowest;
    // The widest sweep is 1.25 rad, 25 steps. The limit and the held point pull against each other,
    // so what is left of an error is about 0.947 of it a step and not 0.64: the 155 steps that
    // follow leave 2e-4 of the overshoot.
    for (u32 i = 0; i < 180; ++i) {
      REQUIRE(world.step() == Status::Ok);
      const f32 angle = angle_of(world, hinge);
      lowest = angle < lowest ? angle : lowest;
      highest = angle > highest ? angle : highest;
    }
    CHECK(lowest >= desc.min_angle - overshoot);
    CHECK(highest <= desc.max_angle + overshoot);
    MESSAGE("turned at " << speed << " rad/s: " << lowest << " to " << highest << ", at rest "
                         << angle_of(world, hinge));
  };

  turn(k_speed);
  CHECK(std::abs(angle_of(world, hinge) - desc.max_angle) <= 1.0e-4f);
  turn(-k_speed);
  CHECK(std::abs(angle_of(world, hinge) - desc.min_angle) <= 1.0e-4f);
}

TEST_CASE("physics: a motor reaches its speed, and one too weak does not") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  // A ball of 10 kg and half a metre has an inertia of 0.4 * 10 * 0.25 = 1 kg m^2 about any axis,
  // so a torque of T newton metres adds T * dt rad/s a step and nothing else does.
  const ShapeId shape = add_sphere_shape(world, 0.5f);
  const BodyId strong = add_free_body(world, shape, WorldPos{0.0, 2.0, 0.0}, 10.0f);
  const BodyId weak = add_free_body(world, shape, WorldPos{4.0, 2.0, 0.0}, 10.0f);
  const auto wheel = [&](BodyId body, f64 x, f32 torque) {
    HingeConstraintDesc desc;
    desc.ends.a = body;
    desc.ends.world_anchor = WorldPos{x, 2.0, 0.0};
    desc.axis_a = Vec3::unit_z();
    desc.axis_b = Vec3::unit_z();
    desc.motor.mode = MotorMode::Velocity;
    desc.motor.target = 2.0f;
    desc.motor.max_force = torque;
    ConstraintId id;
    REQUIRE(world.create_constraint(desc, id) == Status::Ok);
    return id;
  };
  const ConstraintId strong_hinge = wheel(strong, 0.0, 10.0f);
  const ConstraintId weak_hinge = wheel(weak, 4.0, 1.0f);

  constexpr u32 k_steps = 60;
  step_n(world, k_steps);
  Vec3 strong_spin;
  Vec3 weak_spin;
  REQUIRE(world.body_angular_velocity(strong, strong_spin));
  REQUIRE(world.body_angular_velocity(weak, weak_spin));
  // Sixty float additions, each good to a few parts in ten million.
  CHECK(std::abs(strong_spin.z - 2.0f) <= 1.0e-4f);
  CHECK(std::abs(weak_spin.z - static_cast<f32>(k_steps * dt)) <= 1.0e-4f);
  CHECK(weak_spin.z < 1.1f);

  // Off, the wheel coasts.
  REQUIRE(world.set_motor(strong_hinge, MotorDesc{}) == Status::Ok);
  step_n(world, 30);
  REQUIRE(world.body_angular_velocity(strong, strong_spin));
  CHECK(std::abs(strong_spin.z - 2.0f) <= 1.0e-4f);

  // A position motor at 2 Hz and critical damping: what is left of the way after t seconds is
  // (1 + w t) e^(-w t), w = 12.6 rad/s, which after three seconds is nothing a float can hold.
  MotorDesc servo;
  servo.mode = MotorMode::Position;
  servo.target = 0.5f;
  servo.max_force = 1.0e4f;
  REQUIRE(world.set_motor(weak_hinge, servo) == Status::Ok);
  step_n(world, 180);
  CHECK(std::abs(angle_of(world, weak_hinge) - 0.5f) <= 1.0e-3f);

  // A motor that is on and may push with nothing is a mistake, not a motor.
  MotorDesc inert;
  inert.mode = MotorMode::Velocity;
  inert.target = 1.0f;
  CHECK(world.set_motor(weak_hinge, inert) == Status::InvalidArgument);
}

TEST_CASE("physics: a slider reads how far it has gone and stops at its limits") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);  // gravity on: the rail carries it
  const f64 dt = static_cast<f64>(world.step_seconds());
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const WorldPos anchor{0.0, 3.0, 0.0};
  const BodyId body = add_free_body(world, shape, anchor);
  SliderConstraintDesc desc;
  desc.ends.a = body;
  desc.ends.world_anchor = anchor;
  desc.min_offset = -0.25f;
  desc.max_offset = 0.5f;
  ConstraintId slider;
  REQUIRE(world.create_constraint(desc, slider) == Status::Ok);
  CHECK(offset_of(world, slider) == 0.0f);

  constexpr f32 k_speed = 1.0f;  // m/s along the rail
  const f32 overshoot = static_cast<f32>(static_cast<f64>(k_speed) * dt) + 1.0e-4f;
  const auto push = [&](f32 speed) {
    REQUIRE(world.set_body_velocities(body, Vec3(speed, 0.0f, 0.0f), Vec3::zero()));
    // The longest run is 0.75 m, 45 steps.
    for (u32 i = 0; i < 90; ++i) {
      REQUIRE(world.step() == Status::Ok);
      const Vec3 at = local_of(point_of(world, body, Vec3::zero()), anchor);
      const f32 offset = offset_of(world, slider);
      // The rail is straight, so nothing but rounding takes the body off it.
      CHECK(std::abs(offset - at.x) <= 1.0e-5f);
      CHECK(std::abs(at.y) <= 1.0e-4f);
      CHECK(offset >= desc.min_offset - overshoot);
      CHECK(offset <= desc.max_offset + overshoot);
    }
  };
  push(k_speed);
  CHECK(std::abs(offset_of(world, slider) - desc.max_offset) <= 1.0e-4f);
  push(-k_speed);
  CHECK(std::abs(offset_of(world, slider) - desc.min_offset) <= 1.0e-4f);

  // Each reading belongs to its own kind.
  f32 unread = 7.0f;
  CHECK_FALSE(world.hinge_angle(slider, unread));
  CHECK(unread == 7.0f);
}

TEST_CASE("physics: a welded pair moves as one body") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const BodyId a = add_free_body(world, shape, WorldPos{-0.5, 2.0, 0.0});
  const BodyId b = add_free_body(world, shape, WorldPos{0.5, 2.0, 0.0});
  FixedConstraintDesc desc;
  desc.ends.a = a;
  desc.ends.b = b;
  desc.ends.anchor_a = Vec3(0.5f, 0.0f, 0.0f);
  desc.ends.anchor_b = Vec3(-0.5f, 0.0f, 0.0f);
  ConstraintId weld;
  REQUIRE(world.create_constraint(desc, weld) == Status::Ok);

  // Thrown as one body would be: drifting, and turning a radian a second about the middle. Apart,
  // the two would be 1.4 m from each other after the first second.
  constexpr f32 k_spin = 1.0f;
  const Vec3 spin = Vec3(0.0f, 0.0f, k_spin);
  const Vec3 drift = Vec3(0.3f, 0.0f, 0.0f);
  const Vec3 arm = Vec3(0.5f, 0.0f, 0.0f);
  REQUIRE(world.set_body_velocities(a, drift + cross(spin, -arm), spin));
  REQUIRE(world.set_body_velocities(b, drift + cross(spin, arm), spin));

  // A second pair, one of it spinning about the line between the two and the other still. That line
  // is through both centres and the weld, so nothing moves off it: only a joint that locks rotation
  // sees this at all. Equal boxes share the spin, half each; free of each other in rotation, they
  // would turn 2 rad apart every second.
  const BodyId c = add_free_body(world, shape, WorldPos{-0.5, 8.0, 0.0});
  const BodyId d = add_free_body(world, shape, WorldPos{0.5, 8.0, 0.0});
  desc.ends.a = c;
  desc.ends.b = d;
  ConstraintId lock;
  REQUIRE(world.create_constraint(desc, lock) == Status::Ok);
  REQUIRE(world.set_body_velocities(c, Vec3::zero(), Vec3(2.0f, 0.0f, 0.0f)));

  // Both ends stray outwards at once, so the two errors add.
  const f64 allowed = k_settled * 2.0 * step_error(0.5, static_cast<f64>(k_spin), dt) + 1.0e-6;
  f64 worst = 0.0;
  f32 worst_turn = 0.0f;
  f32 worst_twist = 0.0f;
  // The sine of half the turn from one body to the other.
  const auto turn_between = [&](BodyId from, BodyId to) {
    BodyTransform at_from;
    BodyTransform at_to;
    REQUIRE(world.body_transform(from, at_from));
    REQUIRE(world.body_transform(to, at_to));
    const Quat turn = conjugate(at_from.rotation) * at_to.rotation;
    return length(Vec3(turn.x, turn.y, turn.z));
  };
  for (u32 i = 0; i < 300; ++i) {
    REQUIRE(world.step() == Status::Ok);
    const DVec3 gap =
        point_of(world, a, desc.ends.anchor_a) - point_of(world, b, desc.ends.anchor_b);
    const f64 apart = length(gap);
    worst = apart > worst ? apart : worst;
    worst_turn = std::fmax(worst_turn, turn_between(a, b));
    worst_twist = std::fmax(worst_twist, turn_between(c, d));
  }
  MESSAGE("worst gap " << worst * 1000.0 << " mm of " << allowed * 1000.0 << ", worst turn "
                       << worst_turn << ", worst twist " << worst_twist);
  CHECK(worst <= allowed);
  // The pull is along the line between the centres and turns neither.
  CHECK(worst_turn <= 1.0e-4f);
  CHECK(worst_twist <= 1.0e-4f);
  Vec3 spin_c;
  Vec3 spin_d;
  REQUIRE(world.body_angular_velocity(c, spin_c));
  REQUIRE(world.body_angular_velocity(d, spin_d));
  CHECK(std::abs(spin_c.x - 1.0f) <= 1.0e-4f);
  CHECK(std::abs(spin_d.x - 1.0f) <= 1.0e-4f);
}

// Every other body here is a box or a ball with its centre of mass at its own origin, where an
// anchor given from the one and an anchor given from the other are the same number. This one is two
// equal boxes at x = 0 and x = 2 of its frame, so its centre of mass is midway, at x = 1: an anchor
// at the frame's origin is one metre from it, and a joint that took the anchor from the centre of
// mass would hold the point at x = 1 instead and leave the origin a metre from where it belongs.
TEST_CASE("physics: an anchor is held on a body whose centre of mass is not its origin") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  const ShapeId box = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  CompoundChild ends[2];
  ends[0].shape = box;
  ends[1].shape = box;
  ends[1].transform.position = Vec3(2.0f, 0.0f, 0.0f);
  ShapeId bar_shape;
  REQUIRE(world.create_compound(std::span<const CompoundChild>(ends, 2), bar_shape) == Status::Ok);

  // As a constraint's `a`: hinged to the world at its own origin and turning a radian a second
  // about it, so its centre moves at w x r = (0, 1, 0).
  const WorldPos pivot{0.0, 2.0, 0.0};
  const BodyId turning = add_free_body(world, bar_shape, pivot);
  HingeConstraintDesc pin;
  pin.ends.a = turning;
  pin.ends.world_anchor = pivot;
  pin.axis_a = Vec3::unit_z();
  pin.axis_b = Vec3::unit_z();
  ConstraintId hinge;
  REQUIRE(world.create_constraint(pin, hinge) == Status::Ok);
  REQUIRE(world.set_body_velocities(turning, Vec3(0.0f, 1.0f, 0.0f), Vec3(0.0f, 0.0f, 1.0f)));

  // As a constraint's `b`: a box welded a metre along z from the bar's own origin, both at rest.
  const WorldPos still{10.0, 2.0, 0.0};
  const BodyId resting = add_free_body(world, bar_shape, still);
  const BodyId block = add_free_body(world, box, still + DVec3{0.0, 0.0, 1.0});
  FixedConstraintDesc weld_desc;
  weld_desc.ends.a = block;
  weld_desc.ends.b = resting;
  weld_desc.ends.anchor_a = Vec3(0.0f, 0.0f, -1.0f);
  ConstraintId weld;
  REQUIRE(world.create_constraint(weld_desc, weld) == Status::Ok);

  f64 worst_turning = 0.0;
  f64 worst_resting = 0.0;
  for (u32 i = 0; i < 120; ++i) {
    REQUIRE(world.step() == Status::Ok);
    const f64 off = length(point_of(world, turning, Vec3::zero()) - pivot);
    const f64 gap = length(point_of(world, block, weld_desc.ends.anchor_a) -
                           point_of(world, resting, Vec3::zero()));
    worst_turning = off > worst_turning ? off : worst_turning;
    worst_resting = gap > worst_resting ? gap : worst_resting;
  }
  // The arm is the metre from the centre of mass to the pivot: 1.78 * 1 * (1/60)^2 / 2 = 0.25 mm.
  // Twice that is allowed, since the mistake this looks for is a metre and not a fraction of it.
  const f64 allowed = 2.0 * k_settled * step_error(1.0, 1.0, dt);
  MESSAGE("worst slop " << worst_turning * 1000.0 << " mm of " << allowed * 1000.0
                        << ", at rest " << worst_resting * 1000.0 << " mm");
  CHECK(worst_turning <= allowed);
  // Made where it holds and pushed by nothing, the other pair has only rounding to show.
  CHECK(worst_resting <= 1.0e-5);
}

TEST_CASE("physics: destroying a body destroys its constraints and no others") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const BodyId left = add_free_body(world, shape, WorldPos{-1.0, 5.0, 0.0});
  const BodyId middle = add_free_body(world, shape, WorldPos{0.0, 5.0, 0.0});
  const BodyId right = add_free_body(world, shape, WorldPos{1.0, 5.0, 0.0});

  HingeConstraintDesc hinge_desc;
  hinge_desc.ends.a = left;
  hinge_desc.ends.b = middle;
  hinge_desc.ends.anchor_a = Vec3(0.5f, 0.0f, 0.0f);
  hinge_desc.ends.anchor_b = Vec3(-0.5f, 0.0f, 0.0f);
  ConstraintId hinge;
  REQUIRE(world.create_constraint(hinge_desc, hinge) == Status::Ok);
  DistanceConstraintDesc outer_desc;
  outer_desc.ends.a = left;
  outer_desc.ends.b = right;
  outer_desc.max_distance = 3.0f;
  ConstraintId outer;
  REQUIRE(world.create_constraint(outer_desc, outer) == Status::Ok);
  // The body to go is this one's `a` and the hinge's `b`: its list runs through both roles.
  FixedConstraintDesc weld_desc;
  weld_desc.ends.a = middle;
  weld_desc.ends.b = right;
  weld_desc.ends.anchor_a = Vec3(0.5f, 0.0f, 0.0f);
  weld_desc.ends.anchor_b = Vec3(-0.5f, 0.0f, 0.0f);
  ConstraintId weld;
  REQUIRE(world.create_constraint(weld_desc, weld) == Status::Ok);
  REQUIRE(world.constraint_count() == 3);
  step_n(world, 5);

  REQUIRE(world.destroy_body(middle));
  CHECK(world.constraint_count() == 1);
  CHECK_FALSE(world.contains(hinge));
  CHECK_FALSE(world.contains(weld));
  CHECK(world.contains(outer));
  f32 unread = 7.0f;
  CHECK_FALSE(world.hinge_angle(hinge, unread));
  CHECK_FALSE(world.set_constraint_enabled(weld, false));
  CHECK_FALSE(world.destroy_constraint(hinge));
  CHECK(world.set_motor(hinge, MotorDesc{}) == Status::NotFound);
  step_n(world, 30);

  // A handle that is stale stays so when its slot is used again.
  DistanceConstraintDesc again = outer_desc;
  ConstraintId fresh;
  REQUIRE(world.create_constraint(again, fresh) == Status::Ok);
  CHECK(fresh != hinge);
  CHECK(fresh != weld);
  CHECK_FALSE(world.contains(hinge));
  // Destroyed by hand, then its body: the list no longer names it.
  CHECK(world.destroy_constraint(outer));
  REQUIRE(world.destroy_body(left));
  CHECK(world.constraint_count() == 0);
  step_n(world, 5);
  // `right` lives on, and the world shuts down with nothing held. A world shut down with a joint
  // to the world in it is every other case's end.
}

// A body's list is found by its slot, and a slot is used again.
TEST_CASE("physics: a body in a destroyed one's slot starts with no constraints") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const BodyId kept = add_free_body(world, shape, WorldPos{0.0, 2.0, 0.0});
  const BodyId first = add_free_body(world, shape, WorldPos{2.0, 2.0, 0.0});
  FixedConstraintDesc held;
  held.ends.a = kept;
  held.ends.world_anchor = WorldPos{0.0, 2.0, 0.0};
  ConstraintId kept_weld;
  REQUIRE(world.create_constraint(held, kept_weld) == Status::Ok);
  DistanceConstraintDesc rope;
  rope.ends.a = first;
  rope.ends.b = kept;
  rope.max_distance = 3.0f;
  ConstraintId first_rope;
  REQUIRE(world.create_constraint(rope, first_rope) == Status::Ok);
  REQUIRE(world.destroy_body(first));
  CHECK_FALSE(world.contains(first_rope));
  CHECK(world.constraint_count() == 1);

  // The new body has no constraint, so destroying it destroys none: not the two that are alive, one
  // of them in the slot the rope had.
  const BodyId second = add_free_body(world, shape, WorldPos{2.0, 2.0, 0.0});
  REQUIRE(second.handle.index == first.handle.index);
  REQUIRE(second != first);
  rope.ends.a = kept;
  rope.ends.b = BodyId{};
  rope.ends.world_anchor = WorldPos{0.0, 4.0, 0.0};
  ConstraintId kept_rope;
  REQUIRE(world.create_constraint(rope, kept_rope) == Status::Ok);
  REQUIRE(world.destroy_body(second));
  CHECK(world.constraint_count() == 2);
  CHECK(world.contains(kept_weld));
  CHECK(world.contains(kept_rope));

  // And one that is given a constraint in that slot has it destroyed with it, alone. A stale id
  // left at the head of the slot's list would be walked through here.
  const BodyId third = add_free_body(world, shape, WorldPos{2.0, 2.0, 0.0});
  REQUIRE(third.handle.index == first.handle.index);
  rope.ends.a = third;
  rope.ends.world_anchor = WorldPos{2.0, 4.0, 0.0};
  ConstraintId third_rope;
  REQUIRE(world.create_constraint(rope, third_rope) == Status::Ok);
  REQUIRE(world.destroy_body(third));
  CHECK_FALSE(world.contains(third_rope));
  CHECK(world.constraint_count() == 2);
  step_n(world, 5);
}

TEST_CASE("physics: letting go of a sleeping body wakes it") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const WorldPos up{0.0, 10.0, 0.0};
  BodyDesc body_desc;
  body_desc.shape = shape;
  body_desc.transform.position = up;
  BodyId body;
  REQUIRE(world.create_body(body_desc, body) == Status::Ok);
  FixedConstraintDesc desc;
  desc.ends.a = body;
  desc.ends.world_anchor = up;
  ConstraintId weld;
  REQUIRE(world.create_constraint(desc, weld) == Status::Ok);

  // Still for the half second the backend asks for, and well past it.
  step_n(world, 120);
  REQUIRE_FALSE(world.body_active(body));
  CHECK(std::abs(position_of(world, body).y - 10.0f) <= 1.0e-3f);

  REQUIRE(world.set_constraint_enabled(weld, false));
  CHECK(world.contains(weld));
  CHECK(world.body_active(body));
  step_n(world, 30);
  // Half a second of falling is 1.2 m.
  CHECK(position_of(world, body).y < 9.0f);
}

TEST_CASE("physics: a full constraint table refuses one more and the world goes on") {
  WorldOptions options = small_world_options();
  options.max_constraints = 2;
  World world;
  REQUIRE(world.init(options) == Status::Ok);
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  ConstraintId ids[3];
  BodyId bodies[3];
  WorldPos anchors[3];
  Status results[3] = {};
  for (u32 i = 0; i < 3; ++i) {
    anchors[i] = WorldPos{2.0 * static_cast<f64>(i), 5.0, 0.0};
    bodies[i] = add_free_body(world, shape, anchors[i] + DVec3{0.5, 0.0, 0.0});
    HingeConstraintDesc desc;
    desc.ends.a = bodies[i];
    desc.ends.anchor_a = k_rod_end;
    desc.ends.world_anchor = anchors[i];
    desc.axis_a = Vec3::unit_z();
    desc.axis_b = Vec3::unit_z();
    CHECK(world.stats().constraints_refused == 0);
    results[i] = world.create_constraint(desc, ids[i]);
  }
  CHECK(results[0] == Status::Ok);
  CHECK(results[1] == Status::Ok);
  CHECK(results[2] == Status::LimitReached);
  CHECK(ids[2].is_null());
  CHECK(world.constraint_count() == 2);
  // Told of whether or not the caller looks at the status.
  CHECK(world.stats().constraints_refused == 1);
  CHECK(world.stats().constraint_count == 2);

  // The two that were taken still hold, and the third body falls: 1.2 m in half a second. A body
  // let go level half a metre from its pivot swings no faster than a point there would, which is
  // sqrt(2 g / r) at the bottom and one step's g / r ahead of it (`rod_slop_bound`).
  const f64 dt = static_cast<f64>(world.step_seconds());
  const f64 fastest = std::sqrt(2.0 * k_gravity / 0.5) + k_gravity / 0.5 * dt;
  const f64 allowed = k_settled * step_error(0.5, fastest, dt);
  for (u32 step = 0; step < 30; ++step) {
    REQUIRE(world.step() == Status::Ok);
    for (u32 i = 0; i < 2; ++i)
      CHECK(length(point_of(world, bodies[i], k_rod_end) - anchors[i]) <= allowed);
  }
  CHECK(position_of(world, bodies[2]).y < 4.0f);

  // Room again, and it is used.
  REQUIRE(world.destroy_constraint(ids[0]));
  const BodyId late = add_free_body(world, shape, WorldPos{8.0, 5.0, 0.0});
  FixedConstraintDesc weld;
  weld.ends.a = late;
  weld.ends.world_anchor = WorldPos{8.0, 5.0, 0.0};
  CHECK(world.create_constraint(weld, ids[2]) == Status::Ok);
  CHECK(world.stats().constraint_count == 2);
  CHECK(world.stats().constraints_refused == 1);
  step_n(world, 5);
}

TEST_CASE("physics: a constraint that makes no sense is refused") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const BodyId ground = add_ground(world);
  const ShapeId shape = add_box_shape(world, Vec3(0.2f, 0.2f, 0.2f));
  const BodyId body = add_free_body(world, shape, WorldPos{0.0, 5.0, 0.0});
  const BodyId gone = add_free_body(world, shape, WorldPos{3.0, 5.0, 0.0});
  REQUIRE(world.destroy_body(gone));
  ConstraintId id;

  FixedConstraintDesc weld;
  CHECK(world.create_constraint(weld, id) == Status::NotFound);  // no `a`
  weld.ends.a = body;
  weld.ends.b = gone;
  CHECK(world.create_constraint(weld, id) == Status::NotFound);  // gone, and not the world
  weld.ends.b = body;
  CHECK(world.create_constraint(weld, id) == Status::InvalidArgument);  // to itself
  weld.ends.b = BodyId{};
  weld.frame_a = Quat(0.0f, 0.0f, 0.0f, 0.0f);
  CHECK(world.create_constraint(weld, id) == Status::InvalidArgument);
  weld.frame_a = Quat::identity();
  weld.ends.a = ground;
  CHECK(world.create_constraint(weld, id) == Status::Unsupported);  // nothing here can move

  DistanceConstraintDesc rope;
  rope.ends.a = body;
  rope.min_distance = 2.0f;
  rope.max_distance = 1.0f;
  CHECK(world.create_constraint(rope, id) == Status::InvalidArgument);
  rope.min_distance = -1.0f;
  CHECK(world.create_constraint(rope, id) == Status::InvalidArgument);

  HingeConstraintDesc hinge;
  hinge.ends.a = body;
  hinge.normal_a = Vec3(0.0f, 2.0f, 0.0f);  // along the axis
  CHECK(world.create_constraint(hinge, id) == Status::InvalidArgument);
  hinge.normal_a = Vec3::unit_x();
  hinge.min_angle = 0.1f;  // leaves out the angle it is made at
  CHECK(world.create_constraint(hinge, id) == Status::InvalidArgument);
  hinge.min_angle = 0.0f;
  hinge.max_angle = 0.0f;  // a weld, which has a kind of its own
  CHECK(world.create_constraint(hinge, id) == Status::InvalidArgument);

  SliderConstraintDesc slider;
  slider.ends.a = body;
  slider.axis_a = Vec3::zero();
  CHECK(world.create_constraint(slider, id) == Status::InvalidArgument);
  slider.axis_a = Vec3::unit_x();
  slider.motor.mode = MotorMode::Velocity;  // and no force
  CHECK(world.create_constraint(slider, id) == Status::InvalidArgument);

  CHECK(id.is_null());
  CHECK(world.constraint_count() == 0);
}
