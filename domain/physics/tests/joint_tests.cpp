// Collision groups, and the three joints that turn more than one way: point, cone and swing-twist.
//
// **Where the tolerances come from.** A limit is seen once it is passed, so a body reaching one at
// w may pass it by one step's turn, w * dt. The velocity it came with is taken away the step after,
// and the position solve brings the overshoot back by a constant share a step. A rod held at its
// end answers slowly, because pushing its angle back moves the held end and the point pushes back:
// by arithmetic on the rods here, 4 % to 6 % a step. So a case waits six seconds, by which nothing
// of an arrival is left, and what remains at rest is the one step's fall, a * dt^2 at the load's
// own acceleration a, that a body off its limit makes before the limit is seen again. Twice that is
// allowed, with a ten-thousandth of a radian for the floats.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <initializer_list>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

constexpr f64 k_gravity = 9.81;
constexpr f64 k_float_slack = 1.0e-4;  // rad

WorldOptions floating_options() {
  WorldOptions options = small_world_options();
  options.gravity = Vec3::zero();
  return options;
}

ShapeId box_shape(World& world, Vec3 half_extent) {
  ShapeId shape;
  REQUIRE(world.create_box(half_extent, shape) == Status::Ok);
  return shape;
}

ShapeId ball_shape(World& world, f32 radius) {
  ShapeId shape;
  REQUIRE(world.create_sphere(radius, shape) == Status::Ok);
  return shape;
}

// A dynamic body that nothing slows and that never sleeps, so what a case measures is the joint.
BodyDesc free_body(ShapeId shape, WorldPos position, f32 mass) {
  BodyDesc desc;
  desc.shape = shape;
  desc.transform.position = position;
  desc.mass = mass;
  desc.linear_damping = 0.0f;
  desc.angular_damping = 0.0f;
  desc.allow_sleeping = false;
  return desc;
}

BodyId add_body(World& world, const BodyDesc& desc) {
  BodyId body;
  REQUIRE(world.create_body(desc, body) == Status::Ok);
  return body;
}

BodyTransform transform_of(const World& world, BodyId body) {
  BodyTransform transform;
  REQUIRE(world.body_transform(body, transform));
  return transform;
}

WorldPos point_of(const World& world, BodyId body, Vec3 local) {
  const BodyTransform transform = transform_of(world, body);
  return transform.position + DVec3{rotate(transform.rotation, local)};
}

Vec3 spin_of(const World& world, BodyId body) {
  Vec3 spin;
  REQUIRE(world.body_angular_velocity(body, spin));
  return spin;
}

bool all_finite(const BodyTransform& t) {
  return std::isfinite(length(t.position - WorldPos::origin())) &&
         std::isfinite(length(t.rotation));
}

// --- a chain ---

constexpr u32 k_links = 8;
constexpr f32 k_pin = 0.15f;   // from a link's centre to the joint at either end, metres
constexpr f32 k_half = 0.05f;  // half a link's thickness; it reaches as far again past its joints
constexpr f64 k_chain_length = 2.0 * 0.15 * k_links;

struct Chain {
  WorldPos anchor{};
  Vec3 along{};
  BodyId links[k_links];
  ConstraintId joints[k_links];
};

// Links of a kilogram laid from `anchor` along the world axis `along`, each held to the one before
// it by a point joint 5 cm inside both, so neighbours overlap by a decimetre. `grouped` puts them
// in one group in which only neighbours pass through each other. `turning` starts the whole of it
// turning about the anchor as one body would.
Chain add_chain(World& world, WorldPos anchor, Vec3 along, bool grouped, Vec3 turning = Vec3{},
                f32 damping = 0.0f) {
  Chain chain;
  chain.anchor = anchor;
  chain.along = along;
  const Vec3 half_extent = Vec3(k_half, k_half, k_half) + abs(along) * k_pin;
  const ShapeId shape = box_shape(world, half_extent);
  for (u32 i = 0; i < k_links; ++i) {
    const Vec3 center = along * (k_pin * static_cast<f32>(2 * i + 1));
    BodyDesc desc = free_body(shape, anchor + DVec3{center}, 1.0f);
    desc.linear_velocity = cross(turning, center);
    desc.angular_velocity = turning;
    desc.linear_damping = damping;
    desc.angular_damping = damping;
    if (grouped) {
      desc.collision_group.id = 1;
      desc.collision_group.part = i;
      desc.collision_group.passes = (1u << (i + 1)) | (i > 0 ? 1u << (i - 1) : 0u);
    }
    chain.links[i] = add_body(world, desc);

    PointConstraintDesc pin;
    pin.ends.a = chain.links[i];
    pin.ends.anchor_a = along * -k_pin;
    if (i == 0) {
      pin.ends.world_anchor = anchor;
    } else {
      pin.ends.b = chain.links[i - 1];
      pin.ends.anchor_b = along * k_pin;
    }
    REQUIRE(world.create_constraint(pin, chain.joints[i]) == Status::Ok);
  }
  return chain;
}

