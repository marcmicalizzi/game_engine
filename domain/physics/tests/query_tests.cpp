// Queries and the layer table: ray casts, shape casts, heightfields, and what collides.

#include "physics_test_support.h"

#include <core/containers/vector.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::physics;
using namespace engine::physics::testing;

namespace {

// How far the rolling sphere at a far site may stand off the origin's (the far case below).
constexpr f64 k_far_roll_tolerance_m = 1.0e-4;

// A square heightfield whose surface is y = offset.y + slope * (world x - offset.x).
HeightfieldDesc make_slope(Vector<f32>& heights, u32 samples, f32 slope, Vec3 offset) {
  heights.resize(samples * samples);
  for (u32 z = 0; z < samples; ++z)
    for (u32 x = 0; x < samples; ++x)
      heights[z * samples + x] = slope * static_cast<f32>(x);
  HeightfieldDesc desc;
  desc.heights = std::span<const f32>(heights);
  desc.sample_count = samples;
  desc.local_offset = offset;
  desc.scale = Vec3(1.0f, 1.0f, 1.0f);
  return desc;
}

}  // namespace

TEST_CASE("physics: the layer table is symmetric and Query never simulates") {
  for (u32 i = 0; i < k_layer_count; ++i) {
    for (u32 j = 0; j < k_layer_count; ++j) {
      const Layer a = static_cast<Layer>(i);
      const Layer b = static_cast<Layer>(j);
      CHECK(layers_collide(a, b) == layers_collide(b, a));
      if (a == Layer::Query || b == Layer::Query) CHECK_FALSE(layers_collide(a, b));
    }
  }
  // The pairs plan 05 §5.11 asks for by name.
  CHECK_FALSE(layers_collide(Layer::Static, Layer::Static));
  CHECK_FALSE(layers_collide(Layer::Debris, Layer::Debris));
  CHECK_FALSE(layers_collide(Layer::Kinematic, Layer::Kinematic));
  CHECK_FALSE(layers_collide(Layer::Static, Layer::Kinematic));
  CHECK(layers_collide(Layer::Moving, Layer::Static));
  CHECK(layers_collide(Layer::Moving, Layer::Debris));
  CHECK(layers_collide(Layer::Debris, Layer::Static));
  CHECK(layers_collide(Layer::Debris, Layer::Kinematic));

  CHECK(LayerMask::all().test(Layer::Query));
  CHECK_FALSE(LayerMask::of(Layer::Static).test(Layer::Moving));
  CHECK(LayerMask::of(Layer::Static).with(Layer::Moving).test(Layer::Moving));
  CHECK_FALSE(LayerMask::all().without(Layer::Static).test(Layer::Static));
}

TEST_CASE("physics: a ray cast reports the fraction, the body, and the surface normal") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const BodyId ground = add_ground(world);

  RayHit hit;
  REQUIRE(world.cast_ray(place(Vec3(0.0f, 5.0f, 0.0f)), Vec3(0.0f, -10.0f, 0.0f), hit));
  CHECK(hit.body == ground);
  // The ray's direction carries its length, so the fraction is along that vector: 5 m of 10.
  CHECK(hit.fraction == doctest::Approx(0.5f).epsilon(0.001));
  CHECK(std::abs(local_of(hit.position).y) < 0.001f);
  CHECK(hit.normal.y == doctest::Approx(1.0f).epsilon(0.001));

  // A ray that stops short of the surface misses.
  CHECK_FALSE(world.cast_ray(place(Vec3(0.0f, 5.0f, 0.0f)), Vec3(0.0f, -1.0f, 0.0f), hit));
  // A mask that excludes the ground's layer misses too, which is what makes Layer::Query
  // geometry invisible to a gameplay probe and vice versa.
  CHECK_FALSE(world.cast_ray(place(Vec3(0.0f, 5.0f, 0.0f)), Vec3(0.0f, -10.0f, 0.0f), hit,
                             LayerMask::of(Layer::Moving)));
  CHECK(world.cast_ray(place(Vec3(0.0f, 5.0f, 0.0f)), Vec3(0.0f, -10.0f, 0.0f), hit,
                       LayerMask::of(Layer::Static)));

  // Layer::Query geometry is never simulated but is always findable.
  ShapeId probe_shape;
  REQUIRE(world.create_box(Vec3(1.0f, 1.0f, 1.0f), probe_shape) == Status::Ok);
  BodyDesc probe_desc;
  probe_desc.shape = probe_shape;
  probe_desc.transform.position = place(Vec3(0.0f, 3.0f, 0.0f));
  probe_desc.motion = MotionType::Static;
  probe_desc.layer = Layer::Query;
  BodyId probe;
  REQUIRE(world.create_body(probe_desc, probe) == Status::Ok);
  REQUIRE(world.cast_ray(place(Vec3(0.0f, 10.0f, 0.0f)), Vec3(0.0f, -20.0f, 0.0f), hit));
  CHECK(hit.body == probe);
}

