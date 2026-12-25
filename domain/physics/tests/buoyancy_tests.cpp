// Floating: `World::apply_buoyancy`, and an impulse at a point.
//
// **Where the figures come from.** Two are measured by others. The bob of a floating sphere is
// Kramer et al. 2021 (Energies 14(2):269): 0.300 m across and half under, a period of 0.76 s, dying
// as exp(-0.695 t) and under a tenth of the first swing after about five. The rest of a floating
// square timber is Anderson et al. 2022 (arXiv:2204.08991): a corner up at 0.4856 of the water's
// density, a flat side up at 0.9322. Every other bound is this file's own arithmetic, said where it
// is used: a volume by clipping a polygon, and the drag's own law.
//
// Bodies here have no damping but the water's and do not sleep, except where a case says so.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <span>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

constexpr f64 k_gravity = 9.81;
constexpr f64 k_pi_f64 = 3.14159265358979323846;
constexpr f32 k_step = 1.0f / 60.0f;

// A ball 0.3 m across, cubic metres.
constexpr f64 k_ball_volume = 4.0 / 3.0 * k_pi_f64 * 0.15 * 0.15 * 0.15;

void start(World& world) { REQUIRE(world.init(small_world_options()) == Status::Ok); }

BodyDesc floater(ShapeId shape, WorldPos position, f32 mass) {
  BodyDesc desc;
  desc.shape = shape;
  desc.transform.position = position;
  desc.mass = mass;
  desc.linear_damping = 0.0f;
  desc.angular_damping = 0.0f;
  desc.allow_sleeping = false;
  return desc;
}

// The same body as `BodyDesc` leaves one: slightly damped, and allowed to sleep.
BodyDesc with_defaults(BodyDesc desc) {
  const BodyDesc plain{};
  desc.linear_damping = plain.linear_damping;
  desc.angular_damping = plain.angular_damping;
  desc.allow_sleeping = plain.allow_sleeping;
  return desc;
}

BodyId add_body(World& world, const BodyDesc& desc) {
  BodyId body;
  REQUIRE(world.create_body(desc, body) == Status::Ok);
  return body;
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

Vec3 velocity_of(const World& world, BodyId body) {
  Vec3 velocity;
  REQUIRE(world.body_linear_velocity(body, velocity));
  return velocity;
}

Vec3 spin_of(const World& world, BodyId body) {
  Vec3 spin;
  REQUIRE(world.body_angular_velocity(body, spin));
  return spin;
}

BodyTransform transform_of(const World& world, BodyId body) {
  BodyTransform transform;
  REQUIRE(world.body_transform(body, transform));
  return transform;
}

// Level water at the site's own height, moving at `velocity`.
WaterPiece level_water(WorldPos site = WorldPos::origin(), Vec3 velocity = Vec3{}) {
  WaterPiece piece;
  piece.surface = site;
  piece.velocity = velocity;
  return piece;
}

std::span<const WaterPiece> just(const WaterPiece& piece) {
  return std::span<const WaterPiece>(&piece, 1);
}

// The water's push without the step after it.
f64 push(World& world, BodyId body, std::span<const WaterPiece> water,
         const BuoyancySettings& settings = {}) {
  f32 submerged = -1.0f;
  REQUIRE(world.apply_buoyancy(body, water, settings, k_step, submerged) == Status::Ok);
  return static_cast<f64>(submerged);
}

// `steps` steps of it; the share under water as the last one found it.
f64 float_for(World& world, BodyId body, std::span<const WaterPiece> water, u32 steps,
              const BuoyancySettings& settings = {}) {
  f64 submerged = 0.0;
  for (u32 i = 0; i < steps; ++i) {
    submerged = push(world, body, water, settings);
    REQUIRE(world.step(k_step) == Status::Ok);
  }
  return submerged;
}

BuoyancySettings lift_alone() {
  BuoyancySettings settings;
  settings.drag = 0.0f;
  settings.damping_follows_water = false;
  settings.bob_damping = 0.0f;
  settings.rock_damping = 0.0f;
  return settings;
}

// --- a log ---

// A regular octagon on a circle of 0.15 m, its corners written out so none comes from a library's
// sine: 0.15 cos 22.5 and 0.15 sin 22.5 degrees.
constexpr f32 k_far = 0.13858193f;
constexpr f32 k_near = 0.05740251f;
constexpr Vec2 k_octagon[8] = {{k_far, k_near},   {k_near, k_far},   {-k_near, k_far},
                               {-k_far, k_near},  {-k_far, -k_near}, {-k_near, -k_far},
                               {k_near, -k_far},  {k_far, -k_near}};
constexpr f64 k_octagon_area = 2.0 * 1.41421356237309505 * 0.15 * 0.15;

enum class Along : u8 { Y, Z };

ShapeId log_shape(World& world, f32 from, f32 to, Along along = Along::Z) {
  Vec3 points[16];
  for (u32 i = 0; i < 8; ++i) {
    const Vec2 p = k_octagon[i];
    points[2 * i] = along == Along::Z ? Vec3(p.x, p.y, from) : Vec3(p.x, from, p.y);
    points[2 * i + 1] = along == Along::Z ? Vec3(p.x, p.y, to) : Vec3(p.x, to, p.y);
  }
  ShapeId shape;
  REQUIRE(world.create_convex_hull(points, shape) == Status::Ok);
  return shape;
}

// How much of the octagon is below y = 0, for a log lying along z: clipped and summed in f64.
f64 octagon_share_under(const BodyTransform& transform) {
  f64 x[8];
  f64 y[8];
  for (u32 i = 0; i < 8; ++i) {
    const Vec3 corner = rotate(transform.rotation, Vec3(k_octagon[i].x, k_octagon[i].y, 0.0f));
    x[i] = transform.position.x + static_cast<f64>(corner.x);
    y[i] = transform.position.y + static_cast<f64>(corner.y);
  }
  // Each edge's part below the line, as the area between it and the line.
  f64 area = 0.0;
  for (u32 i = 0; i < 8; ++i) {
    const u32 j = (i + 1) % 8;
    f64 xa = x[i];
    f64 ya = y[i];
    f64 xb = x[j];
    f64 yb = y[j];
    if (ya >= 0.0 && yb >= 0.0) continue;
    const f64 crossing = ya == yb ? xa : xa + (xb - xa) * ya / (ya - yb);
    if (ya > 0.0) {
      xa = crossing;
      ya = 0.0;
    }
    if (yb > 0.0) {
      xb = crossing;
      yb = 0.0;
    }
    area -= 0.5 * (ya + yb) * (xb - xa);
  }
  return std::abs(area) / k_octagon_area;
}

// --- a bob ---

struct Bob {
  Vector<f64> rises;  // when the centre came up through the surface, seconds
  Vector<f64> peaks;  // how high each bob reached, metres
};

// The ball at half the water's density, let go 3 cm above where it rests: the smallest of the three
// heights the measured one was let go from.
constexpr f64 k_let_go = 0.03;

Bob watch_bob(const BuoyancySettings& settings) {
  World world;
  start(world);
  const BodyId ball =
      add_body(world, floater(ball_shape(world, 0.15f), WorldPos{0.0, k_let_go, 0.0},
                              static_cast<f32>(500.0 * k_ball_volume)));
  const WaterPiece water = level_water();
  Bob bob;
  f64 before = k_let_go;
  f64 last = k_let_go;
  for (u32 i = 1; i <= 420; ++i) {
    float_for(world, ball, just(water), 1, settings);
    const f64 y = transform_of(world, ball).position.y;
    if (last < 0.0 && y >= 0.0)
      bob.rises.push_back((static_cast<f64>(i) - y / (y - last)) * static_cast<f64>(k_step));
    if (i > 1 && last > before && last >= y) bob.peaks.push_back(last);
    before = last;
    last = y;
  }
  REQUIRE(bob.rises.size() >= 4);
  REQUIRE(bob.peaks.size() >= 5);
  return bob;
}

// --- a timber ---

// How far a timber along z has rolled past the last flat side it had up, in degrees from 0 to 90: 0
// with a flat side up, 45 with a corner up.
f64 roll_of(const World& world, BodyId body) {
  const Vec3 up = rotate(transform_of(world, body).rotation, Vec3(0.0f, 1.0f, 0.0f));
  const f64 turned =
      std::atan2(static_cast<f64>(-up.x), static_cast<f64>(up.y)) * 180.0 / k_pi_f64 + 360.0;
  return std::fmod(turned, 90.0);
}

u64 hash_of(const Vector<BodyTransform>& transforms) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(transforms.data());
  u64 hash = 0xCBF29CE484222325ull;
  for (usize i = 0; i < transforms.size() * sizeof(BodyTransform); ++i)
    hash = (hash ^ bytes[i]) * 0x100000001B3ull;
  return hash;
}

}  // namespace