// How far apart the two halves of a link's upper joint stand, metres.
f64 gap_of(const World& world, const Chain& chain, u32 link) {
  const WorldPos held = link == 0 ? chain.anchor
                                  : point_of(world, chain.links[link - 1], chain.along * k_pin);
  return length(point_of(world, chain.links[link], chain.along * -k_pin) - held);
}

// --- a rod on a limit ---

// A metre long and 2 kg, held at its left end and let go level: gravity turns it down about the
// held end with 9.8 N m at first and 9.8 cos(angle) N m where a limit stops it.
constexpr Vec3 k_rod_half{0.5f, 0.05f, 0.05f};
constexpr Vec3 k_rod_end{-0.5f, 0.0f, 0.0f};
constexpr f32 k_rod_mass = 2.0f;
// Its inertia about the held end over its mass, square metres: (l^2 + h^2) / 12 + (l / 2)^2.
constexpr f64 k_rod_inertia = (1.0 + 0.01) / 12.0 + 0.25;

// The turn gravity gives the rod in one step from rest at `angle` below level.
f64 fall_in_a_step(f64 angle, f64 dt) {
  return k_gravity * 0.5 * std::cos(angle) / k_rod_inertia * dt * dt;
}

// The most the rod may pass a limit by when it arrives: the speed it falls to by energy, one step's
// gain on top because the step adds gravity before it moves, for one step.
f64 arrival_overshoot(f64 angle, f64 dt) {
  const f64 fallen = std::sqrt(k_gravity * std::sin(angle) / k_rod_inertia);
  return (fallen + k_gravity * 0.5 / k_rod_inertia * dt) * dt + k_float_slack;
}

struct Held {
  f64 furthest = 0.0;  // the most the angle ever was
  f64 least = 1.0e9;   // and its range over the last second
  f64 most = -1.0e9;
};

// Seven seconds of `read`: six for the arrival to die away, and one that is measured.
template <class Read>
Held settle(World& world, Read read) {
  Held held;
  for (u32 step = 0; step < 420; ++step) {
    REQUIRE(world.step() == Status::Ok);
    const f64 angle = read();
    REQUIRE(std::isfinite(angle));
    held.furthest = angle > held.furthest ? angle : held.furthest;
    if (step < 360) continue;
    held.least = angle < held.least ? angle : held.least;
    held.most = angle > held.most ? angle : held.most;
  }
  return held;
}

f64 swing_of(const World& world, ConstraintId joint) {
  f32 swing = 0.0f;
  f32 twist = 0.0f;
  REQUIRE(world.swing_twist_angles(joint, swing, twist));
  return static_cast<f64>(swing);
}

f64 twist_of(const World& world, ConstraintId joint) {
  f32 swing = 0.0f;
  f32 twist = 0.0f;
  REQUIRE(world.swing_twist_angles(joint, swing, twist));
  return static_cast<f64>(twist);
}

// FNV-1a over the transforms' bytes (a `BodyTransform` has no padding).
u64 hash_of(const Vector<BodyTransform>& transforms) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(transforms.data());
  u64 hash = 0xCBF29CE484222325ull;
  for (usize i = 0; i < transforms.size() * sizeof(BodyTransform); ++i)
    hash = (hash ^ bytes[i]) * 0x100000001B3ull;
  return hash;
}

}  // namespace