TEST_CASE("physics: a shape cast reports where the swept shape first touches") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const BodyId ground = add_ground(world);

  ShapeId sphere_shape;
  REQUIRE(world.create_sphere(0.5f, sphere_shape) == Status::Ok);
  BodyTransform start;
  start.position = place(Vec3(0.0f, 5.0f, 0.0f));

  ShapeHit hit;
  REQUIRE(world.cast_shape(sphere_shape, start, Vec3(0.0f, -10.0f, 0.0f), hit));
  CHECK(hit.body == ground);
  // The centre travels 4.5 m of the 10 m sweep before the surface of the sphere reaches y = 0.
  CHECK(hit.fraction == doctest::Approx(0.45f).epsilon(0.01));
  CHECK(hit.normal.y > 0.99f);
  CHECK(std::abs(local_of(hit.position).y) < 0.05f);

  // Sweeping away from the ground finds nothing.
  CHECK_FALSE(world.cast_shape(sphere_shape, start, Vec3(0.0f, 10.0f, 0.0f), hit));
}

TEST_CASE("physics: a sphere rests at the right height on a heightfield") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);

  SUBCASE("flat") {
    Vector<f32> heights;
    const HeightfieldDesc desc =
        make_slope(heights, 16, 0.0f, Vec3(-8.0f, 1.0f, -8.0f));  // a plateau at y = 1
    ShapeId field;
    REQUIRE(world.create_heightfield(desc, field) == Status::Ok);
    BodyDesc field_desc;
    field_desc.shape = field;
    field_desc.motion = MotionType::Static;
    field_desc.layer = Layer::Static;
    field_desc.friction = 0.8f;
    BodyId field_body;
    REQUIRE(world.create_body(field_desc, field_body) == Status::Ok);

    ShapeId sphere_shape;
    REQUIRE(world.create_sphere(0.5f, sphere_shape) == Status::Ok);
    BodyDesc sphere_desc;
    sphere_desc.shape = sphere_shape;
    sphere_desc.transform.position = place(Vec3(0.5f, 4.0f, 0.5f));
    BodyId sphere;
    REQUIRE(world.create_body(sphere_desc, sphere) == Status::Ok);

    step_n(world, 300);
    const Vec3 position = position_of(world, sphere);
    CHECK(std::abs(position.y - 1.5f) < 0.03f);
  }

  SUBCASE("sloped") {
    // Surface: y = 0.25 * (x + 8). A sphere on a slope rolls, so the thing to check is not
    // where it stops but that it stays exactly one radius off the surface while it goes.
    constexpr f32 k_slope = 0.25f;
    Vector<f32> heights;
    const HeightfieldDesc desc = make_slope(heights, 16, k_slope, Vec3(-8.0f, 0.0f, -8.0f));
    ShapeId field;
    REQUIRE(world.create_heightfield(desc, field) == Status::Ok);
    BodyDesc field_desc;
    field_desc.shape = field;
    field_desc.motion = MotionType::Static;
    field_desc.layer = Layer::Static;
    field_desc.friction = 0.8f;
    BodyId field_body;
    REQUIRE(world.create_body(field_desc, field_body) == Status::Ok);

    ShapeId sphere_shape;
    REQUIRE(world.create_sphere(0.5f, sphere_shape) == Status::Ok);
    BodyDesc sphere_desc;
    sphere_desc.shape = sphere_shape;
    sphere_desc.transform.position = place(Vec3(0.5f, 4.0f, 0.5f));
    BodyId sphere;
    REQUIRE(world.create_body(sphere_desc, sphere) == Status::Ok);

    step_n(world, 150);
    const Vec3 position = position_of(world, sphere);
    // Distance from the centre to the plane y - 0.25x - 2 = 0.
    const f32 distance =
        (position.y - k_slope * position.x - 2.0f) / std::sqrt(1.0f + k_slope * k_slope);
    CHECK(distance == doctest::Approx(0.5f).epsilon(0.1));
    CHECK(position.x < 0.0f);   // it rolled downhill
    CHECK(position.x > -8.0f);  // and is still on the field
  }
}