// --- how deep it lies --------------------------------------------------------------------------

TEST_CASE("physics: a raft floats at the ratio of the densities") {
  // A metre square and 0.2 m thick, let go a centimetre high. Its slowest bob here dies at 0.6 a
  // second, so fifteen seconds leave a few micrometres of it.
  constexpr f64 k_ratios[] = {0.25, 0.51, 0.75, 0.9322};
  for (const WorldPos site : k_sites) {
    for (const f64 ratio : k_ratios) {
      World world;
      start(world);
      const f32 height = static_cast<f32>(0.1 - 0.2 * ratio + 0.01);
      const BodyId raft =
          add_body(world, floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)),
                                  place(Vec3(0.0f, height, 0.0f), site),
                                  static_cast<f32>(ratio * 1000.0 * 0.2)));
      const WaterPiece water = level_water(site);
      const f64 submerged = float_for(world, raft, just(water), 900);
      CAPTURE(site.x);
      CAPTURE(ratio);
      CHECK(std::abs(submerged / ratio - 1.0) < 0.01);
      const f64 y = static_cast<f64>(position_of(world, raft, site).y);
      const f64 waterline = (0.1 - y) / 0.2;
      CHECK(std::abs(waterline / ratio - 1.0) < 0.01);
    }
  }
}

TEST_CASE("physics: a log is measured as the hull it is and lies as deep as its density says") {
  World world;
  start(world);
  const ShapeId shape = log_shape(world, -1.0f, 1.0f);
  // Measured where it stands, whatever its roll and depth, against the polygon clipped here.
  for (const f32 roll : {0.0f, 0.3f, 0.7f}) {
    for (const f32 y : {-0.12f, -0.04f, 0.05f, 0.11f}) {
      BodyDesc desc = floater(shape, WorldPos{0.0, static_cast<f64>(y), 0.0}, 60.0f);
      desc.transform.rotation = quat_from_axis_angle(Vec3(0.0f, 0.0f, 1.0f), roll);
      const BodyId log = add_body(world, desc);
      const f64 expected = octagon_share_under(desc.transform);
      REQUIRE(expected > 0.02);
      REQUIRE(expected < 0.98);
      CAPTURE(roll);
      CAPTURE(y);
      CHECK(std::abs(push(world, log, just(level_water())) - expected) < 1.0e-4);
      REQUIRE(world.destroy_body(log));
    }
  }
  // Let go near where it rests, and left twenty seconds.
  for (const f64 ratio : {0.25, 0.51}) {
    const f64 mass = ratio * 1000.0 * 2.0 * k_octagon_area;
    const BodyId log =
        add_body(world, floater(shape, WorldPos{0.0, 0.02, 0.0}, static_cast<f32>(mass)));
    const f64 submerged = float_for(world, log, just(level_water()), 1200);
    CAPTURE(ratio);
    CHECK(std::abs(submerged / ratio - 1.0) < 0.01);
    CHECK(std::abs(octagon_share_under(transform_of(world, log)) / ratio - 1.0) < 0.01);
    REQUIRE(world.destroy_body(log));
  }
}