// --- collision groups -------------------------------------------------------------------------

TEST_CASE("physics: a collision group says which of its parts pass through each other") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const ShapeId shape = ball_shape(world, 0.5f);

  struct Pair {
    CollisionGroup a;
    CollisionGroup b;
    bool sensor;
    bool meet;
  };
  constexpr u32 k_all = 0xFFFFFFFFu;
  constexpr u32 k_top = k_max_collision_group;
  const Pair pairs[] = {
      {{}, {}, false, true},                                  // neither is in one
      {{7, 0, k_all}, {}, false, true},                       // one is
      {{}, {7, 0, k_all}, false, true},                       // the other is
      {{7, 0, k_all}, {7, 0, k_all}, false, false},           // one group, by its id alone
      {{7, 0, k_all}, {8, 0, k_all}, false, true},            // two groups
      {{7, 1, 1u << 2}, {7, 2, 0}, false, false},             // the first names the second
      {{7, 1, 0}, {7, 2, 1u << 1}, false, false},             // the second names the first
      {{7, 1, 1u << 3}, {7, 2, 1u << 3}, false, true},        // both name a third
      {{7, 1, 1u << 1}, {7, 2, 1u << 2}, false, true},        // each names only itself
      {{7, 31, 0}, {7, 0, 1u << 31}, false, false},           // the last part
      {{k_top, 31, k_all}, {k_top, 31, 0}, false, false},     // the last group
      {{k_top, 31, k_all}, {k_top - 1, 31, 0}, false, true},  // and the one before it
      {{7, 0, k_all}, {7, 0, k_all}, true, false},            // a sensor passes unseen
      {{7, 0, k_all}, {8, 0, k_all}, true, true},             // and is met by another group
  };
  constexpr u32 k_pairs = sizeof(pairs) / sizeof(pairs[0]);
  BodyId a[k_pairs];
  BodyId b[k_pairs];
  for (u32 i = 0; i < k_pairs; ++i) {
    CHECK(groups_collide(pairs[i].a, pairs[i].b) == pairs[i].meet);
    CHECK(groups_collide(pairs[i].b, pairs[i].a) == pairs[i].meet);
    // Half a metre into each other, and five from the next pair.
    const WorldPos at{5.0 * static_cast<f64>(i), 0.0, 0.0};
    BodyDesc desc = free_body(shape, at, 1.0f);
    desc.collision_group = pairs[i].a;
    a[i] = add_body(world, desc);
    desc.transform.position = at + DVec3{0.5, 0.0, 0.0};
    desc.collision_group = pairs[i].b;
    desc.sensor = pairs[i].sensor;
    b[i] = add_body(world, desc);
  }

  REQUIRE(world.step() == Status::Ok);
  u32 met = 0;
  for (u32 i = 0; i < k_pairs; ++i) {
    bool found = false;
    for (const ContactEvent& event : world.contact_events()) {
      if (event.a == a[i] && event.b == b[i]) found = true;
      if (event.a == b[i] && event.b == a[i]) found = true;
    }
    INFO("pair " << i);
    CHECK(found == pairs[i].meet);
    if (pairs[i].meet) ++met;
  }
  // And no pair but those.
  CHECK(world.contact_events().size() == met);

  // A cast asks the layers and no group.
  RayHit hit;
  REQUIRE(world.cast_ray(WorldPos{15.0, 5.0, 0.0}, Vec3(0.0f, -10.0f, 0.0f), hit));
  CHECK(hit.body == a[3]);

  // A group or a part past the last is refused, and in no group neither is read.
  BodyDesc desc = free_body(shape, WorldPos{0.0, 20.0, 0.0}, 1.0f);
  BodyId body;
  desc.collision_group.id = k_max_collision_group + 1;
  CHECK(world.create_body(desc, body) == Status::InvalidArgument);
  desc.collision_group.id = 1;
  desc.collision_group.part = k_collision_parts;
  CHECK(world.create_body(desc, body) == Status::InvalidArgument);
  CHECK(body.is_null());
  desc.collision_group.id = 0;
  CHECK(world.create_body(desc, body) == Status::Ok);
}