namespace {

// A ray, a shape cast and a sphere dropped onto the sloped field, all of it at `site`: what the far
// case below compares with the same at the origin. Every authored position is a whole number of
// 1024ths of a metre, so the site plus it is exact in f64 at every site (physics_test_support.h).
struct Probed {
  RayHit ray;
  ShapeHit cast;
  Vector<DVec3> sphere;  // the sphere's centre from the site after every step
};

Probed probe_at(WorldPos site) {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  Vector<f32> heights;
  const HeightfieldDesc desc = make_slope(heights, 16, 0.25f, Vec3(-8.0f, 0.0f, -8.0f));
  ShapeId field;
  REQUIRE(world.create_heightfield(desc, field) == Status::Ok);
  BodyDesc field_desc;
  field_desc.shape = field;
  field_desc.transform.position = site;
  field_desc.motion = MotionType::Static;
  field_desc.layer = Layer::Static;
  field_desc.friction = 0.8f;
  BodyId field_body;
  REQUIRE(world.create_body(field_desc, field_body) == Status::Ok);

  Probed out;
  REQUIRE(
      world.cast_ray(place(Vec3(0.25f, 10.0f, -0.75f), site), Vec3(0.5f, -20.0f, 0.25f), out.ray));
  ShapeId sphere_shape;
  REQUIRE(world.create_sphere(0.5f, sphere_shape) == Status::Ok);
  BodyTransform start;
  start.position = place(Vec3(-2.0f, 6.0f, 1.0f), site);
  REQUIRE(world.cast_shape(sphere_shape, start, Vec3(0.0f, -10.0f, 0.0f), out.cast));

  BodyDesc sphere_desc;
  sphere_desc.shape = sphere_shape;
  sphere_desc.transform.position = place(Vec3(0.5f, 4.0f, 0.5f), site);
  BodyId sphere;
  REQUIRE(world.create_body(sphere_desc, sphere) == Status::Ok);
  out.sphere.reserve(150);
  for (u32 i = 0; i < 150; ++i) {
    REQUIRE(world.step() == Status::Ok);
    BodyTransform t;
    REQUIRE(world.body_transform(sphere, t));
    out.sphere.push_back(t.position - site);
  }
  return out;
}

// The step of f64 at a site's largest coordinate: where it rounds an absolute position there.
f64 site_step(WorldPos site) {
  const f64 m = std::max(std::abs(site.x), std::max(std::abs(site.y), std::abs(site.z)));
  return m > 0.0 ? std::nextafter(m, 2.0 * m) - m : 0.0;
}

}  // namespace