TEST_CASE("physics: a capsule is refused as a measured shape and floats by a hull") {
  World world;
  start(world);
  ShapeId capsule;
  REQUIRE(world.create_capsule(0.85f, 0.15f, capsule) == Status::Ok);
  const f64 mass = 0.51 * 1000.0 * 2.0 * k_octagon_area;
  BodyDesc desc = floater(capsule, WorldPos{0.0, 0.02, 0.0}, static_cast<f32>(mass));
  // A capsule stands along its own y; it is laid along z.
  desc.transform.rotation =
      quat_from_axis_angle(Vec3(1.0f, 0.0f, 0.0f), static_cast<f32>(0.5 * k_pi_f64));
  const BodyId log = add_body(world, desc);

  WaterPiece water = level_water();
  f32 submerged = -1.0f;
  CHECK(world.apply_buoyancy(log, just(water), {}, k_step, submerged) == Status::Unsupported);
  CHECK(submerged == 0.0f);
  CHECK(length(velocity_of(world, log)) == 0.0f);

  const CompoundChild children[] = {{capsule, Transform3{}},
                                    {box_shape(world, Vec3(0.1f, 0.1f, 0.1f)), Transform3{}}};
  ShapeId pair;
  REQUIRE(world.create_compound(children, pair) == Status::Ok);
  water.shape = pair;
  CHECK(world.apply_buoyancy(log, just(water), {}, k_step, submerged) == Status::Unsupported);
  CHECK(length(velocity_of(world, log)) == 0.0f);

  water.shape = log_shape(world, -1.0f, 1.0f, Along::Y);
  const f64 share = float_for(world, log, just(water), 1200);
  CHECK(std::abs(share / 0.51 - 1.0) < 0.01);
  // Lying in the water, not standing in it.
  const Vec3 axis = rotate(transform_of(world, log).rotation, Vec3(0.0f, 1.0f, 0.0f));
  CHECK(std::abs(axis.y) < 0.02f);
}

TEST_CASE("physics: a body clear of the water is not touched and one far under it is all under") {
  World world;
  start(world);
  BodyDesc desc = floater(ball_shape(world, 0.15f), WorldPos{0.0, 0.2, 0.0}, 7.0f);
  desc.linear_velocity = Vec3(1.0f, 2.0f, 3.0f);
  const BodyId above = add_body(world, desc);
  CHECK(push(world, above, just(level_water())) == 0.0);
  CHECK(length(velocity_of(world, above) - desc.linear_velocity) == 0.0f);

  desc.transform.position = WorldPos{0.0, -5.0, 0.0};
  const BodyId below = add_body(world, desc);
  CHECK(push(world, below, just(level_water())) == 1.0);
}

// --- how it moves ------------------------------------------------------------------------------

TEST_CASE("physics: a floating sphere bobs as its own mass alone would and dies in five bobs") {
  // Its restoring force a metre is density * g * pi r^2 and its mass is half the sphere's volume of
  // water, so with nothing but its own mass to move the period is 2 pi sqrt(2 r / (3 g)), 0.634 s.
  // **The measured one is 0.76 s, and this is 17 % quicker**: the water a sphere drags along, about
  // 0.43 of the water it displaces, is left out here. The damping is a share of critical and so
  // counts bobs and not seconds: the swing left after each is the measured sphere's, although each
  // is quicker.
  constexpr f64 k_measured = 0.76;
  const f64 expected = 2.0 * k_pi_f64 * std::sqrt(2.0 * 0.15 / (3.0 * k_gravity));
  BuoyancySettings no_drag;
  no_drag.drag = 0.0f;
  const Bob bob = watch_bob(no_drag);
  const f64 period = (bob.rises[3] - bob.rises[0]) / 3.0;
  MESSAGE("bob: period " << period << " s against 0.76 s measured, fifth peak "
                         << bob.peaks[4] / k_let_go << " of the first swing");
  // Stepping the same two lines of arithmetic in f64 gives 0.6315 s: half a percent for the step.
  CHECK(std::abs(period / expected - 1.0) < 0.01);
  CHECK(period / k_measured > 0.82);
  CHECK(period / k_measured < 0.84);
  // exp(-2 pi n * 0.084 / sqrt(1 - 0.084^2)): 12 % after four and 7 % after five.
  CHECK(bob.peaks[3] > 0.1 * k_let_go);
  CHECK(bob.peaks[4] < 0.1 * k_let_go);

  // The drag takes its part of a large swing as well: a tenth is reached a bob sooner.
  const Bob dragged = watch_bob(BuoyancySettings{});
  CHECK(dragged.peaks[2] > 0.1 * k_let_go);
  CHECK(dragged.peaks[4] < 0.1 * k_let_go);

  // With every resistance at nothing the step itself neither feeds a bob nor stills it.
  const Bob unresisted = watch_bob(lift_alone());
  CHECK(unresisted.peaks[4] > 0.97 * k_let_go);
  CHECK(unresisted.peaks[4] < 1.03 * k_let_go);
}