TEST_CASE("physics: bodies each in a group of its own move bit for bit as bodies in none") {
  const auto run = [](bool grouped, Vector<BodyTransform>& out) {
    World world;
    REQUIRE(world.init(small_world_options()) == Status::Ok);
    add_ground(world);
    const ShapeId shape = box_shape(world, Vec3(0.25f, 0.25f, 0.25f));
    BodyId bodies[4];
    for (u32 i = 0; i < 4; ++i) {
      // A leaning stack, dropped: every box meets the next, the lowest the ground.
      BodyDesc desc = free_body(
          shape, WorldPos{0.125 * static_cast<f64>(i), 0.5 + 0.625 * static_cast<f64>(i), 0.0},
          1.0f);
      if (grouped) desc.collision_group.id = i + 1;
      bodies[i] = add_body(world, desc);
    }
    u32 events = 0;
    for (u32 step = 0; step < 180; ++step) {
      REQUIRE(world.step() == Status::Ok);
      events += static_cast<u32>(world.contact_events().size());
    }
    for (const BodyId body : bodies)
      out.push_back(transform_of(world, body));
    return events;
  };
  Vector<BodyTransform> none;
  Vector<BodyTransform> own;
  const u32 events_none = run(false, none);
  const u32 events_own = run(true, own);
  REQUIRE(events_none > 0);
  CHECK(events_own == events_none);
  REQUIRE(none.size() == own.size());
  for (usize i = 0; i < none.size(); ++i)
    CHECK(none[i] == own[i]);
}

TEST_CASE("physics: a chain of grouped links hangs and does not fight itself") {
  // What the group is for: without one, neighbours that overlap at their joint push each other
  // apart every step.
  {
    World world;
    REQUIRE(world.init(small_world_options()) == Status::Ok);
    add_chain(world, WorldPos{0.0, 5.0, 0.0}, Vec3(0.0f, -1.0f, 0.0f), false);
    REQUIRE(world.step() == Status::Ok);
    REQUIRE(world.contact_events().size() == k_links - 1);
  }

  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  // Hung straight and started turning as one at a radian a second, with a damping of 2 a second on
  // every body. Damping in proportion to mass slows every way the chain can swing alike, by e^-t,
  // since its slowest (1.2 sqrt(g / l), 2.4 rad/s) is quicker than that; so twenty seconds leave
  // e^-20 of a swing that starts below half a radian, a few nanometres. What is slower is a gap
  // between two links, which the position solve takes back at about 0.7 % a step at the chain's
  // length: 1200 steps leave a three-thousandth of the millimetres the swing opens.
  const Chain chain = add_chain(world, WorldPos{0.0, 5.0, 0.0}, Vec3(0.0f, -1.0f, 0.0f), true,
                                Vec3(0.0f, 0.0f, 1.0f), 2.0f);
  u64 events = 0;
  f64 widest = 0.0;
  f64 aside = 0.0;
  for (u32 step = 0; step < 1200; ++step) {
    REQUIRE(world.step() == Status::Ok);
    events += world.contact_events().size();
    for (u32 i = 0; i < k_links; ++i) {
      REQUIRE(all_finite(transform_of(world, chain.links[i])));
      const f64 gap = gap_of(world, chain, i);
      widest = gap > widest ? gap : widest;
    }
    const f64 x = point_of(world, chain.links[k_links - 1], chain.along * k_pin).x;
    aside = x > aside ? x : aside;
  }
  CHECK(events == 0);
  // It did swing.
  CHECK(aside > 0.1);

  f64 left = 0.0;
  for (u32 i = 0; i < k_links; ++i) {
    const f64 gap = gap_of(world, chain, i);
    left = gap > left ? gap : left;
    Vec3 velocity;
    REQUIRE(world.body_linear_velocity(chain.links[i], velocity));
    CHECK(length(velocity) <= 1.0e-3f);
  }
  const WorldPos tip = point_of(world, chain.links[k_links - 1], chain.along * k_pin);
  const f64 off = length(tip - (chain.anchor + DVec3{0.0, -k_chain_length, 0.0}));
  MESSAGE("widest gap " << widest * 1000.0 << " mm, at rest " << left * 1000.0 << " mm, the tip "
                        << off * 1000.0 << " mm from below the anchor");
  CHECK(left <= 1.0e-4);
  CHECK(off <= 1.0e-3);

  // A link takes both its joints with it.
  REQUIRE(world.constraint_count() == k_links);
  REQUIRE(world.destroy_body(chain.links[3]));
  CHECK(world.constraint_count() == k_links - 2);
  step_n(world, 5);
}