// **Far from the origin, a query and a dropped body are the origin's** (ADR-0053; physics.md, "Far
// from the origin"). The backend tests a ray and a cast shape in floats relative to the body they
// meet, and the site and every authored offset are exact in f64, so the ray's and the cast's
// fractions are the origin's bits and their points differ only by where f64 rounds the sum at the
// site — at most one step of f64 there (15 nm at 1e8 m). The sphere rolling down the slope is a
// simulation, which carries that rounding through 150 steps of contact; its bound is what was
// measured, with a margin. In float32 the ray's point alone would be off by half a float step:
// 1.6 cm at 419 km.
TEST_CASE("physics: a ray, a shape cast and a rolling sphere at 419 km, 10,000 km and 1e8 m") {
  const Probed home = probe_at(WorldPos::origin());
  for (u32 s = 1; s < 4; ++s) {
    const WorldPos site = k_sites[s];
    const Probed far = probe_at(site);
    const f64 step = site_step(site);
    CHECK(far.ray.fraction == home.ray.fraction);
    CHECK(far.ray.normal == home.ray.normal);
    const DVec3 ray_off = (far.ray.position - site) - (home.ray.position - WorldPos{});
    CHECK(std::abs(ray_off.x) <= step);
    CHECK(std::abs(ray_off.y) <= step);
    CHECK(std::abs(ray_off.z) <= step);
    CHECK(far.cast.fraction == home.cast.fraction);
    const DVec3 cast_off = (far.cast.position - site) - (home.cast.position - WorldPos{});
    CHECK(length(cast_off) <= 2.0 * step);
    f64 worst = 0.0;
    for (u32 i = 0; i < home.sphere.size(); ++i)
      worst = std::max(worst, length(far.sphere[i] - home.sphere[i]));
    MESSAGE(site_name(s) << ": the ray's point off by (" << ray_off.x << ", " << ray_off.y << ", "
                         << ray_off.z << ") m, the cast's by " << length(cast_off)
                         << " m, the rolling sphere by at most " << worst << " m (f64's step "
                         << step << " m)");
    CHECK(worst < k_far_roll_tolerance_m);
  }
}

TEST_CASE("physics: a heightfield refuses a grid the backend cannot store") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  Vector<f32> heights;
  ShapeId field;

  HeightfieldDesc desc = make_slope(heights, 16, 0.0f, Vec3::zero());
  desc.sample_count = 15;  // odd: Jolt stores the field in 2x2 blocks
  CHECK(world.create_heightfield(desc, field) == Status::InvalidArgument);

  desc.sample_count = 2;  // fewer than two blocks across
  CHECK(world.create_heightfield(desc, field) == Status::InvalidArgument);

  desc = make_slope(heights, 16, 0.0f, Vec3::zero());
  desc.heights = desc.heights.subspan(0, 10);  // not sample_count squared
  CHECK(world.create_heightfield(desc, field) == Status::InvalidArgument);
}

TEST_CASE("physics: a convex hull and a compound build from engine data") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);

  const Vec3 tetra[4] = {Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f),
                         Vec3(0.0f, 0.0f, 1.0f)};
  ShapeId hull;
  REQUIRE(world.create_convex_hull(std::span<const Vec3>(tetra), hull) == Status::Ok);
  // Bounds come back in the frame the points were given in, not in the backend's
  // centre-of-mass frame: a hull built from points in [0, 1] reports [0, 1].
  Aabb3 bounds;
  REQUIRE(world.shape_bounds(hull, bounds));
  CHECK(std::abs(bounds.min.x) < 0.05f);
  CHECK(bounds.max.x == doctest::Approx(1.0f).epsilon(0.05));

  ShapeId unused;
  CHECK(world.create_convex_hull(std::span<const Vec3>(tetra).subspan(0, 3), unused) ==
        Status::InvalidArgument);

  ShapeId box_shape;
  REQUIRE(world.create_box(Vec3(0.5f, 0.5f, 0.5f), box_shape) == Status::Ok);
  CompoundChild children[2];
  children[0].shape = box_shape;
  children[0].transform.position = Vec3(-1.0f, 0.0f, 0.0f);
  children[1].shape = box_shape;
  children[1].transform.position = Vec3(1.0f, 0.0f, 0.0f);
  ShapeId compound;
  REQUIRE(world.create_compound(std::span<const CompoundChild>(children, 2), compound) ==
          Status::Ok);
  REQUIRE(world.shape_bounds(compound, bounds));
  CHECK(bounds.min.x == doctest::Approx(-1.5f).epsilon(0.02));
  CHECK(bounds.max.x == doctest::Approx(1.5f).epsilon(0.02));

  // A compound of one is a placed shape rather than a refusal.
  ShapeId single;
  REQUIRE(world.create_compound(std::span<const CompoundChild>(children, 1), single) == Status::Ok);
  REQUIRE(world.shape_bounds(single, bounds));
  CHECK(bounds.min.x == doctest::Approx(-1.5f).epsilon(0.02));
  CHECK(bounds.max.x == doctest::Approx(-0.5f).epsilon(0.02));
}