TEST_CASE("physics: a square timber floats corner up at half the density and flat when heavy") {
  // Let go five degrees from flat, which at half the water's density is a balance it falls out of,
  // and thirty degrees from it where flat is the rest. The same arithmetic in two dimensions is
  // within a hundredth of a degree of both by the twentieth second.
  //
  // The last three are the same timbers as `BodyDesc` leaves them, slightly damped and allowed to
  // sleep: a slow roll is not a rest, and none may fall asleep on its way. The arithmetic has them
  // asleep by the twelfth second, within a tenth of a degree.
  struct Timber {
    f64 ratio;
    f32 start;
    f64 rest;
    bool may_sleep;
  };
  constexpr Timber k_timbers[] = {{0.4856, 5.0f, 45.0, false}, {0.5, 5.0f, 45.0, false},
                                  {0.9322, 30.0f, 0.0, false}, {0.4856, 5.0f, 45.0, true},
                                  {0.5, 5.0f, 45.0, true},     {0.9322, 30.0f, 0.0, true}};
  for (const Timber& timber : k_timbers) {
    World world;
    start(world);
    BodyDesc desc = floater(box_shape(world, Vec3(0.15f, 0.15f, 1.0f)),
                            WorldPos{0.0, 0.15 - 0.3 * timber.ratio, 0.0},
                            static_cast<f32>(timber.ratio * 1000.0 * 0.3 * 0.3 * 2.0));
    desc.transform.rotation = quat_from_axis_angle(Vec3(0.0f, 0.0f, 1.0f), radians(timber.start));
    if (timber.may_sleep) desc = with_defaults(desc);
    const BodyId body = add_body(world, desc);
    CHECK(std::abs(roll_of(world, body) - static_cast<f64>(timber.start)) < 0.01);
    float_for(world, body, just(level_water()), 1200);
    const f64 roll = roll_of(world, body);
    // The nearest way round to the rest: 89.9 is a tenth of a degree from flat.
    const f64 off = std::abs(std::remainder(roll - timber.rest, 90.0));
    CAPTURE(timber.ratio);
    CAPTURE(timber.may_sleep);
    CAPTURE(roll);
    CHECK(world.body_active(body) == !timber.may_sleep);
    CHECK(off < 1.0);
    CHECK(length(spin_of(world, body)) < 0.01f);
  }
}

TEST_CASE("physics: a body under water takes the current's speed by the drag's own law") {
  // As heavy as the water it displaces and wholly under, so the drag has no other to answer to and
  // acts at the centre of mass. The slip then falls as u / (1 + t / tau), tau = 2 m / (rho C A u)
  // with A the bounding box's face, and the step divides by exactly that.
  const f64 mass = 1000.0 * k_ball_volume;
  struct Speeds {
    f32 water;
    f32 body;
  };
  // From rest in a river, which a drag limited to the body's own speed would leave where it is; and
  // fast in still water, which must stop it and not turn it back.
  for (const Speeds speeds : {Speeds{1.0f, 0.0f}, Speeds{0.0f, 3.0f}}) {
    World world;
    start(world);
    BodyDesc desc = floater(ball_shape(world, 0.15f), WorldPos{0.0, -5.0, 0.0},
                            static_cast<f32>(mass));
    desc.linear_velocity = Vec3(speeds.body, 0.0f, 0.0f);
    const BodyId ball = add_body(world, desc);
    const WaterPiece water = level_water(WorldPos::origin(), Vec3(speeds.water, 0.0f, 0.0f));
    const f64 slip = static_cast<f64>(speeds.water - speeds.body);
    const f64 tau = 2.0 * mass / (1000.0 * 0.3 * 0.3 * std::abs(slip));
    for (u32 second = 1; second <= 10; ++second) {
      float_for(world, ball, just(water), 60);
      const f64 left =
          static_cast<f64>(speeds.water) - static_cast<f64>(velocity_of(world, ball).x);
      CAPTURE(second);
      CHECK(std::abs(left / slip * (1.0 + static_cast<f64>(second) / tau) - 1.0) < 0.01);
    }
  }
}

TEST_CASE("physics: a raft in a steady flow reaches the water's speed and does not pass it") {
  World world;
  start(world);
  const BodyId raft = add_body(world, floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)),
                                              WorldPos{0.0, 0.0, 0.0}, 100.0f));
  const WaterPiece water = level_water(WorldPos::origin(), Vec3(1.0f, 0.0f, 0.0f));
  f32 fastest = 0.0f;
  for (u32 i = 0; i < 3600; ++i) {
    float_for(world, raft, just(water), 1);
    const f32 along = velocity_of(world, raft).x;
    if (along > fastest) fastest = along;
  }
  // Half under, it shows the flow half of its 0.2 square metres, so tau is 2 s and a minute leaves
  // 1 / 31 of the slip.
  const Vec3 velocity = velocity_of(world, raft);
  CHECK(fastest < 1.0f);
  CHECK(velocity.x > 0.96f);
  CHECK(velocity.x < 0.975f);
  CHECK(std::abs(velocity.z) < 1.0e-3f);
  CHECK(std::abs(static_cast<f64>(position_of(world, raft).y)) < 0.005);
}

// --- a body's own damping in moving water ---

TEST_CASE("physics: a floating body made with the defaults takes the water's speed") {
  // A metre raft, and a 6 m log end on, which shows the flow little of itself for its mass. Each
  // goes twice, with no damping and as `BodyDesc` leaves it. Drag alone closes the slip as
  // 1 / (1 + t / tau), tau 2 s and 9.9 s, so a minute has the undamped two at 0.968 and 0.858; a
  // damping towards the water closes it sooner, at 0.995 and 0.983. Taken by the volume under alone
  // the log would hang at 0.69, and taken towards rest at 0.50.
  struct Carried {
    bool log;
    bool defaults;
    f32 least;
    f32 most;
  };
  constexpr Carried k_carried[] = {{false, false, 0.96f, 0.975f},
                                   {false, true, 0.985f, 1.0f},
                                   {true, false, 0.84f, 0.875f},
                                   {true, true, 0.97f, 1.0f}};
  for (const Carried& row : k_carried) {
    World world;
    start(world);
    // Both of half the water's density, so both are at rest with their middle in the surface.
    const ShapeId shape =
        row.log ? log_shape(world, -3.0f, 3.0f) : box_shape(world, Vec3(0.5f, 0.1f, 0.5f));
    const f32 mass = row.log ? static_cast<f32>(500.0 * 6.0 * k_octagon_area) : 100.0f;
    BodyDesc desc = floater(shape, WorldPos{0.0, 0.0, 0.0}, mass);
    if (row.defaults) desc = with_defaults(desc);
    const BodyId body = add_body(world, desc);
    const WaterPiece water = level_water(WorldPos::origin(), Vec3(0.0f, 0.0f, 1.0f));
    f32 fastest = 0.0f;
    for (u32 i = 0; i < 3600; ++i) {
      float_for(world, body, just(water), 1);
      const f32 along = velocity_of(world, body).z;
      if (along > fastest) fastest = along;
    }
    CAPTURE(row.log);
    CAPTURE(row.defaults);
    CHECK(fastest < 1.0f);
    CHECK(velocity_of(world, body).z > row.least);
    CHECK(velocity_of(world, body).z < row.most);
  }
}