// --- the joints -------------------------------------------------------------------------------

TEST_CASE("physics: a point joint holds a place and leaves all turning free") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const WorldPos anchor{0.0, 5.0, 0.0};
  BodyDesc desc = free_body(ball_shape(world, 0.5f), anchor, 10.0f);
  desc.angular_velocity = Vec3(1.0f, 2.0f, 3.0f);
  const BodyId ball = add_body(world, desc);
  PointConstraintDesc pin;
  pin.ends.a = ball;
  pin.ends.world_anchor = anchor;
  ConstraintId joint;
  REQUIRE(world.create_constraint(pin, joint) == Status::Ok);
  step_n(world, 120);
  // Held at its centre, it carries its weight and no torque.
  CHECK(length(transform_of(world, ball).position - anchor) <= 1.0e-4);
  CHECK(length(spin_of(world, ball) - desc.angular_velocity) <= 1.0e-4f);

  // Let go, it falls: 1.2 m in half a second.
  REQUIRE(world.set_constraint_enabled(joint, false));
  step_n(world, 30);
  CHECK((transform_of(world, ball).position - anchor).y < -1.0);
}

TEST_CASE("physics: a cone's limit holds a rod's weight") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  const WorldPos anchor{0.0, 5.0, 0.0};
  const BodyId rod = add_body(world, free_body(box_shape(world, k_rod_half),
                                               anchor + DVec3{0.5, 0.0, 0.0}, k_rod_mass));
  ConeConstraintDesc desc;
  desc.ends.a = rod;
  desc.ends.anchor_a = k_rod_end;
  desc.ends.world_anchor = anchor;
  desc.half_angle = 0.5f;
  ConstraintId joint;
  REQUIRE(world.create_constraint(desc, joint) == Status::Ok);

  // It holds 8.6 N m there.
  const f64 limit = static_cast<f64>(desc.half_angle);
  const Held held = settle(world, [&] {
    const DVec3 axis{rotate(transform_of(world, rod).rotation, Vec3::unit_x())};
    return std::atan2(std::sqrt(axis.y * axis.y + axis.z * axis.z), axis.x);
  });
  MESSAGE("cone of " << limit << " rad: reached " << held.furthest << ", rests in " << held.least
                     << " to " << held.most);
  CHECK(held.furthest <= limit + arrival_overshoot(limit, dt));
  const f64 allowed = 2.0 * fall_in_a_step(limit, dt) + k_float_slack;
  CHECK(held.least >= limit - allowed);
  CHECK(held.most <= limit + allowed);
  // Down, and not some other way out of the cone.
  CHECK(position_of(world, rod).y < 4.8f);
}

TEST_CASE("physics: a swing-twist joint limits the lean by its direction") {
  // The same rod twice: with the joint's normal upright it leans away from the normal, and with the
  // normal level it leans to the side.
  for (const bool upright : {true, false}) {
    World world;
    REQUIRE(world.init(small_world_options()) == Status::Ok);
    const f64 dt = static_cast<f64>(world.step_seconds());
    const WorldPos anchor{0.0, 5.0, 0.0};
    const BodyId rod = add_body(world, free_body(box_shape(world, k_rod_half),
                                                 anchor + DVec3{0.5, 0.0, 0.0}, k_rod_mass));
    SwingTwistConstraintDesc desc;
    desc.ends.a = rod;
    desc.ends.anchor_a = k_rod_end;
    desc.ends.world_anchor = anchor;
    desc.normal_a = upright ? Vec3::unit_y() : Vec3::unit_z();
    desc.normal_b = desc.normal_a;
    desc.swing_to_normal = 0.3f;
    desc.swing_to_side = 0.6f;
    ConstraintId joint;
    REQUIRE(world.create_constraint(desc, joint) == Status::Ok);

    const f64 limit = static_cast<f64>(upright ? desc.swing_to_normal : desc.swing_to_side);
    const Held held = settle(world, [&] { return swing_of(world, joint); });
    INFO("limit " << limit << " rad, normal upright " << upright);
    MESSAGE("reached " << held.furthest << ", rests in " << held.least << " to " << held.most);
    CHECK(held.furthest <= limit + arrival_overshoot(limit, dt));
    const f64 allowed = 2.0 * fall_in_a_step(limit, dt) + k_float_slack;
    CHECK(held.least >= limit - allowed);
    CHECK(held.most <= limit + allowed);
    CHECK(position_of(world, rod).y < 4.9f);
    // Nothing turned it about itself.
    CHECK(std::abs(twist_of(world, joint)) <= 1.0e-3);
  }
}