// **Shapes built on a worker are the shapes the world builds** (physics.md, "Shapes built on a
// worker"). Four threads each build a mesh and a compound of two of it while the world's thread
// makes bodies of its own; adopted, each is hit by a ray exactly where the same shapes made with
// `create_mesh` and `create_compound` are, and once released none is alive.
TEST_CASE("physics: shapes built on workers collide as the world's own") {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  // A unit box as triangles, wound outwards.
  const Vec3 corners[8] = {{-0.5f, 0, -0.5f}, {0.5f, 0, -0.5f}, {-0.5f, 1, -0.5f}, {0.5f, 1, -0.5f},
                           {-0.5f, 0, 0.5f},  {0.5f, 0, 0.5f},  {-0.5f, 1, 0.5f},  {0.5f, 1, 0.5f}};
  const u32 faces[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1},
                           {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
  Vector<u32> indices;
  for (const auto& f : faces) {
    for (const u32 v : {f[0], f[1], f[2], f[0], f[2], f[3]})
      indices.push_back(v);
  }
  const std::span<const Vec3> positions(corners);
  const std::span<const u32> triangles(indices.data(), indices.size());

  constexpr u32 k_threads = 4;
  BuiltShape meshes[k_threads];
  BuiltShape compounds[k_threads];
  Status results[k_threads] = {};
  {
    std::vector<std::thread> threads;
    for (u32 t = 0; t < k_threads; ++t) {
      threads.push_back(std::thread([&, t] {
        Status s = world.build_mesh(positions, triangles, meshes[t]);
        BuiltChild children[2];
        children[0].shape = &meshes[t];
        children[0].transform.position = Vec3(-1.0f, 0.0f, 0.0f);
        children[1].shape = &meshes[t];
        children[1].transform.position = Vec3(1.5f, 0.0f, 0.0f);
        if (s == Status::Ok)
          s = world.build_compound(std::span<const BuiltChild>(children, 2), compounds[t]);
        results[t] = s;
      }));
    }
    // The world's thread goes on making bodies of its own meanwhile.
    for (u32 k = 0; k < 8; ++k)
      (void)add_ground(world, Vec3(1.0f, 0.5f, 1.0f), place(Vec3(100.0f + 4.0f * k, 0.0f, 0.0f)));
    for (std::thread& thread : threads)
      thread.join();
  }
  CHECK(world.built_shape_count() == 2 * k_threads);

  // The world's own, for comparison.
  ShapeId mesh;
  REQUIRE(world.create_mesh(positions, triangles, mesh) == Status::Ok);
  CompoundChild own[2];
  own[0].shape = mesh;
  own[0].transform.position = Vec3(-1.0f, 0.0f, 0.0f);
  own[1].shape = mesh;
  own[1].transform.position = Vec3(1.5f, 0.0f, 0.0f);
  ShapeId compound;
  REQUIRE(world.create_compound(std::span<const CompoundChild>(own, 2), compound) == Status::Ok);
  const auto hit_of = [&](ShapeId shape, f32 z) {
    BodyDesc desc;
    desc.shape = shape;
    desc.motion = MotionType::Static;
    desc.layer = Layer::Static;
    desc.transform.position = place(Vec3(0.0f, 0.0f, z));
    BodyId body;
    REQUIRE(world.create_body(desc, body) == Status::Ok);
    RayHit hit;
    // Down at x = 1.7, over the second piece's top, slanted so the fraction carries every bit.
    REQUIRE(world.cast_ray(place(Vec3(1.7f, 5.0f, z + 0.1f)), Vec3(-0.01f, -10.0f, 0.03f), hit));
    CHECK(hit.body == body);
    return hit.fraction;
  };
  const f32 expect = hit_of(compound, 0.0f);
  for (u32 t = 0; t < k_threads; ++t) {
    REQUIRE(results[t] == Status::Ok);
    u64 bytes = 0;
    u32 tris = 0;
    REQUIRE(world.built_memory(meshes[t], false, bytes, tris));
    CHECK(tris == 12);
    const u32 before = world.shape_count();
    ShapeId adopted;
    REQUIRE(world.adopt_shape(compounds[t], adopted) == Status::Ok);
    CHECK(world.shape_count() == before + 1);
    // Released at once: the table's reference keeps it.
    compounds[t].reset();
    meshes[t].reset();
    CHECK(hit_of(adopted, 10.0f * static_cast<f32>(t + 1)) == expect);
  }
  CHECK(world.built_shape_count() == 0);
  BuiltShape empty;
  ShapeId none;
  CHECK(world.adopt_shape(empty, none) == Status::InvalidArgument);
}

namespace {

// A box dropped from five metres onto the ground, past a static block, through where a sensor may
// hang: where it was before every step and after the last, and what the events said.
struct Drop {
  Vector<BodyTransform> path;
  Vector<u32> begins;  // the steps whose events held a Begin with the sensor in it
  Vector<u32> ends;
  u32 persists = 0;
  u32 other_flagged = 0;    // events flagged as a sensor's that name neither the sensor nor the box
  u32 unflagged_named = 0;  // events that name the sensor and are not flagged
  u32 ground_contacts = 0;  // events of the box on the ground
};

constexpr f32 k_sensor_y = 3.0f;
constexpr f32 k_sensor_half = 0.25f;
constexpr f32 k_drop_half = 0.25f;

Drop drop_box(bool with_sensor) {
  World world;
  REQUIRE(world.init(small_world_options()) == Status::Ok);
  const BodyId ground = add_ground(world);
  ShapeId block_shape;
  REQUIRE(world.create_box(Vec3(0.05f, 0.05f, 0.05f), block_shape) == Status::Ok);
  BodyDesc block_desc;
  block_desc.shape = block_shape;
  block_desc.motion = MotionType::Static;
  block_desc.layer = Layer::Static;
  block_desc.transform.position = place(Vec3(0.8f, k_sensor_y, 0.0f));
  BodyId block;
  REQUIRE(world.create_body(block_desc, block) == Status::Ok);

  ShapeId box_shape;
  REQUIRE(world.create_box(Vec3(k_drop_half, k_drop_half, k_drop_half), box_shape) == Status::Ok);
  BodyDesc box_desc;
  box_desc.shape = box_shape;
  box_desc.transform.position = place(Vec3(0.0f, 5.0f, 0.0f));
  box_desc.allow_sleeping = false;
  BodyId box;
  REQUIRE(world.create_body(box_desc, box) == Status::Ok);

  // Made last, so every other body has the same handle and place with it and without it.
  BodyId sensor;
  if (with_sensor) {
    ShapeId sensor_shape;
    REQUIRE(world.create_box(Vec3(1.0f, k_sensor_half, 1.0f), sensor_shape) == Status::Ok);
    BodyDesc sensor_desc;
    sensor_desc.shape = sensor_shape;
    sensor_desc.motion = MotionType::Static;
    sensor_desc.layer = Layer::Static;
    sensor_desc.transform.position = place(Vec3(0.0f, k_sensor_y, 0.0f));
    sensor_desc.sensor = true;
    REQUIRE(world.create_body(sensor_desc, sensor) == Status::Ok);
  }

  Drop drop;
  BodyTransform transform;
  REQUIRE(world.body_transform(box, transform));
  drop.path.push_back(transform);
  for (u32 step = 0; step < 90; ++step) {
    REQUIRE(world.step() == Status::Ok);
    for (const ContactEvent& event : world.contact_events()) {
      const bool names_sensor = with_sensor && (event.a == sensor || event.b == sensor);
      const bool names_box = event.a == box || event.b == box;
      if (event.sensor && !(names_sensor && names_box)) ++drop.other_flagged;
      if (names_sensor && !event.sensor) ++drop.unflagged_named;
      if (names_box && (event.a == ground || event.b == ground)) ++drop.ground_contacts;
      if (!names_sensor) continue;
      if (event.phase == ContactPhase::Begin) drop.begins.push_back(step);
      if (event.phase == ContactPhase::Persist) ++drop.persists;
      if (event.phase == ContactPhase::End) drop.ends.push_back(step);
    }
    REQUIRE(world.body_transform(box, transform));
    drop.path.push_back(transform);
  }
  return drop;
}

}  // namespace

// **A sensor reports and does not push** (physics.md, "Sensors").
TEST_CASE("physics: a box falling through a sensor is told of once each way and falls the same") {
  const Drop with = drop_box(true);
  const Drop without = drop_box(false);

  // To the bit, down to the ground and at rest on it.
  REQUIRE(with.path.size() == without.path.size());
  CHECK(std::memcmp(with.path.data(), without.path.data(),
                    with.path.size() * sizeof(BodyTransform)) == 0);

  REQUIRE(with.begins.size() == 1);
  REQUIRE(with.ends.size() == 1);
  CHECK(with.begins[0] < with.ends[0]);
  CHECK(with.persists > 0);
  CHECK(with.other_flagged == 0);  // nor does the static block standing in it report anything
  CHECK(with.unflagged_named == 0);
  CHECK(with.ground_contacts > 0);
  CHECK(without.other_flagged == 0);
  CHECK(without.begins.empty());

  // A step looks for contacts where the bodies stand before it moves them, so what step n reports
  // is where the box was at its start: `path[n]`. A millimetre is allowed for the backend's own
  // collision tolerance, a tenth of one, and for the corners it rounds.
  const f64 top = static_cast<f64>(k_sensor_y + k_sensor_half + k_drop_half);
  const f64 bottom = static_cast<f64>(k_sensor_y - k_sensor_half - k_drop_half);
  constexpr f64 k_slack = 1.0e-3;
  CHECK(with.path[with.begins[0]].position.y <= top + k_slack);
  CHECK(with.path[with.begins[0] - 1].position.y > top - k_slack);
  CHECK(with.path[with.ends[0]].position.y < bottom + k_slack);
  CHECK(with.path[with.ends[0] - 1].position.y >= bottom - k_slack);
}

// **What a shape overlaps** (physics.md): five bodies in a row, by the origin and 419 km out, made
// in an order that is not the row's.
TEST_CASE("physics: an overlap finds every body it touches, once, in the order of their ids") {
  for (u32 s = 0; s < 2; ++s) {
    CAPTURE(site_name(s));
    const WorldPos site = k_sites[s];
    World world;
    REQUIRE(world.init(small_world_options()) == Status::Ok);
    ShapeId unit;
    REQUIRE(world.create_box(Vec3(0.5f, 0.5f, 0.5f), unit) == Status::Ok);
    // Three pieces along z in the compound's frame; the last is the one the row's line crosses.
    CompoundChild pieces[3];
    for (u32 i = 0; i < 3; ++i) {
      pieces[i].shape = unit;
      pieces[i].transform.position = Vec3(0.0f, 0.0f, -4.0f + 2.0f * static_cast<f32>(i));
    }
    ShapeId compound;
    REQUIRE(world.create_compound(std::span<const CompoundChild>(pieces, 3), compound) ==
            Status::Ok);

    // Body k of the row stands at x = 2 k.
    const u32 made[5] = {2, 0, 4, 1, 3};
    BodyId row[5];
    for (const u32 k : made) {
      BodyDesc desc;
      desc.shape = k == 2 ? compound : unit;
      desc.transform.position = place(Vec3(2.0f * static_cast<f32>(k), 1.0f, 0.0f), site);
      desc.motion = MotionType::Static;
      desc.layer = k == 1 ? Layer::Query : Layer::Static;
      REQUIRE(world.create_body(desc, row[k]) == Status::Ok);
    }
    world.optimize_broad_phase();

    // From x = -0.2 to 4.2: the first three, by 0.7, 1 and 0.7 m, and 1.3 m short of the fourth.
    ShapeId probe;
    REQUIRE(world.create_box(Vec3(2.2f, 0.4f, 0.4f), probe) == Status::Ok);
    BodyTransform at;
    at.position = place(Vec3(2.0f, 1.0f, 0.0f), site);
    Vector<OverlapHit> hits;
    REQUIRE(world.overlap_shape(probe, at, hits));
    REQUIRE(hits.size() == 3);
    CHECK(hits[0].body < hits[1].body);
    CHECK(hits[1].body < hits[2].body);
    for (const OverlapHit& hit : hits) {
      const bool first_three = hit.body == row[0] || hit.body == row[1] || hit.body == row[2];
      CHECK(first_three);
      CHECK(hit.child == (hit.body == row[2] ? 2u : 0u));
    }

    // The mask is the cast's: the one in Query is left out.
    REQUIRE(world.overlap_shape(probe, at, hits, LayerMask::of(Layer::Static)));
    REQUIRE(hits.size() == 2);
    CHECK(hits[0].body != row[1]);
    CHECK(hits[1].body != row[1]);

    // A sphere makes no shape and answers the same; inside a body, clear of its faces, it still
    // touches it.
    const u32 shapes = world.shape_count();
    REQUIRE(world.overlap_sphere(at.position, 1.6f, hits));
    CHECK(hits.size() == 3);
    REQUIRE(world.overlap_sphere(place(Vec3(6.0f, 1.0f, 0.0f), site), 0.1f, hits));
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].body == row[3]);
    CHECK(world.shape_count() == shapes);

    // The compound asks too, and its place is its own origin's, not its centre of mass's. Its
    // pieces stand at -4, -2 and 0 along z from there, so from z = 4 they are at 0, 2 and 4 and the
    // first is on the fourth body. Placed by the centre of mass, at -2, they would be at 2, 4 and
    // 6, the nearest a metre clear of it.
    BodyTransform beside;
    beside.position = place(Vec3(6.0f, 1.0f, 4.0f), site);
    REQUIRE(world.overlap_shape(compound, beside, hits));
    REQUIRE(hits.size() == 1);
    CHECK(hits[0].body == row[3]);

    // Nothing there, no such shape, no radius: false, and the list is emptied each time.
    CHECK_FALSE(world.overlap_sphere(place(Vec3(2.0f, 9.0f, 0.0f), site), 0.5f, hits));
    CHECK(hits.empty());
    CHECK_FALSE(world.overlap_shape(ShapeId{}, at, hits));
    CHECK_FALSE(world.overlap_sphere(at.position, 0.0f, hits));
    // A surface is not a shape to ask with; it is one to find.
    const Vec3 corners[3] = {{-9.0f, 0.0f, -9.0f}, {0.0f, 0.0f, 9.0f}, {9.0f, 0.0f, -9.0f}};
    const u32 triangle[3] = {0, 1, 2};
    ShapeId mesh;
    REQUIRE(world.create_mesh(std::span<const Vec3>(corners), std::span<const u32>(triangle),
                              mesh) == Status::Ok);
    CHECK_FALSE(world.overlap_shape(mesh, at, hits));
    BodyDesc mesh_desc;
    mesh_desc.shape = mesh;
    mesh_desc.motion = MotionType::Static;
    mesh_desc.layer = Layer::Static;
    mesh_desc.transform.position = place(Vec3(0.0f, -20.0f, 0.0f), site);
    BodyId sheet;
    REQUIRE(world.create_body(mesh_desc, sheet) == Status::Ok);
    // Crossing the triangle, with its centre above it and then below: both sides are touched.
    for (const f32 side : {0.2f, -0.2f}) {
      REQUIRE(world.overlap_sphere(place(Vec3(0.0f, -20.0f + side, 0.0f), site), 0.5f, hits));
      REQUIRE(hits.size() == 1);
      CHECK(hits[0].body == sheet);
    }
  }
}