TEST_CASE("physics: a sinking stone made with the defaults takes the water's speed") {
  // Two and a half times the water's density. It falls at 2.2 m/s and the drag of that brings it to
  // the current's speed within ten seconds. Its damping taken towards rest would leave it 0.018 m/s
  // short, and taken towards the water by the weight it carries alone 0.011.
  World world;
  start(world);
  const BodyDesc desc = floater(ball_shape(world, 0.15f), WorldPos{0.0, -5.0, 0.0},
                                static_cast<f32>(2500.0 * k_ball_volume));
  const WaterPiece water = level_water(WorldPos::origin(), Vec3(1.0f, 0.0f, 0.0f));
  for (const BodyDesc& made : {desc, with_defaults(desc)}) {
    const BodyId stone = add_body(world, made);
    CHECK(float_for(world, stone, just(water), 600) > 0.999);
    CHECK(std::abs(velocity_of(world, stone).x - 1.0f) < 0.002f);
    CHECK(velocity_of(world, stone).y < -2.0f);
    REQUIRE(world.destroy_body(stone));
  }
}

TEST_CASE("physics: still water leaves a body's own damping as it is to the bit") {
  const auto run = [](bool follows) {
    World world;
    start(world);
    BodyDesc desc = with_defaults(floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)),
                                          WorldPos{0.0, 0.03125, 0.0}, 100.0f));
    desc.linear_velocity = Vec3(0.75f, 0.0f, -0.25f);
    desc.angular_velocity = Vec3(0.0f, 0.5f, 0.125f);
    const BodyId raft = add_body(world, desc);
    BuoyancySettings settings;
    settings.damping_follows_water = follows;
    Vector<BodyTransform> states;
    for (u32 i = 0; i < 240; ++i) {
      float_for(world, raft, just(level_water()), 1, settings);
      states.push_back(transform_of(world, raft));
    }
    CHECK(states[239].position.x > 0.5);
    return hash_of(states);
  };
  CHECK(run(true) == run(false));
}

TEST_CASE("physics: water holds a body's own damping by how much of the body it carries") {
  // One push from rest in 1 m/s with nothing else that acts along it. Whole, it puts in the damping
  // times the step over one less that. The raft of 100 kg floats with 0.1 m of its 0.2 under, and
  // the one of 400 kg sinks, so it is held whole only with all of it under.
  struct Depth {
    f32 mass;
    f64 under;
    f64 share;
  };
  constexpr Depth k_depths[] = {{100.0f, 0.001, 0.01}, {100.0f, 0.02, 0.2}, {100.0f, 0.05, 0.5},
                                {100.0f, 0.15, 1.0},   {100.0f, 0.5, 1.0},  {400.0f, 0.001, 0.005},
                                {400.0f, 0.1, 0.5},    {400.0f, 0.5, 1.0}};
  World world;
  start(world);
  const ShapeId shape = box_shape(world, Vec3(0.5f, 0.1f, 0.5f));
  BuoyancySettings settings = lift_alone();
  settings.damping_follows_water = true;
  const WaterPiece water = level_water(WorldPos::origin(), Vec3(1.0f, 0.0f, 0.0f));
  for (const Depth& depth : k_depths) {
    const BodyDesc desc =
        with_defaults(floater(shape, WorldPos{0.0, 0.1 - depth.under, 0.0}, depth.mass));
    const f64 taken = static_cast<f64>(desc.linear_damping) * static_cast<f64>(k_step);
    const BodyId raft = add_body(world, desc);
    push(world, raft, just(water), settings);
    const f64 whole = taken / (1.0 - taken);
    CAPTURE(depth.mass);
    CAPTURE(depth.under);
    CHECK(std::abs(static_cast<f64>(velocity_of(world, raft).x) / whole - depth.share) < 0.001);
    REQUIRE(world.destroy_body(raft));
  }
}

TEST_CASE("physics: a body's own damping follows the mean of its waters by the volume each holds") {
  // A 2 m log wholly under, three quarters of it in 1 m/s and one in 3: the mean is 1.5, where the
  // two velocities alone would give 2 and the last piece alone 3.
  World world;
  start(world);
  const BodyDesc desc =
      with_defaults(floater(log_shape(world, -1.0f, 1.0f), WorldPos{0.0, -1.0, 0.0}, 65.0f));
  WaterPiece pieces[2] = {level_water(WorldPos::origin(), Vec3(1.0f, 0.0f, 0.0f)),
                          level_water(WorldPos::origin(), Vec3(3.0f, 0.0f, 0.0f))};
  pieces[0].shape = log_shape(world, -1.0f, 0.5f);
  pieces[1].shape = log_shape(world, 0.5f, 1.0f);
  BuoyancySettings settings = lift_alone();
  settings.damping_follows_water = true;
  const BodyId log = add_body(world, desc);
  CHECK(push(world, log, pieces, settings) > 0.9999);
  const f64 taken = static_cast<f64>(desc.linear_damping) * static_cast<f64>(k_step);
  const f64 whole = taken / (1.0 - taken);
  CHECK(std::abs(static_cast<f64>(velocity_of(world, log).x) / whole - 1.5) < 0.001);
}