TEST_CASE("physics: a swing-twist joint's twist limit holds a rod's weight") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const f64 dt = static_cast<f64>(world.step_seconds());
  const WorldPos anchor{0.0, 5.0, 0.0};
  // The rod lies along +z and the twist axis is x, across it, so its weight is a twist: +z falling
  // to -y is a positive turn about +x.
  const Vec3 half_extent(k_rod_half.y, k_rod_half.z, k_rod_half.x);
  const BodyId rod = add_body(world, free_body(box_shape(world, half_extent),
                                               anchor + DVec3{0.0, 0.0, 0.5}, k_rod_mass));
  SwingTwistConstraintDesc desc;
  desc.ends.a = rod;
  desc.ends.anchor_a = Vec3(0.0f, 0.0f, -0.5f);
  desc.ends.world_anchor = anchor;
  desc.swing_to_normal = 0.0f;
  desc.swing_to_side = 0.0f;
  desc.min_twist = -0.2f;
  desc.max_twist = 0.4f;
  ConstraintId joint;
  REQUIRE(world.create_constraint(desc, joint) == Status::Ok);

  // It holds 9.0 N m there.
  const f64 limit = static_cast<f64>(desc.max_twist);
  const Held held = settle(world, [&] { return twist_of(world, joint); });
  MESSAGE("twist: reached " << held.furthest << ", rests in " << held.least << " to " << held.most);
  CHECK(held.furthest <= limit + arrival_overshoot(limit, dt));
  const f64 allowed = 2.0 * fall_in_a_step(limit, dt) + k_float_slack;
  CHECK(held.least >= limit - allowed);
  CHECK(held.most <= limit + allowed);
  // The two locks held.
  CHECK(swing_of(world, joint) <= 1.0e-3);
}

TEST_CASE("physics: a twist motor drives about the twist axis and inside the limits") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  // A ball of 10 kg and half a metre has an inertia of 2/5 * 10 * 0.25 = 1 kg m^2, so a newton
  // metre is a radian a second squared.
  const WorldPos anchor{0.0, 0.0, 0.0};
  const BodyId ball = add_body(world, free_body(ball_shape(world, 0.5f), anchor, 10.0f));
  SwingTwistConstraintDesc desc;
  desc.ends.a = ball;
  desc.ends.world_anchor = anchor;
  desc.swing_to_normal = 0.0f;
  desc.swing_to_side = 0.0f;
  desc.twist_motor.mode = MotorMode::Velocity;
  desc.twist_motor.target = 2.0f;
  desc.twist_motor.max_force = 4.0f;
  ConstraintId joint;
  REQUIRE(world.create_constraint(desc, joint) == Status::Ok);

  // A quarter of a second at 4 N m is a radian a second: the most it may push with is what it
  // pushed with. Then the speed it was given, and no more.
  step_n(world, 15);
  CHECK(std::abs(spin_of(world, ball).x - 1.0f) <= 1.0e-3f);
  step_n(world, 45);
  CHECK(std::abs(spin_of(world, ball).x - 2.0f) <= 1.0e-3f);

  // Off, it coasts.
  MotorDesc motor;
  REQUIRE(world.set_motor(joint, motor) == Status::Ok);
  step_n(world, 30);
  CHECK(std::abs(spin_of(world, ball).x - 2.0f) <= 1.0e-3f);

  // To an angle: four seconds of a critically damped spring of 2 Hz.
  motor.mode = MotorMode::Position;
  motor.target = 0.5f;
  motor.max_force = 1000.0f;
  REQUIRE(world.set_motor(joint, motor) == Status::Ok);
  step_n(world, 240);
  CHECK(std::abs(twist_of(world, joint) - 0.5) <= 1.0e-3);

  // A target past a limit is held at the limit.
  REQUIRE(world.destroy_constraint(joint));
  REQUIRE(world.set_body_transform(ball, BodyTransform{}));
  REQUIRE(world.set_body_velocities(ball, Vec3{}, Vec3{}));
  desc.max_twist = 0.3f;
  desc.twist_motor = motor;
  desc.twist_motor.target = 1.0f;
  REQUIRE(world.create_constraint(desc, joint) == Status::Ok);
  step_n(world, 240);
  CHECK(std::abs(twist_of(world, joint) - 0.3) <= 1.0e-3);

  motor.max_force = 0.0f;
  CHECK(world.set_motor(joint, motor) == Status::InvalidArgument);
}

TEST_CASE("physics: a joint answers only for its own kind") {
  World world;
  REQUIRE(world.init(floating_options()) == Status::Ok);
  const BodyId ball =
      add_body(world, free_body(ball_shape(world, 0.5f), WorldPos{0.0, 0.0, 0.0}, 1.0f));
  PointConstraintDesc pin;
  pin.ends.a = ball;
  ConeConstraintDesc cone;
  cone.ends.a = ball;
  SwingTwistConstraintDesc swing_twist;
  swing_twist.ends.a = ball;
  ConstraintId ids[3];
  REQUIRE(world.create_constraint(pin, ids[0]) == Status::Ok);
  REQUIRE(world.create_constraint(cone, ids[1]) == Status::Ok);
  REQUIRE(world.create_constraint(swing_twist, ids[2]) == Status::Ok);

  MotorDesc motor;
  motor.mode = MotorMode::Velocity;
  motor.max_force = 1.0f;
  CHECK(world.set_motor(ids[0], motor) == Status::Unsupported);
  CHECK(world.set_motor(ids[1], motor) == Status::Unsupported);
  CHECK(world.set_motor(ids[2], motor) == Status::Ok);

  f32 first = 7.0f;
  f32 second = 8.0f;
  for (const ConstraintId id : {ids[0], ids[1], ConstraintId{}}) {
    CHECK_FALSE(world.swing_twist_angles(id, first, second));
    CHECK(first == 7.0f);
    CHECK(second == 8.0f);
  }
  for (const ConstraintId id : ids) {
    CHECK_FALSE(world.hinge_angle(id, first));
    CHECK_FALSE(world.slider_offset(id, second));
  }
  CHECK(first == 7.0f);
  CHECK(second == 8.0f);
  REQUIRE(world.swing_twist_angles(ids[2], first, second));
  CHECK(std::abs(first) <= 1.0e-4f);
  CHECK(std::abs(second) <= 1.0e-4f);
}