TEST_CASE("physics: with the setting off a body's own damping holds it back in a current") {
  // Where the drag's half a slip squared is the damping's 0.05 of the speed: 0.73 m/s in 1.
  World world;
  start(world);
  const BodyId raft =
      add_body(world, with_defaults(floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)),
                                            WorldPos{0.0, 0.0, 0.0}, 100.0f)));
  BuoyancySettings settings;
  settings.damping_follows_water = false;
  float_for(world, raft, just(level_water(WorldPos::origin(), Vec3(1.0f, 0.0f, 0.0f))), 3600,
            settings);
  CHECK(velocity_of(world, raft).x > 0.72f);
  CHECK(velocity_of(world, raft).x < 0.74f);
}

TEST_CASE("physics: the water's lift is square to its surface") {
  // A ball with its centre on the surface and half the water's density, from rest: g dt times the
  // slope's cosine along the normal. Gravity then leaves it g times the slope's sine downhill.
  World world;
  start(world);
  const BodyId ball = add_body(world, floater(ball_shape(world, 0.15f), WorldPos{0.0, 0.0, 0.0},
                                              static_cast<f32>(500.0 * k_ball_volume)));
  WaterPiece water = level_water();
  water.normal = Vec3(0.1f, 1.0f, 0.0f);
  CHECK(std::abs(push(world, ball, just(water), lift_alone()) - 0.5) < 1.0e-5);
  const Vec3 velocity = velocity_of(world, ball);
  const f64 along = k_gravity / 60.0 / 1.01;
  CHECK(std::abs(static_cast<f64>(velocity.y) - along) < 1.0e-5);
  CHECK(std::abs(static_cast<f64>(velocity.x) - 0.1 * along) < 1.0e-5);
  CHECK(velocity.z == 0.0f);
}

// --- a long body on several waters -------------------------------------------------------------

TEST_CASE("physics: a log cut in two on one water is the whole log") {
  World world;
  start(world);
  BodyDesc desc = floater(log_shape(world, -1.0f, 1.0f), WorldPos{0.0, -0.04, 0.0}, 65.0f);
  desc.transform.rotation = quat_from_axis_angle(Vec3(0.0f, 0.0f, 1.0f), 0.3f);
  desc.linear_velocity = Vec3(0.5f, -0.2f, 0.3f);
  WaterPiece halves[2] = {level_water(), level_water()};
  halves[0].shape = log_shape(world, -1.0f, 0.0f);
  halves[1].shape = log_shape(world, 0.0f, 1.0f);

  // The same log in the same place, drawn from one end of itself: its centre of mass is a metre
  // from its shape's origin. Left uncorrected that metre is an arm, and the lift would tip it.
  BodyDesc from_its_end = desc;
  from_its_end.shape = log_shape(world, 0.0f, 2.0f);
  from_its_end.transform.position.z = -1.0;
  WaterPiece end_halves[2] = {level_water(), level_water()};
  end_halves[0].shape = log_shape(world, 0.0f, 1.0f);
  end_halves[1].shape = log_shape(world, 1.0f, 2.0f);

  // The lift is a sum over the pieces. The resistances are taken a piece at a time, each from the
  // velocity the one before left, so they agree to the second order of a step.
  struct Run {
    BuoyancySettings settings;
    f32 within;
  };
  for (const Run& run : {Run{lift_alone(), 1.0e-4f}, Run{BuoyancySettings{}, 1.0e-3f}}) {
    const BodyId one = add_body(world, desc);
    const f64 share = push(world, one, just(level_water()), run.settings);
    CHECK(share > 0.5);
    CHECK(length(velocity_of(world, one) - desc.linear_velocity) > 0.01f);

    const auto agrees = [&](const BodyDesc& other, std::span<const WaterPiece> water) {
      const BodyId body = add_body(world, other);
      CHECK(std::abs(push(world, body, water, run.settings) - share) < 1.0e-5);
      CHECK(length(velocity_of(world, one) - velocity_of(world, body)) < run.within);
      CHECK(length(spin_of(world, one) - spin_of(world, body)) < run.within);
      REQUIRE(world.destroy_body(body));
    };
    agrees(desc, halves);
    agrees(from_its_end, just(level_water()));
    agrees(from_its_end, end_halves);
    REQUIRE(world.destroy_body(one));
  }
}

TEST_CASE("physics: a log's two ends each feel their own water") {
  World world;
  start(world);
  const BodyDesc desc =
      floater(log_shape(world, -1.0f, 1.0f), WorldPos{0.0, -0.04, 0.0}, 65.0f);
  WaterPiece halves[2] = {level_water(), level_water()};
  halves[0].shape = log_shape(world, -1.0f, 0.0f);
  halves[1].shape = log_shape(world, 0.0f, 1.0f);

  // Opposed currents turn it and take it nowhere: the end at +z goes to +x, a turn about +y. By
  // hand each half gives 0.034 rad/s in the step.
  halves[0].velocity = Vec3(-1.0f, 0.0f, 0.0f);
  halves[1].velocity = Vec3(1.0f, 0.0f, 0.0f);
  const BodyId turned = add_body(world, desc);
  const f64 both = push(world, turned, halves);
  CHECK(spin_of(world, turned).y > 0.05f);
  CHECK(spin_of(world, turned).y < 0.08f);
  CHECK(std::abs(velocity_of(world, turned).x) < 2.0e-3f);

  // The water gone from under the end at -z: half as much is under and the other end rises, which
  // is a turn about -x.
  halves[0].velocity = Vec3{};
  halves[1].velocity = Vec3{};
  halves[0].surface = WorldPos{0.0, -5.0, 0.0};
  const BodyId tipped = add_body(world, desc);
  CHECK(std::abs(push(world, tipped, halves) - 0.5 * both) < 1.0e-5);
  CHECK(velocity_of(world, tipped).y > 0.0f);
  CHECK(spin_of(world, tipped).x < -0.01f);
}

// --- at rest, and what is refused --------------------------------------------------------------

TEST_CASE("physics: a raft at rest falls asleep and is measured without being woken") {
  World world;
  start(world);
  BodyDesc desc = floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)), WorldPos{0.0, 0.02, 0.0},
                          100.0f);
  desc.allow_sleeping = true;
  const BodyId raft = add_body(world, desc);
  WaterPiece water = level_water();
  float_for(world, raft, just(water), 1200);
  REQUIRE(!world.body_active(raft));
  CHECK(std::abs(push(world, raft, just(water)) - 0.5) < 0.005);
  CHECK(!world.body_active(raft));
  CHECK(length(velocity_of(world, raft)) == 0.0f);

  // The caller says the water has begun to move.
  water.velocity = Vec3(1.0f, 0.0f, 0.0f);
  push(world, raft, just(water));
  CHECK(!world.body_active(raft));
  REQUIRE(world.activate_body(raft));
  float_for(world, raft, just(water), 60);
  CHECK(velocity_of(world, raft).x > 0.2f);
}

namespace {

// Slower than the 0.14 m/s that would give the raft below, which has no damping of its own, the
// default `rest_speed` in the half second it takes to fall asleep.
constexpr Vec3 k_slow_current{0.1f, 0.0f, 0.0f};

// A raft a metre square, at rest on its waterline and allowed to sleep.
BodyId raft_at_rest(World& world) {
  BodyDesc desc = floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)), WorldPos{0.0, 0.0, 0.0},
                          100.0f);
  desc.allow_sleeping = true;
  return add_body(world, desc);
}

}  // namespace

TEST_CASE("physics: a raft at rest in a slow current is carried when told to stay awake") {
  World world;
  start(world);
  const BodyId raft = raft_at_rest(world);
  BuoyancySettings settings;
  settings.carry_speed = 0.05f;
  float_for(world, raft, just(level_water(WorldPos::origin(), k_slow_current)), 3600, settings);
  REQUIRE(world.body_active(raft));
  // From rest the drag's law gives u n / (1 + n) after n times 2 m / (density drag area u), which
  // is 20 s here: three quarters of the water's speed by the sixtieth second, and as much stepped.
  CHECK(velocity_of(world, raft).x > 0.073f);
  CHECK(velocity_of(world, raft).x < 0.077f);
}

TEST_CASE("physics: a raft at rest in a slow current falls asleep by default and stays") {
  // The limit `carry_speed` is there to lift, held as it is: a new default changes this case.
  World world;
  start(world);
  const BodyId raft = raft_at_rest(world);
  float_for(world, raft, just(level_water(WorldPos::origin(), k_slow_current)), 3600);
  REQUIRE(!world.body_active(raft));
  CHECK(length(velocity_of(world, raft)) == 0.0f);
  // By arithmetic it is asleep in half a second, 0.6 mm on.
  CHECK(std::abs(transform_of(world, raft).position.x) < 0.005);
}

TEST_CASE("physics: a crate standing in shallow water falls asleep") {
  World world;
  start(world);
  add_ground(world);
  // It would draw 0.4 m and has 0.2, so the bed carries half its weight and its lift never equals
  // it. Let go 2 cm up, to land first. With a bed that stops it dead, the arithmetic has it asleep
  // after 0.6 s; what speed the solver leaves a standing body is not in that.
  BodyDesc desc = floater(box_shape(world, Vec3(0.25f, 0.25f, 0.25f)), WorldPos{0.0, 0.27, 0.0},
                          100.0f);
  desc.allow_sleeping = true;
  const BodyId crate = add_body(world, desc);
  const WaterPiece water = level_water(WorldPos{0.0, 0.2, 0.0});
  const f64 share = float_for(world, crate, just(water), 300);
  REQUIRE(!world.body_active(crate));
  // The backend lets a contact sink by up to 2 cm, which is 0.04 of the crate.
  CHECK(std::abs(share - 0.4) < 0.05);
}

TEST_CASE("physics: the water lifts by the gravity its body feels") {
  World world;
  start(world);
  const ShapeId ball = ball_shape(world, 0.15f);
  BodyDesc desc = floater(ball, WorldPos{0.0, -2.0, 0.0}, 7.0f);
  const BodyId plain = add_body(world, desc);
  desc.transform.position.x = 5.0;
  desc.gravity_factor = 0.25f;
  const BodyId light = add_body(world, desc);
  push(world, plain, just(level_water()), lift_alone());
  push(world, light, just(level_water()), lift_alone());
  const f32 lifted = velocity_of(world, plain).y;
  REQUIRE(lifted > 0.1f);
  CHECK(std::abs(velocity_of(world, light).y - 0.25f * lifted) < 1.0e-5f);
}