TEST_CASE("physics: a point or cone or swing-twist joint that makes no sense is refused") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const BodyId ground = add_ground(world);
  const BodyId body =
      add_body(world, free_body(ball_shape(world, 0.5f), WorldPos{0.0, 5.0, 0.0}, 1.0f));
  ConstraintId id;

  PointConstraintDesc pin;
  CHECK(world.create_constraint(pin, id) == Status::NotFound);  // no `a`
  pin.ends.a = body;
  pin.ends.b = body;
  CHECK(world.create_constraint(pin, id) == Status::InvalidArgument);  // to itself
  pin.ends.a = ground;
  pin.ends.b = BodyId{};
  CHECK(world.create_constraint(pin, id) == Status::Unsupported);  // nothing here can move

  ConeConstraintDesc cone;
  cone.ends.a = body;
  for (const f32 angle : {0.0f, -0.5f, 3.2f, std::nanf("")}) {
    cone.half_angle = angle;
    CHECK(world.create_constraint(cone, id) == Status::InvalidArgument);
  }
  cone.half_angle = 0.5f;
  cone.axis_b = Vec3::zero();
  CHECK(world.create_constraint(cone, id) == Status::InvalidArgument);

  SwingTwistConstraintDesc good;
  good.ends.a = body;
  SwingTwistConstraintDesc bad = good;
  bad.swing_to_normal = -0.1f;
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);
  bad = good;
  bad.swing_to_side = 3.2f;
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);
  bad = good;
  bad.min_twist = 0.1f;  // leaves out the twist it is made at
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);
  bad = good;
  bad.max_twist = -0.1f;
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);
  bad = good;
  bad.normal_a = Vec3(2.0f, 0.0f, 0.0f);  // along the axis
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);
  bad = good;
  bad.twist_motor.mode = MotorMode::Velocity;  // and no torque
  CHECK(world.create_constraint(bad, id) == Status::InvalidArgument);

  CHECK(id.is_null());
  CHECK(world.constraint_count() == 0);
  CHECK(world.create_constraint(good, id) == Status::Ok);
}

// --- the same bits everywhere -----------------------------------------------------------------

TEST_CASE("physics: grouped links and limited joints give one state on every toolchain") {
  const auto run = [] {
    World world;
    REQUIRE(world.init(small_world_options()) == Status::Ok);
    // A chain let go level, which whips; a rod that falls into its cone; and one that falls onto a
    // lean limit while a weak motor and its own spin take it to both twist limits. Every input is a
    // literal, so none comes from a library's sine.
    const Chain chain = add_chain(world, WorldPos{0.0, 5.0, 0.0}, Vec3(1.0f, 0.0f, 0.0f), true);
    const ShapeId shape = box_shape(world, k_rod_half);
    const BodyId in_cone = add_body(world, free_body(shape, WorldPos{0.5, 5.0, 3.0}, k_rod_mass));
    ConeConstraintDesc cone;
    cone.ends.a = in_cone;
    cone.ends.anchor_a = k_rod_end;
    cone.ends.world_anchor = WorldPos{0.0, 5.0, 3.0};
    cone.half_angle = 0.75f;
    ConstraintId joint;
    REQUIRE(world.create_constraint(cone, joint) == Status::Ok);

    BodyDesc desc = free_body(shape, WorldPos{0.5, 5.0, 6.0}, k_rod_mass);
    desc.angular_velocity = Vec3(-3.0f, 0.0f, 0.0f);
    const BodyId in_socket = add_body(world, desc);
    SwingTwistConstraintDesc socket;
    socket.ends.a = in_socket;
    socket.ends.anchor_a = k_rod_end;
    socket.ends.world_anchor = WorldPos{0.0, 5.0, 6.0};
    socket.swing_to_normal = 0.25f;
    socket.swing_to_side = 0.5f;
    socket.min_twist = -0.5f;
    socket.max_twist = 0.5f;
    socket.twist_motor.mode = MotorMode::Velocity;
    socket.twist_motor.target = 1.0f;
    socket.twist_motor.max_force = 0.125f;
    REQUIRE(world.create_constraint(socket, joint) == Status::Ok);

    step_n(world, 240);
    Vector<BodyTransform> state;
    for (const BodyId link : chain.links)
      state.push_back(transform_of(world, link));
    state.push_back(transform_of(world, in_cone));
    state.push_back(transform_of(world, in_socket));
    for (const BodyTransform& transform : state)
      REQUIRE(all_finite(transform));
    return hash_of(state);
  };
  const u64 first = run();
  const u64 second = run();
  CHECK(first == second);
  char hex[17];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(first));
  MESSAGE("joints after 240 steps: hash " << hex);
  // S23B_PIN_OWED: zero until a build prints the number above, and this case fails until then. It
  // is taken once on MSVC and must be what GCC and Clang print, at both CPU baselines: the backend
  // is built cross-platform deterministic and contraction is off (ADR-0035).
  constexpr u64 k_joint_state = 0;  // S23B_PIN_OWED
  CHECK(first == k_joint_state);
}