TEST_CASE("physics: a push that makes no sense is refused and moves nothing") {
  World world;
  start(world);
  const ShapeId ball = ball_shape(world, 0.15f);
  const BodyId body = add_body(world, floater(ball, WorldPos{0.0, 0.0, 0.0}, 7.0f));
  const WaterPiece good = level_water();
  const f32 nan = std::nanf("");
  const auto status = [&](BodyId id, std::span<const WaterPiece> water,
                          const BuoyancySettings& settings, f32 dt) {
    f32 submerged = -1.0f;
    const Status result = world.apply_buoyancy(id, water, settings, dt, submerged);
    CHECK(submerged == 0.0f);
    return result;
  };

  CHECK(status(body, {}, {}, k_step) == Status::InvalidArgument);
  CHECK(status(body, just(good), {}, 0.0f) == Status::InvalidArgument);
  CHECK(status(body, just(good), {}, nan) == Status::InvalidArgument);
  BuoyancySettings settings;
  settings.density = -1.0f;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);
  settings = {};
  settings.drag = nan;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);
  settings = {};
  settings.bob_damping = -0.1f;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);
  settings = {};
  settings.rock_damping = -0.1f;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);
  settings = {};
  settings.rest_speed = -0.1f;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);
  settings = {};
  settings.carry_speed = -0.1f;
  CHECK(status(body, just(good), settings, k_step) == Status::InvalidArgument);

  // The second piece is the wrong one, and the first must not have pushed.
  WaterPiece pieces[2] = {good, good};
  pieces[1].normal = Vec3{};
  CHECK(status(body, pieces, {}, k_step) == Status::InvalidArgument);
  pieces[1] = good;
  pieces[1].velocity = Vec3(0.0f, nan, 0.0f);
  CHECK(status(body, pieces, {}, k_step) == Status::InvalidArgument);
  pieces[1] = good;
  pieces[1].shape = ball_shape(world, 0.1f);
  REQUIRE(world.destroy_shape(pieces[1].shape));
  CHECK(status(body, pieces, {}, k_step) == Status::NotFound);
  CHECK(length(velocity_of(world, body)) == 0.0f);

  const BodyId ground = add_ground(world);
  CHECK(status(ground, just(good), {}, k_step) == Status::Unsupported);
  REQUIRE(world.destroy_body(ground));
  CHECK(status(ground, just(good), {}, k_step) == Status::NotFound);
  CHECK(push(world, body, just(good)) > 0.0);
  CHECK(length(velocity_of(world, body)) > 0.0f);
}

TEST_CASE("physics: an impulse at a point moves a body and turns it wherever it is") {
  // 2 kg and half a metre of radius: an inertia of 0.4 m r^2 = 0.2. Three newton seconds along z at
  // the end of its x radius: 1.5 m/s, and 0.5 * 3 / 0.2 = 7.5 rad/s about -y.
  for (const WorldPos site : k_sites) {
    World world;
    start(world);
    const BodyId ball = add_body(world, floater(ball_shape(world, 0.5f), site, 2.0f));
    REQUIRE(world.add_impulse(ball, Vec3(0.0f, 0.0f, 3.0f), place(Vec3(0.5f, 0.0f, 0.0f), site)));
    CAPTURE(site.x);
    CHECK(length(velocity_of(world, ball) - Vec3(0.0f, 0.0f, 1.5f)) < 1.0e-4f);
    CHECK(length(spin_of(world, ball) - Vec3(0.0f, -7.5f, 0.0f)) < 1.0e-3f);
    REQUIRE(world.destroy_body(ball));
    CHECK(!world.add_impulse(ball, Vec3(0.0f, 0.0f, 3.0f), site));
  }
}

// --- the same bits everywhere ------------------------------------------------------------------

TEST_CASE("physics: floating bodies give one state on every toolchain") {
  const auto run = [](jobs::JobSystem* job_system, u32 worker_count) {
    World world;
    WorldOptions options = small_world_options();
    options.job_system = job_system;
    options.worker_count = worker_count;
    REQUIRE(world.init(options) == Status::Ok);
    // A ball let go high, a raft with `BodyDesc`'s own damping in a current, a timber a little off
    // its flat, and a log whose ends lie on two waters, ten metres apart. Every input is a literal,
    // so none comes from a library's sine: the timber's five degrees are written as their
    // quaternion.
    const Vec3 current(1.0f, 0.0f, 0.0f);
    const BodyId ball =
        add_body(world, floater(ball_shape(world, 0.15f), WorldPos{0.0, 0.0625, 0.0}, 7.0f));
    const BodyId raft =
        add_body(world, with_defaults(floater(box_shape(world, Vec3(0.5f, 0.1f, 0.5f)),
                                              WorldPos{0.0, 0.03125, 10.0}, 100.0f)));
    BodyDesc desc = floater(box_shape(world, Vec3(0.15f, 0.15f, 1.0f)), WorldPos{0.0, 0.0, 20.0},
                            87.5f);
    desc.transform.rotation = Quat(0.0f, 0.0f, 0.04361939f, 0.99904822f);
    const BodyId timber = add_body(world, desc);
    const BodyId log = add_body(
        world, floater(log_shape(world, -1.0f, 1.0f), WorldPos{0.0, 0.0, 30.0}, 65.0f));
    const WaterPiece still = level_water();
    const WaterPiece moving = level_water(WorldPos::origin(), current);
    WaterPiece halves[2] = {still, moving};
    halves[0].shape = log_shape(world, -1.0f, 0.0f);
    halves[1].shape = log_shape(world, 0.0f, 1.0f);
    halves[1].surface = WorldPos{0.0, 0.03125, 0.0};

    for (u32 i = 0; i < 240; ++i) {
      push(world, ball, just(still));
      push(world, raft, just(moving));
      push(world, timber, just(still));
      push(world, log, halves);
      REQUIRE(world.step(k_step) == Status::Ok);
    }
    Vector<BodyTransform> state;
    for (const BodyId body : {ball, raft, timber, log}) {
      const BodyTransform transform = transform_of(world, body);
      REQUIRE(std::isfinite(length(transform.position - WorldPos::origin())));
      REQUIRE(std::isfinite(length(transform.rotation)));
      state.push_back(transform);
    }
    return hash_of(state);
  };
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  jobs::JobSystem job_system(config);
  const u64 first = run(nullptr, 1);
  CHECK(first == run(nullptr, 1));
  CHECK(first == run(&job_system, 4));
  char hex[17];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(first));
  MESSAGE("floating after 240 steps: hash " << hex);
  // What Clang and GCC gave, and then MSVC. It is one number on every compiler and at both CPU
  // baselines: the backend is built cross-platform deterministic and contraction is off (ADR-0035).
  constexpr u64 k_floating_state = 0xEC32B9F119AE6573ull;
  CHECK(first == k_floating_state);
}
