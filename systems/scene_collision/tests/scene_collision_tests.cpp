// The scene's collision round a walker (scene_collision.h; docs/subsystems/scene_collision.md),
// with no device and no generator capability: a ground provider and a placement generator of the
// test's own, and a scene built in memory from meshes whose DAGs the geometry module builds — so
// every case runs in every configuration that has the capability.

#include <core/containers/flat_map.h>
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/page_source.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/placement_tiles.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::scene_collision;

namespace {

// The world's frame round the origin, where the cases below author their scenes: a point (x, z)
// on the ground, a point in the world from one in that frame, and back (ADR-0053).
WorldPos wp(f32 x, f32 z) { return WorldPos{static_cast<f64>(x), 0.0, static_cast<f64>(z)}; }
WorldPos place(Vec3 local) { return absolute(WorldPos::origin(), local); }
Vec3 local_of(WorldPos p) { return relative(p, WorldPos::origin()); }

// ---- a ground of the test's own
// -------------------------------------------------------------------

// A tilted plane with a gentle saddle in it, still or moving: `speed` metres a game second along
// +x for a ripple on top of it, which is what a time-lapse moves; or the whole plane rising at
// `rise` metres a game second until `turn` and falling as fast after it.
struct TestGround {
  f32 ripple = 0.0f;  // metres of ripple height; 0 is a still ground
  f32 speed = 0.0f;
  f32 rise = 0.0f;
  f32 turn = 0.0f;
  f64 own_time = 0.0;
};

f32 ground_at(const TestGround& g, f32 x, f32 z, f64 t) noexcept {
  f32 base = 1.0f + 0.05f * x + 0.02f * z + 0.0005f * x * z;
  if (g.rise != 0.0f) {
    const f32 s = static_cast<f32>(t);
    base = base + g.rise * (s < g.turn ? s : 2.0f * g.turn - s);
  }
  if (g.ripple == 0.0f) return base;
  const f32 phase = 0.35f * (x - g.speed * static_cast<f32>(t)) + 0.1f * z;
  return base + g.ripple * std::sin(phase);
}

void ground_destroy(void*) noexcept {}
f32 ground_height(const void* s, f32 x, f32 z) noexcept {
  const auto* g = static_cast<const TestGround*>(s);
  return ground_at(*g, x, z, g->own_time);
}
bool ground_evaluate(const void* s, f64 time, const scene_gen::Lattice& lattice, i32 i0, i32 j0,
                     u32 nx, u32 nz, u32, u32, std::span<f32> heights) noexcept {
  const auto* g = static_cast<const TestGround*>(s);
  for (u32 j = 0; j < nz; ++j)
    for (u32 i = 0; i < nx; ++i)
      heights[j * nx + i] = ground_at(*g, lattice.x(i0 + static_cast<i32>(i)),
                                      lattice.z(j0 + static_cast<i32>(j)), time);
  return true;
}
f64 ground_travel(const void* s, f64 from, f64 to, i64) noexcept {
  return std::fabs(static_cast<f64>(static_cast<const TestGround*>(s)->speed) * (to - from));
}
constexpr scene_gen::GroundOps k_still_ops{.destroy = &ground_destroy, .height = &ground_height};
constexpr scene_gen::GroundOps k_moving_ops{.destroy = &ground_destroy,
                                            .height = &ground_height,
                                            .evaluate = &ground_evaluate,
                                            .travel_m = &ground_travel};

// ---- meshes, and a scene of them
// ------------------------------------------------------------------

struct MeshSource {
  Vector<Vec3> positions;
  Vector<u32> indices;
};

// A box on the ground: its base at y = 0, centred in x and z, faces wound outwards.
MeshSource box_mesh(Vec3 half) {
  MeshSource m;
  for (u32 k = 0; k < 8; ++k) {
    m.positions.push_back(Vec3{(k & 1) ? half.x : -half.x, (k & 2) ? 2.0f * half.y : 0.0f,
                               (k & 4) ? half.z : -half.z});
  }
  const u32 faces[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1},
                           {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
  for (const auto& f : faces) {
    const u32 tri[6] = {f[0], f[1], f[2], f[0], f[2], f[3]};
    for (const u32 v : tri)
      m.indices.push_back(v);
  }
  return m;
}

// A ball of radius `r`: an octahedron subdivided `levels` times and pushed out to the sphere, which
// is only a square root a vertex — thousands of triangles, several levels of DAG.
MeshSource ball_mesh(f32 r, u32 levels) {
  MeshSource m;
  m.positions = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  m.indices = {0, 2, 4, 2, 1, 4, 1, 3, 4, 3, 0, 4, 2, 0, 5, 1, 2, 5, 3, 1, 5, 0, 3, 5};
  for (u32 l = 0; l < levels; ++l) {
    Vector<u32> next;
    FlatMap<u64, u32> midpoints;  // one vertex an edge, so the ball stays welded
    for (u32 t = 0; t + 2 < m.indices.size(); t += 3) {
      const u32 a = m.indices[t];
      const u32 b = m.indices[t + 1];
      const u32 c = m.indices[t + 2];
      auto mid = [&](u32 p, u32 q) {
        const u64 key = p < q ? (u64{p} << 32 | q) : (u64{q} << 32 | p);
        if (const u32* seen = midpoints.find_value(key)) return *seen;
        m.positions.push_back(normalize((m.positions[p] + m.positions[q]) * 0.5f));
        midpoints.insert(key, m.positions.size() - 1);
        return m.positions.size() - 1;
      };
      const u32 ab = mid(a, b);
      const u32 bc = mid(b, c);
      const u32 ca = mid(c, a);
      const u32 tris[12] = {a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca};
      for (const u32 v : tris)
        next.push_back(v);
    }
    m.indices = std::move(next);
  }
  for (Vec3& p : m.positions)
    p = normalize(p) * r;
  return m;
}

// A scene as `load_scene` would leave it for the consumer: the meshes' DAGs merged with a part
// each, the instances in GPU shape, no terrain mesh.
void build_scene(std::span<const MeshSource> meshes,
                 std::span<const renderer::SceneInstance> placed, renderer::SceneData& scene) {
  Vector<geometry::ClusterLodMesh> lods;
  for (const MeshSource& m : meshes) {
    geometry::ClusterLodMesh lod;
    std::string error;
    REQUIRE_MESSAGE(
        geometry::build_cluster_lod(std::span<const Vec3>(m.positions.data(), m.positions.size()),
                                    std::span<const u32>(m.indices.data(), m.indices.size()),
                                    geometry::ClusterLodOptions{}, lod, &error),
        error);
    lods.push_back(std::move(lod));
  }
  std::string error;
  REQUIRE_MESSAGE(geometry::merge_cluster_meshes(
                      std::span<const geometry::ClusterLodMesh>(lods.data(), lods.size()),
                      scene.lod, scene.parts, &error),
                  error);
  scene.mesh_fit.resize(scene.parts.size(), Mat4::identity());
  scene.terrain_mesh = ~0u;
  u32 first = 0;
  for (const renderer::SceneInstance& i : placed) {
    gfx::InstanceDesc desc;
    REQUIRE(renderer::make_instance(scene, i, first, desc, &error));
    first += scene.parts[i.mesh].cluster_count;
    scene.instances.push_back(desc);
  }
  scene.pair_count = first;
}

world::RingParams ring(u32 budget = 0) {
  world::RingParams p;
  p.tile_size = 32.0f;
  p.ring_count = 1;
  for (f32& r : p.radius)
    r = 0.0f;
  p.radius[0] = 1.5f;
  p.max_activations = budget;
  p.max_deactivations = 2 * budget;
  return p;
}

sim::ObserverSet at(f32 x, f32 z) {
  sim::ObserverSet set;
  set.add(WorldPos{static_cast<f64>(x), 0.0, static_cast<f64>(z)}, 1.0f);
  return set;
}

physics::WorldOptions physics_options() {
  physics::WorldOptions o;
  o.max_bodies = 1024;
  o.max_body_pairs = 4096;
  o.max_contact_constraints = 4096;
  return o;
}

// Straight down onto whatever is at (x, z).
bool hit_below(const physics::World& world, f32 x, f32 z, f32& y) {
  physics::RayHit hit;
  if (!world.cast_ray(place(Vec3{x, 500.0f, z}), Vec3{0.0f, -1000.0f, 0.0f}, hit)) return false;
  y = local_of(hit.position).y;
  return true;
}

}  // namespace

TEST_CASE("scene_collision: the ground is a heightfield a tile, on the provider's lattice") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  Config config;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);

  // The 3 x 3 tiles round the observer's own, a heightfield each and nothing else.
  CHECK(world.ring().active_count() == 9);
  CHECK(collision.stats().tiles == 9);
  CHECK(collision.stats().bodies == 9);
  CHECK(collision.stats().placements == 0);
  CHECK(physics.body_count() == 9);
  // 34 x 34 samples a tile: 33 a metre apart cover it, and the backend wants an even count.
  CHECK(collision.stats().ground_samples == 9u * 34u * 34u);
  MESSAGE("a 32 m tile at 1 m: " << collision.stats().ground_bytes / 9
                                 << " bytes of heightfield in the backend, "
                                 << 34u * 34u * sizeof(f32) << " of heights on the CPU");
  CHECK(collision.stats().ground_bytes > 0);

  // On a lattice point the collision is the provider's height, less the backend's quantization;
  // between them the backend's triangulation, which `ground_height` reproduces.
  f32 worst_lattice = 0.0f;
  f32 worst_between = 0.0f;
  for (i32 i = -30; i <= 60; i += 7) {
    for (i32 j = -30; j <= 60; j += 9) {
      const f32 x = static_cast<f32>(i);
      const f32 z = static_cast<f32>(j);
      f32 hit = 0.0f;
      f32 held = 0.0f;
      REQUIRE(hit_below(physics, x, z, hit));
      REQUIRE(collision.ground_height(wp(x, z), held));
      worst_lattice = std::max(worst_lattice, std::fabs(hit - ground_at(g, x, z, 0.0)));
      CHECK(held == doctest::Approx(ground_at(g, x, z, 0.0)).epsilon(1.0e-6));
      const f32 xb = x + 0.37f;
      const f32 zb = z + 0.61f;
      REQUIRE(hit_below(physics, xb, zb, hit));
      REQUIRE(collision.ground_height(wp(xb, zb), held));
      worst_between = std::max(worst_between, std::fabs(hit - held));
    }
  }
  MESSAGE("the ground's collision against the provider: "
          << worst_lattice << " m at worst on the lattice (quantization), " << worst_between
          << " m between the triangulation and the backend's");
  CHECK(worst_lattice < 0.01f);
  CHECK(worst_between < 0.01f);
  f32 unused = 0.0f;
  CHECK_FALSE(collision.ground_height(wp(500.0f, 500.0f), unused));  // no tile held there
}

namespace {

// A tile source of the test's own that is not the provider: a steeper plane, as a tile set built
// ahead of time would be something other than the scene's generator (renderer.md, "The ground from
// the world's tiles").
bool other_heights(const void*, f64, i64 spacing_mm, i64, i32 i0, i32 j0, u32 nx, u32 nz, u32, u32,
                   std::span<f32> out) noexcept {
  for (u32 j = 0; j < nz; ++j) {
    for (u32 i = 0; i < nx; ++i) {
      const f32 x =
          static_cast<f32>(static_cast<f64>((i0 + static_cast<i64>(i)) * spacing_mm) / 1000.0);
      const f32 z =
          static_cast<f32>(static_cast<f64>((j0 + static_cast<i64>(j)) * spacing_mm) / 1000.0);
      out[static_cast<usize>(j) * nx + i] = 3.0f + 0.25f * x - 0.125f * z;
    }
  }
  return true;
}
constexpr scene_gen::TileSourceOps k_other_ops{.heights = &other_heights};

}  // namespace

TEST_CASE("scene_collision: the ground walked on is the tile source's the renderer draws from") {
  // Handed a tile source — the renderer's, when it draws the world's tiles — the collision's ground
  // is that source's heights, and not the provider's: what is walked on is what is drawn
  // (ADR-0050). Without one it is the provider seen as tiles, its own heights (the case above).
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  const scene_gen::TileSource other{&k_other_ops, nullptr};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, Config{}, &error, &other), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);
  REQUIRE(collision.stats().tiles == 9);
  u32 off = 0;
  for (i32 i = -30; i <= 60; i += 7) {
    for (i32 j = -30; j <= 60; j += 9) {
      const f32 x = static_cast<f32>(i);
      const f32 z = static_cast<f32>(j);
      f32 held = 0.0f;
      REQUIRE(collision.ground_height(wp(x, z), held));
      off += held == 3.0f + 0.25f * x - 0.125f * z ? 0u : 1u;
    }
  }
  CHECK(off == 0);
}

namespace {

// A tile source whose heights are a function of the lattice indices alone, periodic every 16
// points: at a metre's spacing the same ground repeats every 16 m, so a site a whole number of
// 16 m out stands on exactly the ground the origin does, and any difference is the collision's.
bool periodic_heights(const void*, f64, i64, i64, i32 i0, i32 j0, u32 nx, u32 nz, u32, u32,
                      std::span<f32> out) noexcept {
  for (u32 j = 0; j < nz; ++j) {
    for (u32 i = 0; i < nx; ++i) {
      const i64 a = (i64{i0} + i) & 15;
      const i64 b = (i64{j0} + j) & 15;
      out[static_cast<usize>(j) * nx + i] = 2.0f +
                                            0.015625f * static_cast<f32>((a * 7 + b * 3) % 11) +
                                            0.0078125f * static_cast<f32>(a);
    }
  }
  return true;
}
constexpr scene_gen::TileSourceOps k_periodic_ops{.heights = &periodic_heights};

// The ADR-0053 far sites (physics_test_support.h's), each a whole number of 16 m.
constexpr WorldPos k_far_sites[] = {
    WorldPos{419072.0, 0.0, -419072.0},
    WorldPos{10000000.0, 0.0, 10000000.0},
    WorldPos{100000000.0, 0.0, -100000000.0},
};
constexpr const char* k_far_names[] = {"419 km", "10,000 km", "1e8 m"};

// The collision ring's observer, where the site is: `sim::ObserverSet` takes a `WorldPos`.
sim::ObserverSet observer_at(WorldPos p) {
  sim::ObserverSet set;
  set.add(p, 1.0f);
  return set;
}

struct FarGround {
  Vector<f32> lattice;  // ground_height on the window's lattice points
  Vector<f32> between;  // and between them
  Vector<f32> hits;     // a ray straight down onto the heightfield there, from the site
  Vector<DVec3> walk;   // a character's feet from the site, a step at a time
};

// The ring round `site` + (16, 16), the ground read on a 24 x 24 window of its lattice and between
// its points, cast down onto, and walked across a tile's edge.
FarGround far_ground(WorldPos site) {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  const scene_gen::TileSource periodic{&k_periodic_ops, nullptr};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, Config{}, &error, &periodic), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(observer_at(site + DVec3{16.0, 0.0, 16.0}), 0, true);
  REQUIRE(collision.stats().tiles == 9);
  FarGround out;
  for (i32 j = 0; j < 24; ++j) {
    for (i32 i = 0; i < 24; ++i) {
      const DVec3 p{static_cast<f64>(i), 0.0, static_cast<f64>(j)};
      f32 h = 0.0f;
      REQUIRE(collision.ground_height(site + p, h));
      out.lattice.push_back(h);
      // 0.375 and 0.6875 of a metre: whole 1024ths, so exact in f64 at every site.
      REQUIRE(collision.ground_height(site + p + DVec3{0.375, 0.0, 0.6875}, h));
      out.between.push_back(h);
      physics::RayHit hit;
      REQUIRE(
          physics.cast_ray(site + p + DVec3{0.375, 50.0, 0.6875}, Vec3{0.0f, -100.0f, 0.0f}, hit));
      out.hits.push_back(static_cast<f32>(hit.position.y - site.y));
    }
  }
  // Across the edge between tiles (0, 0) and (1, 0), on the ground the ring holds.
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  f32 y = 0.0f;
  REQUIRE(collision.ground_height(site + DVec3{20.0, 0.0, 12.0}, y));
  REQUIRE(body.create(physics, c, site + DVec3{20.0, static_cast<f64>(y) + 0.02, 12.0}) ==
          physics::Status::Ok);
  physics::CharacterInput east;
  east.move = Vec3{1.0f, 0.0f, 0.25f};
  for (u32 k = 0; k < 2400; ++k) {
    REQUIRE(body.step(east) == physics::Status::Ok);
    out.walk.push_back(body.feet() - site);
  }
  return out;
}

}  // namespace

// **Far from the origin, the ground walked on is the tile source's to the bit** (ADR-0053;
// scene_collision.md, "Far from the origin"). A tile's heightfield stands at its corner in f64 and
// a height is asked for in millimetres from the tile's lattice window, so on a lattice point 1e8 m
// out `ground_height` is the source's own float, between points it is the origin's interpolation to
// the bit, a ray down onto the backend's field lands where it lands by the origin, and a character
// walks across a tile's edge as it does by the origin. Until 2026-10-05 the field was offset by its
// corner in float32 and asked for at float32 feet: 3.1 cm off at 419 km, metres at 1e8 m.
//
// The heights and the field are bit-identical at every site. The walk is held to a millimetre: it
// measured 0 at 419 km, 1.4 um at 10,000 km and 85 um at 1e8 m (2026-10-05, MSVC), where f64 steps
// by 15 nm and ten seconds of a capsule stepping up and down a field of 15-degree facets carry
// those roundings through the backend's step-up and stick-to-floor decisions.
TEST_CASE("scene_collision: the ground at 419 km, 10,000 km and 1e8 m is the tile source's") {
  const FarGround home = far_ground(WorldPos::origin());
  for (u32 s = 0; s < 3; ++s) {
    const FarGround far = far_ground(k_far_sites[s]);
    u32 off_lattice = 0;
    u32 off_between = 0;
    f32 worst_hit = 0.0f;
    for (u32 k = 0; k < home.lattice.size(); ++k) {
      off_lattice += far.lattice[k] == home.lattice[k] ? 0u : 1u;
      off_between += far.between[k] == home.between[k] ? 0u : 1u;
      worst_hit = std::max(worst_hit, std::fabs(far.hits[k] - home.hits[k]));
    }
    f64 worst_walk = 0.0;
    for (u32 k = 0; k < home.walk.size(); ++k)
      worst_walk = std::max(worst_walk, length(far.walk[k] - home.walk[k]));
    MESSAGE(std::string(k_far_names[s])
            << ": " << off_lattice << " lattice heights and " << off_between
            << " between them off the origin's; the backend's field " << worst_hit
            << " m off; a walk across a tile's edge " << worst_walk << " m off; it walked "
            << length(far.walk.back() - far.walk.front()) << " m");
    CHECK(off_lattice == 0);
    CHECK(off_between == 0);
    CHECK(worst_hit <= 1.0e-6f);
    CHECK(worst_walk < 1.0e-3);
  }
  // And the lattice heights are the source's: the window's first point is (0, 0) of the period.
  f32 expect[1] = {0.0f};
  REQUIRE(periodic_heights(nullptr, 0.0, 1000, 0, 0, 0, 1, 1, 0, 1, std::span<f32>(expect, 1)));
  CHECK(home.lattice[0] == expect[0]);
}

// **A scene read whole collides where its instances stand, anywhere** (ADR-0053; docs: "Far from
// the origin"). A piece's place is read from the instance as the GPU holds it — its cell and the
// 3x4's translation column, summed in f64 — and its compound child is that place less the tile's
// corner. Until 2026-10-05 it was the renderer's float32 world matrix, which 419 km out put this
// box's face 1 mm off (its x, 419,087.407 m, rounded to a float's 3.1 cm), 10,000 km out up to half
// a metre and 1e8 m out up to 4 m. A ray along +x meets the box's west face at the same distance
// from the site at every site, to a micrometre (measured: the same bits).
TEST_CASE("scene_collision: a scene read whole collides where its instances stand, far out too") {
  const MeshSource meshes[] = {box_mesh(Vec3{1.0f, 0.5f, 0.75f})};
  // Whole 1024ths of a metre into the site's tile (0, 0), and not on a float's 3.1 cm grid there.
  const Vec3 offset{16.4072265625f, 0.0f, 16.5927734375f};
  const auto west_face = [&](WorldPos site) {
    renderer::SceneInstance placed;
    placed.mesh = 0;
    placed.transform.position = offset;
    placed.origin = site;
    renderer::SceneData scene;
    build_scene(meshes, std::span<const renderer::SceneInstance>(&placed, 1), scene);
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    world.update(observer_at(site + DVec3{16.0, 0.0, 16.0}), 0, true);
    REQUIRE(collision.stats().placements == 1);
    physics::RayHit hit;
    const DVec3 from{static_cast<f64>(offset.x) - 5.0, 0.5, static_cast<f64>(offset.z)};
    REQUIRE(physics.cast_ray(site + from, Vec3{10.0f, 0.0f, 0.0f}, hit));
    return hit.position - site;
  };
  const DVec3 home = west_face(WorldPos::origin());
  MESSAGE("by the origin the west face is at x = " << home.x << " (the box's: "
                                                   << static_cast<f64>(offset.x) - 1.0 << ")");
  CHECK(std::fabs(home.x - (static_cast<f64>(offset.x) - 1.0)) < 1.0e-4);
  for (u32 s = 0; s < 3; ++s) {
    const DVec3 far = west_face(k_far_sites[s]);
    MESSAGE(std::string(k_far_names[s])
            << ": the west face " << length(far - home) << " m from where it is by the origin");
    CHECK(length(far - home) <= 1.0e-6);
  }
}

TEST_CASE("scene_collision: bodies come and go with the walker's ring, within its budget") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  // A post in every tile the walk below crosses, so a tile is two bodies — the ground and its
  // compound — and the ring holds eighteen at once.
  const MeshSource meshes[] = {box_mesh(Vec3{0.5f, 1.0f, 0.5f})};
  Vector<renderer::SceneInstance> posts;
  for (i32 tx = -3; tx < 70; ++tx) {
    for (i32 tz = -1; tz <= 1; ++tz) {
      renderer::SceneInstance i;
      i.transform.position =
          Vec3{static_cast<f32>(tx) * 32.0f + 16.0f, 0.0f, static_cast<f32>(tz) * 32.0f + 16.0f};
      posts.push_back(i);
    }
  }
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(posts.data(), posts.size()), scene);
  physics::World physics;
  // A small world — it never holds more than twenty bodies — so its broadphase has few nodes to
  // spare, as a busy one would. (The ring-change bench, which adds six bodies an update, is what
  // ran a world's broadphase out of nodes before the consumer's `commit` rebuilt it; these walks
  // add fewer at a time and do not, but hold that thousands of changes leave nothing behind.)
  physics::WorldOptions options = physics_options();
  options.max_bodies = 256;
  REQUIRE(physics.init(options) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, Config{}, &error), error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());

  // Two tiles an update, the nearest first: the observer's own tile is among the first two.
  world.update(at(16.0f, 16.0f), 0);
  CHECK(collision.stats().tiles == 2);
  f32 y = 0.0f;
  CHECK(collision.ground_height(wp(10.0f, 10.0f), y));
  for (u64 t = 1; t < 6; ++t)
    world.update(at(16.0f, 16.0f), t);
  CHECK(collision.stats().tiles == 9);

  // Two kilometres east and back at a metre an update: tiles are let go behind as they come in
  // ahead, and what the physics world holds is always what the consumer says it holds.
  u32 most = 0;
  f32 x = 16.0f;
  for (u64 t = 6; t < 4006; ++t) {
    x += t < 2006 ? 1.0f : -1.0f;
    world.update(at(x, 16.0f), t);
    most = std::max(most, collision.stats().tiles);
    REQUIRE(physics.body_count() == collision.stats().bodies);
    REQUIRE(collision.stats().tiles == world.ring().active_count());
    // The walker's own tile is always held.
    REQUIRE(collision.ground_height(wp(x, 16.0f), y));
    REQUIRE(y == doctest::Approx(ground_at(g, x, 16.0f, 0.0)).epsilon(1.0e-5));
  }
  const Stats& s = collision.stats();
  MESSAGE("2 km east and back: at most " << most << " tiles held, " << s.activated << " activated, "
                                         << s.deactivated << " let go, " << s.bodies_created
                                         << " bodies made and " << s.bodies_destroyed
                                         << " destroyed");
  CHECK(most <= 12);
  CHECK(s.bodies_created - s.bodies_destroyed == s.bodies);
  CHECK(s.activated > 300);
  CHECK(s.max_bodies <= 24);
  CHECK(s.max_bodies >= 18);
  CHECK(s.failures == 0);

  // And a tile an update with no budget, east for sixty tiles and back, ten times over: three tiles
  // in and three out every update, seven thousand bodies made and let go.
  u64 tick = 4006;
  for (u32 lap = 0; lap < 10; ++lap) {
    for (u32 step = 0; step < 120; ++step) {
      const u32 leg = step < 60 ? step : 119 - step;
      const f32 cx = 16.0f + 32.0f * static_cast<f32>(leg);
      world.update(at(cx, 16.0f), tick++, true);
      REQUIRE(physics.body_count() == collision.stats().bodies);
      REQUIRE(collision.ground_height(wp(cx, 16.0f), y));
    }
  }
  MESSAGE("then " << collision.stats().bodies_created << " bodies made in all, "
                  << collision.stats().bodies_destroyed << " destroyed");
  CHECK(collision.stats().bodies_created > 7000);
  CHECK(collision.stats().failures == 0);
}

TEST_CASE("scene_collision: a scene read whole collides as its instances, a proxy a mesh") {
  const MeshSource meshes[] = {box_mesh(Vec3{2.0f, 1.5f, 0.25f}), ball_mesh(1.0f, 3)};
  Vector<renderer::SceneInstance> placed;
  // A wall of five boxes along z = 20, x from -8 to 8, and three balls.
  for (u32 k = 0; k < 5; ++k) {
    renderer::SceneInstance i;
    i.mesh = 0;
    i.transform.position = Vec3{-8.0f + 4.0f * static_cast<f32>(k), 0.0f, 20.0f};
    placed.push_back(i);
  }
  for (u32 k = 0; k < 3; ++k) {
    renderer::SceneInstance i;
    i.mesh = 1;
    i.transform.position = Vec3{-20.0f + 6.0f * static_cast<f32>(k), 1.0f, -12.0f};
    placed.push_back(i);
  }
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(placed.data(), placed.size()),
              scene);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  // No ground provider: flat ground stands in, as a box.
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);

  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  CHECK_FALSE(collision.streamed());
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(0.0f, 8.0f), 0, true);

  // Every piece within the held tiles, counted once for every tile its bounds reach — the box
  // across the tile edge at x = 0 is in tiles (-1, 0) and (0, 0) — and one proxy a mesh however
  // many instances. Three tiles hold pieces: the wall's two and the balls' one.
  const Stats& s = collision.stats();
  CHECK(s.proxies == 2);
  CHECK(s.placements == 9);
  CHECK(s.bodies == 3);
  MESSAGE("three compounds of nine pieces: " << s.compound_bytes << " bytes; two proxies of "
                                             << s.proxy_triangles << " triangles: " << s.proxy_bytes
                                             << " bytes");
  CHECK(s.compound_bytes > 0);
  CHECK(s.proxy_bytes > 0);
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 0.3f, 20.0f, top));
  CHECK(top == doctest::Approx(3.0f).epsilon(1.0e-3));  // the wall's top
  REQUIRE(hit_below(physics, -14.0f, -12.0f, top));
  CHECK(top > 1.9f);  // the middle ball's top, at 2 m less its facets

  // And a character walking north into the wall is stopped at it.
  physics::CharacterBody walker;
  physics::CharacterConfig c;
  c.step_hz = 240;
  REQUIRE(walker.create(physics, c, place(Vec3{0.3f, 0.02f, 12.0f})) == physics::Status::Ok);
  physics::CharacterInput north;
  north.move = Vec3{0.0f, 0.0f, 1.0f};
  for (u32 k = 0; k < 8 * 240; ++k)
    REQUIRE(walker.step(north) == physics::Status::Ok);
  const f32 face = 20.0f - 0.25f;
  MESSAGE("walked north into the wall's face at z " << face << ": stopped at z "
                                                    << local_of(walker.state().position).z);
  CHECK(local_of(walker.state().position).z < face - c.radius + 0.03f);
  CHECK(local_of(walker.state().position).z > face - c.radius - 0.1f);
}

TEST_CASE("scene_collision: a tree's fronds are walked through and its trunk stops the walker") {
  // One mesh of two parts, as a generated palm's motion contract names them: a trunk 0.4 m square
  // and 4 m tall at z = 20, and a "frond" across the path — a slab 2 m wide from z = 16 to 19.7,
  // from 0.6 to 1.6 m up, which a walker cannot step over — that is part 1.
  MeshSource tree = box_mesh(Vec3{0.2f, 2.0f, 0.2f});
  for (Vec3& p : tree.positions)
    p.z += 20.0f;
  const MeshSource slab = box_mesh(Vec3{1.0f, 0.5f, 1.85f});
  const u32 base = tree.positions.size();
  for (const Vec3& p : slab.positions)
    tree.positions.push_back(Vec3{p.x, p.y + 0.6f, p.z + 17.85f});
  for (const u32 i : slab.indices)
    tree.indices.push_back(base + i);
  const MeshSource meshes[] = {tree};
  renderer::SceneInstance at_origin;
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(&at_origin, 1), scene);
  scene.sources.resize(scene.parts.size());
  renderer::SourceMesh& source = scene.sources[0];
  source.species = "date_palm";
  source.structural_parts.push_back(
      geometry::ClusterFileStructuralPart{0, 0.2f, 0.2f, geometry::k_structural_load_bearing});
  source.structural_parts.push_back(geometry::ClusterFileStructuralPart{1, 0.0f, 0.0f, 0u});
  geometry::ClusterFileMotionPart trunk;
  trunk.pivot = Vec3{0.0f, 0.0f, 20.0f};
  trunk.direction = Vec3{0.0f, 1.0f, 0.0f};
  trunk.length = 4.0f;
  geometry::ClusterFileMotionPart frond;
  frond.pivot = Vec3{0.0f, 1.1f, 19.8f};
  frond.direction = Vec3{0.0f, 0.0f, -1.0f};
  frond.length = 3.7f;
  frond.parent = 0;
  source.motion_parts.push_back(trunk);
  source.motion_parts.push_back(frond);
  const geometry::ClusterMeshPart& part = scene.parts[0];
  const u32 vertices = scene.lod.mesh.vertices.size() - part.first_vertex;
  for (u32 v = 0; v < vertices; ++v) {
    const Vec3 p = scene.lod.mesh.vertices[part.first_vertex + v];
    geometry::ClusterFileMotionVertex record;
    record.part = p.z < 19.75f ? 1 : 0;  // the slab's vertices are the frond's
    source.motion_vertices.push_back(record);
  }
  REQUIRE(source.has_motion());

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(0.0f, 16.0f), 0, true);
  const Stats& s = collision.stats();
  MESSAGE("the tree's proxy: " << s.proxy_triangles << " triangles kept, "
                               << s.flora_triangles_left_out << " of the frond left out");
  CHECK(s.flora_triangles_left_out >= 12);  // the slab's twelve, at least
  CHECK(s.proxy_triangles >= 10);           // the trunk's box, less its bottom face at most
  // Nothing stands where the slab is: straight down at its middle meets the floor.
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 0.5f, 17.5f, top));
  CHECK(top == doctest::Approx(0.0f).epsilon(1.0e-3));

  // A walker going north walks through the frond and is stopped by the trunk.
  physics::CharacterBody walker;
  physics::CharacterConfig c;
  c.step_hz = 240;
  REQUIRE(walker.create(physics, c, place(Vec3{0.0f, 0.02f, 12.0f})) == physics::Status::Ok);
  physics::CharacterInput north;
  north.move = Vec3{0.0f, 0.0f, 1.0f};
  for (u32 k = 0; k < 8 * 240; ++k)
    REQUIRE(walker.step(north) == physics::Status::Ok);
  const f32 face = 20.0f - 0.2f;
  const f32 z = local_of(walker.state().position).z;
  MESSAGE("walked north through the frond into the trunk's face at z " << face << ": stopped at z "
                                                                       << z);
  CHECK(z > 16.0f);  // past where the slab would have stopped it
  CHECK(z < face - c.radius + 0.03f);
  CHECK(z > face - c.radius - 0.1f);
}

TEST_CASE(
    "scene_collision: a walker passes a fern, a tuft and a thin stem and stops at a hazel's") {
  // The understory's contract (flora.md, "The understory"): part 0 is the root, with no
  // geometry; a fern's fronds, a tuft's blades and a herb's leaves are parts of no wood and no
  // flag; a shrub's stem is a part whose structural row is flagged a collider when it is at least
  // 1.25 cm thick at the ground. Three slabs across the path a walker cannot step over: a frond
  // (part 1, no wood) at z = 10, a thin stem (part 2, 9 mm, no flag) at z = 14, and a hazel's
  // stem (part 3, 22 mm, flagged) at z = 18.
  MeshSource plant;
  const f32 at_z[3] = {10.0f, 14.0f, 18.0f};
  for (const f32 z : at_z) {
    const MeshSource slab = box_mesh(Vec3{1.0f, 0.5f, 0.1f});
    const u32 base = plant.positions.size();
    for (const Vec3& p : slab.positions)
      plant.positions.push_back(Vec3{p.x, p.y + 0.6f, p.z + z});
    for (const u32 i : slab.indices)
      plant.indices.push_back(base + i);
  }
  const MeshSource meshes[] = {plant};
  renderer::SceneInstance at_origin;
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(&at_origin, 1), scene);
  scene.sources.resize(scene.parts.size());
  renderer::SourceMesh& source = scene.sources[0];
  for (u32 p = 0; p < 4; ++p) {
    geometry::ClusterFileMotionPart part;
    part.pivot = Vec3{0.0f, 0.0f, p == 0 ? 0.0f : at_z[p - 1]};
    part.direction = Vec3{0.0f, 1.0f, 0.0f};
    part.length = p == 0 ? 0.05f : 1.2f;
    part.parent = p == 0 ? geometry::k_motion_no_parent : 0u;
    source.motion_parts.push_back(part);
  }
  source.species = "shrub";
  source.structural_parts.push_back(geometry::ClusterFileStructuralPart{0, 0.25f, 0.25f, 0u});
  source.structural_parts.push_back(geometry::ClusterFileStructuralPart{1, 0.0f, 0.0f, 0u});
  source.structural_parts.push_back(geometry::ClusterFileStructuralPart{2, 0.009f, 0.004f, 0u});
  source.structural_parts.push_back(
      geometry::ClusterFileStructuralPart{3, 0.022f, 0.008f, geometry::k_structural_collider});
  const geometry::ClusterMeshPart& part = scene.parts[0];
  const u32 vertices = scene.lod.mesh.vertices.size() - part.first_vertex;
  for (u32 v = 0; v < vertices; ++v) {
    const f32 z = scene.lod.mesh.vertices[part.first_vertex + v].z;
    geometry::ClusterFileMotionVertex record;
    record.part = z < 12.0f ? 1 : (z < 16.0f ? 2 : 3);
    source.motion_vertices.push_back(record);
  }
  REQUIRE(source.has_motion());

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(0.0f, 12.0f), 0, true);
  const Stats& s = collision.stats();
  MESSAGE("the plant's proxy: " << s.proxy_triangles << " triangles kept, "
                                << s.flora_triangles_left_out << " left out");
  CHECK(s.flora_triangles_left_out >= 24);  // the frond's and the thin stem's twelve each
  CHECK(s.proxy_triangles >= 10);           // the hazel stem's box

  physics::CharacterBody walker;
  physics::CharacterConfig c;
  c.step_hz = 240;
  REQUIRE(walker.create(physics, c, place(Vec3{0.0f, 0.02f, 6.0f})) == physics::Status::Ok);
  physics::CharacterInput north;
  north.move = Vec3{0.0f, 0.0f, 1.0f};
  for (u32 k = 0; k < 10 * 240; ++k)
    REQUIRE(walker.step(north) == physics::Status::Ok);
  const f32 face = 18.0f - 0.1f;
  const f32 z = local_of(walker.state().position).z;
  MESSAGE("walked north through the frond and the thin stem into the hazel's at z "
          << face << ": stopped at z " << z);
  CHECK(z > 14.2f);  // past the frond and the thin stem
  CHECK(z < face - c.radius + 0.03f);
  CHECK(z > face - c.radius - 0.1f);
}

TEST_CASE("scene_collision: a vine's or a cover's companion gets no body at all") {
  // What the cover capability emits (cover.md, "Collision"): part 0 a root with no geometry, every
  // stem, film, cushion and bracket on a later part with no structural flag. A slab a walker
  // cannot step over, all of it on part 1, stands across the path at z = 10.
  const MeshSource slab = box_mesh(Vec3{1.0f, 0.5f, 0.1f});
  MeshSource companion;
  for (const Vec3& p : slab.positions)
    companion.positions.push_back(Vec3{p.x, p.y + 0.6f, p.z + 10.0f});
  companion.indices = slab.indices;
  const MeshSource meshes[] = {companion};
  renderer::SceneInstance at_origin;
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(&at_origin, 1), scene);
  scene.sources.resize(scene.parts.size());
  renderer::SourceMesh& source = scene.sources[0];
  source.species = "ivy";
  for (u32 p = 0; p < 2; ++p) {
    geometry::ClusterFileMotionPart part;
    part.pivot = Vec3{0.0f, 0.0f, 10.0f};
    part.direction = Vec3{0.0f, 1.0f, 0.0f};
    part.length = p == 0 ? 0.0f : 1.0f;
    part.parent = p == 0 ? geometry::k_motion_no_parent : 0u;
    source.motion_parts.push_back(part);
    source.structural_parts.push_back(geometry::ClusterFileStructuralPart{p, 0.0f, 0.0f, 0u});
  }
  const geometry::ClusterMeshPart& part = scene.parts[0];
  for (u32 v = part.first_vertex; v < scene.lod.mesh.vertices.size(); ++v)
    source.motion_vertices.push_back(geometry::ClusterFileMotionVertex{1, 0});
  REQUIRE(source.has_motion());

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(0.0f, 10.0f), 0, true);
  const Stats& s = collision.stats();
  CHECK(s.proxy_triangles == 0u);
  CHECK(s.flora_triangles_left_out >= 12u);
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 0.0f, 10.0f, top));
  CHECK(top == doctest::Approx(0.0f).epsilon(1.0e-3));
}

TEST_CASE("scene_collision: dense sward has no proxy, including blade zero; a trunk still stops") {
  // Four hundred parentless, flagless blades, including zero. Closed slender boxes deliberately
  // make conservative blockers: blade zero lies across the capsule's route at z = 8.
  MeshSource patch;
  constexpr u32 count = 400;
  for (u32 p = 0; p < count; ++p) {
    const MeshSource blade = box_mesh(Vec3{0.025f, 0.6f, 0.015f});
    const u32 base = patch.positions.size();
    for (const Vec3& v : blade.positions)
      patch.positions.push_back(
          v + Vec3{static_cast<f32>(p % 20) * 0.08f, 0.0f, 8.0f + static_cast<f32>(p / 20) * 0.1f});
    for (const u32 i : blade.indices)
      patch.indices.push_back(base + i);
  }
  MeshSource trunk = box_mesh(Vec3{0.2f, 2.0f, 0.2f});
  for (Vec3& p : trunk.positions)
    p.z += 12.0f;
  const MeshSource meshes[] = {patch, trunk};
  for (const bool with_trunk : {false, true}) {
    CAPTURE(with_trunk);
    renderer::SceneInstance placed[2];
    placed[1].mesh = 1;
    renderer::SceneData scene;
    build_scene(meshes, {placed, with_trunk ? 2u : 1u}, scene);
    scene.sources.resize(2);
    auto& grass = scene.sources[0];
    grass.species = "sward";
    for (u32 p = 0; p < count; ++p) {
      geometry::ClusterFileMotionPart part;
      part.pivot =
          Vec3{static_cast<f32>(p % 20) * 0.08f, 0.0f, 8.0f + static_cast<f32>(p / 20) * 0.1f};
      part.direction = Vec3{0, 1, 0};
      part.length = 1.2f;
      part.parent = geometry::k_motion_no_parent;
      grass.motion_parts.push_back(part);
      grass.structural_parts.push_back(geometry::ClusterFileStructuralPart{p, 0, 0, 0});
    }
    const auto& mesh = scene.parts[0];
    for (u32 v = mesh.first_vertex; v < scene.parts[1].first_vertex; ++v) {
      // The mesh builder carries each cluster vertex's original source, including LOD vertices.
      const u32 p = scene.lod.mesh.vertex_source[v] / 8;
      REQUIRE(p < count);
      grass.motion_vertices.push_back(
          geometry::ClusterFileMotionVertex{static_cast<u16>(p), 65535});
    }
    REQUIRE(grass.has_motion());
    auto& wood = scene.sources[1];
    wood.species = "oak";
    wood.motion_parts.push_back(geometry::ClusterFileMotionPart{});
    wood.structural_parts.push_back(
        geometry::ClusterFileStructuralPart{0, 0.2f, 0.2f, geometry::k_structural_load_bearing});
    for (u32 v = scene.parts[1].first_vertex; v < scene.lod.mesh.vertices.size(); ++v)
      wood.motion_vertices.push_back(geometry::ClusterFileMotionVertex{0, 0});
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    physics::ShapeId floor_shape;
    REQUIRE(physics.create_box(Vec3{100, 0.5f, 100}, floor_shape) == physics::Status::Ok);
    physics::BodyDesc floor;
    floor.shape = floor_shape;
    floor.transform.position = place(Vec3{0, -0.5f, 0});
    floor.motion = physics::MotionType::Static;
    floor.layer = physics::Layer::Static;
    physics::BodyId floor_body;
    REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
    SceneCollision collision;
    std::string error;
    Config config;
    config.mesh_error_m = 0;  // finest cut: every one of the 400 blades is tested
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    world.update(at(0, 10), 0, true);
    const auto& stats = collision.stats();
    MESSAGE("400 blades: " << stats.flora_triangles_left_out << " triangles excluded; "
                           << stats.proxy_triangles << " proxy triangles; trunk " << with_trunk);
    CHECK(stats.flora_triangles_left_out == 4800);
    CHECK(stats.proxy_triangles == (with_trunk ? 12u : 0u));
    physics::CharacterBody walker;
    physics::CharacterConfig c;
    c.step_hz = 240;
    REQUIRE(walker.create(physics, c, place(Vec3{0, 0.02f, 6})) == physics::Status::Ok);
    physics::CharacterInput north;
    north.move = Vec3{0, 0, 1};
    for (u32 k = 0; k < 8 * 240; ++k)
      REQUIRE(walker.step(north) == physics::Status::Ok);
    const f32 z = local_of(walker.feet()).z;
    MESSAGE("walker from z = 6, after 8 s: z = " << z << "; trunk " << with_trunk);
    if (with_trunk) {
      CHECK(z > 11.8f - c.radius - 0.1f);
      CHECK(z < 11.8f - c.radius + 0.03f);
    } else {
      CHECK(z > 14.0f);
    }
  }
}
TEST_CASE("scene_collision: a proxy is the coarsest cut of its mesh within the error") {
  const MeshSource meshes[] = {ball_mesh(3.0f, 5)};  // 8,192 triangles
  Vector<renderer::SceneInstance> placed(1);
  placed[0].mesh = 0;
  placed[0].transform.position = Vec3{16.0f, 3.0f, 16.0f};
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(placed.data(), placed.size()),
              scene);
  u32 leaves = 0;
  for (u32 c = 0; c < scene.parts[0].leaf_cluster_count; ++c)
    leaves += scene.lod.mesh.clusters[scene.parts[0].first_cluster + c].triangle_count;
  CHECK(leaves == 8192);

  // The same ball at an error of 0 (the leaves) and at 5 cm, each in its own world: rays from
  // outside at the centre hit the two within 5 cm of each other.
  auto build = [&](f32 error_m, physics::World& physics, SceneCollision& collision,
                   world::World& world) {
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    Config config;
    config.mesh_error_m = error_m;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
    REQUIRE(world.configure(ring()));
    world.add_consumer(collision.consumer());
    world.update(at(16.0f, 16.0f), 0, true);
  };
  physics::World fine_physics;
  SceneCollision fine;
  world::World fine_world;
  build(0.0f, fine_physics, fine, fine_world);
  physics::World coarse_physics;
  SceneCollision coarse;
  world::World coarse_world;
  build(0.05f, coarse_physics, coarse, coarse_world);
  MESSAGE("a 3 m ball of " << leaves << " triangles: its proxy at 0 is "
                           << fine.stats().proxy_triangles << " triangles, at 5 cm "
                           << coarse.stats().proxy_triangles);
  CHECK(fine.stats().proxy_triangles == leaves);
  CHECK(coarse.stats().proxy_triangles < leaves / 2);
  CHECK(coarse.stats().proxy_triangles > 32);
  f32 worst = 0.0f;
  const Vec3 centre{16.0f, 3.0f, 16.0f};
  const Vec3 dirs[] = {{1, 0, 0},
                       {0, 1, 0},
                       {0, 0, 1},
                       {-1, 0, 0},
                       {0, 0, -1},
                       {0.6f, 0, 0.8f},
                       {0.48f, 0.6f, 0.64f},
                       {-0.36f, 0.48f, -0.8f}};
  for (const Vec3& d : dirs) {
    physics::RayHit a;
    physics::RayHit b;
    const Vec3 from = centre + d * 10.0f;
    REQUIRE(fine_physics.cast_ray(place(from), d * -10.0f, a));
    REQUIRE(coarse_physics.cast_ray(place(from), d * -10.0f, b));
    worst = std::max(worst, std::fabs(a.fraction - b.fraction) * 10.0f);
  }
  MESSAGE("the 5 cm proxy's surface stands at most " << worst << " m off the leaves'");
  CHECK(worst <= 0.05f + 1.0e-3f);
}

namespace {

// The cut as it read the scene's own float streams before T138: the collision's own copy must give
// the same proxy, word for word, at every threshold at or above its floor.
void reference_cut(const renderer::SceneData& scene, u32 mesh, Vec3 scale, f32 error_m,
                   Vector<Vec3>& vertices, Vector<u32>& indices) {
  const geometry::ClusterMesh& merged = scene.lod.mesh;
  const geometry::ClusterMeshPart& part = scene.parts[mesh];
  const f32 threshold = error_m / std::max(scale.x, std::max(scale.y, scale.z));
  FlatMap<u32, u32> remap;
  for (u32 c = 0; c < part.cluster_count; ++c) {
    const geometry::ClusterLodDesc& d = scene.lod.lod[part.first_cluster + c];
    if (!(d.own_error <= threshold && threshold < d.parent_error)) continue;
    const geometry::ClusterDesc& cluster = merged.clusters[part.first_cluster + c];
    for (u32 t = 0; t < cluster.triangle_count; ++t) {
      const u32 packed = merged.triangles[cluster.triangle_offset + t];
      u32 corner[3];
      for (u32 k = 0; k < 3; ++k) {
        const u32 v = cluster.vertex_offset + ((packed >> (8 * k)) & 0xFFu);
        if (const u32* seen = remap.find_value(merged.vertex_source[v])) {
          corner[k] = *seen;
          continue;
        }
        const Vec3 p = merged.vertices[v];
        corner[k] = vertices.size();
        vertices.push_back(Vec3{p.x * scale.x, p.y * scale.y, p.z * scale.z});
        remap.insert(merged.vertex_source[v], corner[k]);
      }
      if (corner[0] == corner[1] || corner[1] == corner[2] || corner[0] == corner[2]) continue;
      for (const u32 i : corner)
        indices.push_back(i);
    }
  }
}

}  // namespace

TEST_CASE("scene_collision: a scene whose floats are gone collides from the collision's own copy") {
  // **The collision's own copy** (T138; scene_collision.md, "The collision's own copy"). A host
  // copies what the proxies are cut from before it gives the scene's float positions, triangles
  // and source indices back, and the consumer made after the release cuts every proxy from the
  // copy: the same triangles, word for word, as the old cut of the scene's own floats, and a walker
  // is stopped by them.
  const MeshSource meshes[] = {ball_mesh(3.0f, 5), box_mesh(Vec3{2.0f, 1.5f, 0.25f})};
  Vector<renderer::SceneInstance> placed(2);
  placed[0].mesh = 0;  // a ball 1.7 times its size, so its cut is finer than the unit ball's
  placed[0].transform.position = Vec3{16.0f, 5.1f, 8.0f};
  placed[0].transform.scale = Vec3{1.7f, 1.7f, 1.7f};
  placed[1].mesh = 1;  // a wall across the walker's path
  placed[1].transform.position = Vec3{16.0f, 0.0f, 24.0f};
  renderer::SceneData kept;
  build_scene(meshes, std::span<const renderer::SceneInstance>(placed.data(), placed.size()), kept);
  renderer::SceneData released;
  build_scene(meshes, std::span<const renderer::SceneInstance>(placed.data(), placed.size()),
              released);
  const u64 floats = u64{released.lod.mesh.vertices.size()} * sizeof(Vec3) +
                     u64{released.lod.mesh.triangles.size()} * sizeof(u32) +
                     u64{released.lod.mesh.vertex_source.size()} * sizeof(u32);
  Config config;
  config.keep_shapes = true;
  ProxySource copy;
  copy.build(released, config.mesh_error_m);
  (void)renderer::release_uploaded_streams(released, renderer::HostReaders::none);
  REQUIRE(released.lod.mesh.vertices.empty());
  REQUIRE(released.lod.mesh.triangles.empty());
  REQUIRE(released.lod.mesh.vertex_source.empty());
  MESSAGE("the copy holds " << copy.bytes() << " bytes of the scene's " << floats << ": "
                            << copy.counts().clusters << " of " << copy.counts().scene_clusters
                            << " clusters, " << copy.counts().triangles << " of "
                            << copy.counts().scene_triangles << " triangles");
  CHECK(copy.bytes() < floats / 2);
  CHECK(copy.counts().meshes == 2);

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(
      collision.create(physics, released, nullptr, config, &error, nullptr, nullptr, &copy), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);
  CHECK(collision.stats().proxies == 2);
  CHECK(collision.stats().proxies_coarsened == 0);

  // Every held piece's proxy is the old cut of the kept scene's floats, word for word.
  u32 compared = 0;
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    for (u32 p = 0; p < tile.pieces; ++p) {
      HeldPiece piece;
      REQUIRE(collision.held_piece(t, p, piece));
      Vector<Vec3> vertices;
      Vector<u32> indices;
      reference_cut(kept, piece.mesh, placed[piece.mesh].transform.scale, config.mesh_error_m,
                    vertices, indices);
      REQUIRE(piece.vertices.size() == vertices.size());
      REQUIRE(piece.indices.size() == indices.size());
      for (u32 v = 0; v < vertices.size(); ++v)
        CHECK(piece.vertices[v] == vertices[v]);
      for (u32 i = 0; i < indices.size(); ++i)
        CHECK(piece.indices[i] == indices[i]);
      ++compared;
    }
  }
  CHECK(compared >= 2);

  // And a walker going north is stopped at the wall's face.
  physics::CharacterBody walker;
  physics::CharacterConfig c;
  c.step_hz = 240;
  REQUIRE(walker.create(physics, c, place(Vec3{16.3f, 0.02f, 16.0f})) == physics::Status::Ok);
  physics::CharacterInput north;
  north.move = Vec3{0.0f, 0.0f, 1.0f};
  for (u32 k = 0; k < 8 * 240; ++k)
    REQUIRE(walker.step(north) == physics::Status::Ok);
  const f32 face = 24.0f - 0.25f;
  const f32 z = local_of(walker.state().position).z;
  MESSAGE("walked north into the wall's face at z " << face << ": stopped at z " << z);
  CHECK(z < face - c.radius + 0.03f);
  CHECK(z > face - c.radius - 0.1f);

  // **The floor**: a consumer asking for a finer cut than the copy was built for (here every
  // threshold under 5 cm, at an error of zero) cuts the floor instead and counts it.
  physics::World finer_physics;
  REQUIRE(finer_physics.init(physics_options()) == physics::Status::Ok);
  Config finer = config;
  finer.mesh_error_m = 0.0f;
  SceneCollision coarsened;
  REQUIRE_MESSAGE(
      coarsened.create(finer_physics, released, nullptr, finer, &error, nullptr, nullptr, &copy),
      error);
  world::World finer_world(ring());
  finer_world.add_consumer(coarsened.consumer());
  finer_world.update(at(16.0f, 16.0f), 0, true);
  CHECK(coarsened.stats().proxies_coarsened == 2);
  // Not the leaves an error of zero would cut from the scene's floats: the floor's coarse cut.
  CHECK(coarsened.stats().proxy_triangles < 8192u / 2u);
  CHECK(coarsened.stats().proxy_triangles > 32u);
}

namespace {

// A placement generator of the test's own: a 3 m post at the centre of every tile whose x + z is
// even, as one placement of its one resident mesh.
struct PostsState {
  u32 asked = 0;
  u8 last_ring = 0xFF;
};
bool posts_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = new PostsState();
  return true;
}
void posts_close(void* state) noexcept { delete static_cast<PostsState*>(state); }
bool posts_expand(void*, const scene_gen::Context&, scene_gen::Placements&, std::string*) {
  return true;
}
bool posts_meshes(void*, const scene_gen::Context&, Vector<scene_gen::PlacementMesh>& out,
                  std::string*) {
  out.push_back(scene_gen::PlacementMesh{"post.glb", "post", 0, {}, 0.0f});
  return true;
}
bool posts_tile(void* state, scene_gen::TileCoord tile, const scene_gen::Context& context,
                scene_gen::Placements& out, std::string*) {
  auto* s = static_cast<PostsState*>(state);
  ++s->asked;
  s->last_ring = context.ring;
  if (((tile.x + tile.z) & 1) != 0) return true;
  scene_gen::Placement p;
  p.mesh = 0;
  const f64 size = static_cast<f64>(context.tile_size);
  p.position = WorldPos{(static_cast<f64>(tile.x) + 0.5) * size, 0.0,
                        (static_cast<f64>(tile.z) + 0.5) * size};
  out.instances.push_back(p);
  out.things = 1;
  return true;
}
bool posts_occupies(const void*, scene_gen::TileCoord) noexcept { return true; }
constexpr scene_gen::PlacementGeneratorDesc k_posts{.name = "collision_test_posts",
                                                    .open = &posts_open,
                                                    .close = &posts_close,
                                                    .expand = &posts_expand,
                                                    .meshes = &posts_meshes,
                                                    .tile = &posts_tile,
                                                    .occupies = &posts_occupies};
const scene_gen::Registrar k_posts_registrar{k_posts};

}  // namespace

TEST_CASE("scene_collision: a streamed scene collides as each generator's tile") {
  const MeshSource meshes[] = {box_mesh(Vec3{0.5f, 1.5f, 0.5f})};
  renderer::SceneData scene;
  build_scene(meshes, {}, scene);
  renderer::StreamedPlacements entry;
  entry.generator = "collision_test_posts";
  entry.params = JsonValue::object();
  entry.where = "test.json: placements 0";
  entry.meshes.push_back(0);
  scene.streamed.push_back(entry);
  scene.world.enabled = true;
  scene.dynamic = true;

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  CHECK(collision.streamed());
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);
  // Of the 3 x 3 tiles round (0, 0), the five whose x + z is even have a post.
  CHECK(collision.stats().placements == 5);
  CHECK(collision.stats().bodies == 5);
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 16.0f, 16.0f, top));
  CHECK(top == doctest::Approx(3.0f).epsilon(1.0e-3));
  CHECK_FALSE(hit_below(physics, 48.0f, 16.0f, top));  // tile (1, 0): odd, nothing

  // A scene naming a generator this executable does not carry is refused with the registry's
  // sentence.
  renderer::SceneData unknown = scene;
  unknown.streamed[0].generator = "no_such_generator";
  physics::World other;
  REQUIRE(other.init(physics_options()) == physics::Status::Ok);
  SceneCollision refused;
  CHECK_FALSE(refused.create(other, unknown, nullptr, Config{}, &error));
  CHECK(error.find("no_such_generator") != std::string::npos);
}

// **A streamed scene's prefix collides too** (W88): the load keeps a mesh that reaches past a tile
// out of the streamed sources (`kept_reach`), so it stays in `scene.instances`; the owner walked
// through a 50 m cliff because only a scene read whole binned those.
TEST_CASE("scene_collision: a streamed scene's kept instance, a slab across tiles, has a body") {
  const MeshSource meshes[] = {box_mesh(Vec3{0.5f, 1.5f, 0.5f}), box_mesh(Vec3{30.0f, 3.0f, 3.0f})};
  renderer::SceneInstance slab;
  slab.mesh = 1;
  slab.transform.position = Vec3{16.0f, 0.0f, 48.0f};  // x -14 to 46: three tiles wide, tile z = 1
  renderer::SceneData scene;
  build_scene(meshes, std::span<const renderer::SceneInstance>(&slab, 1), scene);
  renderer::StreamedPlacements entry;
  entry.generator = "collision_test_posts";
  entry.params = JsonValue::object();
  entry.where = "test.json: placements 0";
  entry.meshes.push_back(0);
  scene.streamed.push_back(entry);
  scene.world.enabled = true;
  scene.dynamic = true;

  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
  CHECK(collision.streamed());
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);
  // Tile (0, 1) is odd: no post of the generator's, so a hit there is the slab's.
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 16.0f, 48.0f, top));
  CHECK(top == doctest::Approx(6.0f).epsilon(1.0e-3));
  // The slab reaches into the tile west of it, and the generator's posts stay.
  REQUIRE(hit_below(physics, -10.0f, 48.0f, top));
  CHECK(top == doctest::Approx(6.0f).epsilon(1.0e-3));
  REQUIRE(hit_below(physics, 16.0f, 16.0f, top));
  CHECK(top == doctest::Approx(3.0f).epsilon(1.0e-3));
}

namespace {

// A placement generator of the test's own that puts one box where the test says, on the tile that
// holds it: a streamed placement far from the origin.
WorldPos g_far_piece;
bool far_tile(void*, scene_gen::TileCoord tile, const scene_gen::Context& context,
              scene_gen::Placements& out, std::string*) {
  const f64 size = static_cast<f64>(context.tile_size);
  if (tile.x != static_cast<i32>(std::floor(g_far_piece.x / size)) ||
      tile.z != static_cast<i32>(std::floor(g_far_piece.z / size)))
    return true;
  scene_gen::Placement p;
  p.mesh = 0;
  p.position = g_far_piece;
  out.instances.push_back(p);
  out.things = 1;
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_far{.name = "collision_test_far",
                                                  .open = &posts_open,
                                                  .close = &posts_close,
                                                  .expand = &posts_expand,
                                                  .meshes = &posts_meshes,
                                                  .tile = &far_tile};
const scene_gen::Registrar k_far_registrar{k_far};

}  // namespace

// **A streamed placement collides where its generator put it, anywhere** (ADR-0053; docs: "Far
// from the origin"). A generator's placement is a `WorldPos` and the compound's child is it less
// the tile's corner, so a ray along +x meets the box's west face at the same distance from the site
// 419 km, 10,000 km and 1e8 m out as by the origin. The box is 16.123456789 m into its site's tile,
// which no float32 holds there: measured 6e-12 m, 7e-10 m and 7e-9 m from the origin's (2026-10-06,
// MSVC). Until then the placement was a float32 widened in one helper (`placement_position`), and
// with the old arithmetic put back the face stood 1.5 mm off at 419 km and 0.12 m at 10,000 km and
// 1e8 m (docs/experiments/far-from-origin-2026-10-04.md, "Part 3: placements").
TEST_CASE("scene_collision: a streamed placement collides where its generator put it, far out") {
  const MeshSource meshes[] = {box_mesh(Vec3{1.0f, 0.5f, 0.75f})};
  const DVec3 offset{16.123456789, 0.0, 16.654321098};
  const auto west_face = [&](WorldPos site) {
    g_far_piece = site + offset;
    renderer::SceneData scene;
    build_scene(meshes, {}, scene);
    renderer::StreamedPlacements entry;
    entry.generator = "collision_test_far";
    entry.params = JsonValue::object();
    entry.where = "test.json: placements 0";
    entry.meshes.push_back(0);
    scene.streamed.push_back(entry);
    scene.world.enabled = true;
    scene.dynamic = true;
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    world.update(observer_at(site + DVec3{16.0, 0.0, 16.0}), 0, true);
    REQUIRE(collision.stats().placements == 1);
    physics::RayHit hit;
    REQUIRE(physics.cast_ray(site + DVec3{offset.x - 5.0, 0.5, offset.z}, Vec3{10.0f, 0.0f, 0.0f},
                             hit));
    return hit.position - site;
  };
  const DVec3 home = west_face(WorldPos::origin());
  MESSAGE("by the origin the west face is at x = " << home.x << " (the box's: " << offset.x - 1.0
                                                   << ")");
  CHECK(std::fabs(home.x - (offset.x - 1.0)) < 1.0e-4);
  for (u32 s = 0; s < 3; ++s) {
    const DVec3 far = west_face(k_far_sites[s]);
    MESSAGE(std::string(k_far_names[s])
            << ": the west face " << length(far - home) << " m from where it is by the origin");
    CHECK(length(far - home) <= 2.0e-6);
  }
}

TEST_CASE("scene_collision: a moving ground stays within its error of the drawn one") {
  // A ripple 0.6 m high travelling at 2 m a game second, drawn as a pair of fields ten game
  // seconds apart crossed by a blend of a twentieth a frame — the renderer's two-fields-and-a-blend
  // model, as plain numbers. After every update the collision heights under the walker are within
  // `ground_error_m` of the drawn ones at every sample, however many refreshes that took.
  TestGround g;
  g.ripple = 0.3f;
  g.speed = 2.0f;
  scene_gen::GroundProvider ground(&k_moving_ops, &g);
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  Config config;
  config.max_refreshes = 2;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error), error);
  GroundTime time;
  time.moving = true;
  time.time_a = 0.0;
  time.time_b = 10.0;
  time.blend = 0.0;
  collision.set_ground_time(time);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  const f32 wx = 10.0f;
  const f32 wz = 10.0f;
  world.update(at(wx, wz), 0, true);

  f32 worst = 0.0f;
  for (u32 frame = 1; frame <= 200; ++frame) {
    const u32 step = frame % 20;
    if (step == 0) {  // the surface reached b: the next pair, b becoming a
      time.time_a = time.time_b;
      time.time_b = time.time_a + 10.0;
    }
    time.blend = static_cast<f64>(step) / 20.0;
    collision.set_ground_time(time);
    collision.refresh(wp(wx, wz));
    // The walker's tile, sample by sample, against the drawn heights there.
    for (i32 i = 0; i < 32; ++i) {
      for (i32 j = 0; j < 32; ++j) {
        const f32 x = static_cast<f32>(i);
        const f32 z = static_cast<f32>(j);
        f32 held = 0.0f;
        REQUIRE(collision.ground_height(wp(x, z), held));
        const f32 a = ground_at(g, x, z, time.time_a);
        const f32 b = ground_at(g, x, z, time.time_b);
        const f32 t = static_cast<f32>(time.blend);
        worst = std::max(worst, std::fabs(held - (a * (1.0f - t) + b * t)));
      }
    }
  }
  const Stats& s = collision.stats();
  MESSAGE("200 frames of moving ground: "
          << s.refreshes << " tile refreshes, " << s.field_evaluations << " fields evaluated, the "
          << "walker's tile at most " << worst << " m off the drawn heights after an update, the "
          << "most any refresh found " << s.max_stale_m);
  CHECK(worst <= config.ground_error_m + 1.0e-5f);
  CHECK(s.refreshes > 20);
  CHECK(physics.body_count() == s.bodies);

  // The same ground standing still is never refreshed.
  TestGround still;
  scene_gen::GroundProvider still_ground(&k_still_ops, &still);
  physics::World still_physics;
  REQUIRE(still_physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision still_collision;
  REQUIRE(still_collision.create(still_physics, scene, &still_ground, config, &error));
  world::World still_world(ring());
  still_world.add_consumer(still_collision.consumer());
  still_world.update(at(wx, wz), 0, true);
  still_collision.set_ground_time(time);
  CHECK(still_collision.refresh(wp(wx, wz)) == 0);
  CHECK(still_collision.stats().refreshes == 0);
}

TEST_CASE(
    "scene_collision: a walker goes with a ground that rises and falls at the frame's bound") {
  // The worst the renderer draws: a ground rising a quarter of the erg's 1.5 m spacing a frame —
  // `renderer.terrain.move_fraction`'s bound, which a cross-fade at a day or a week a real second
  // reaches (renderer.md, "The dunes in time-lapse") — for three game seconds and falling as fast
  // for three, drawn as pairs one game second apart crossed a twentieth a frame, four 240 Hz ticks
  // a frame. A walker standing on it goes with it: never under the collision ground after a
  // refresh, on the drawn ground at the end of every frame, and moving by what the ground moved.
  // A jump from it is overtaken by the rising sand and lifted onto it. Until 2026-09-29 the first
  // rising frame closed over the capsule's round bottom, whose one-sided contact with a heightfield
  // never pushes back, and the walker fell through (docs/subsystems/scene_collision.md, "The walker
  // goes with the ground").
  TestGround g;
  g.rise = 7.5f;
  g.turn = 3.0f;
  scene_gen::GroundProvider ground(&k_moving_ops, &g);
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, Config{}, &error), error);
  GroundTime time;
  time.moving = true;
  collision.set_ground_time(time);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  const f32 wx = 10.0f;
  const f32 wz = 10.0f;
  world.update(at(wx, wz), 0, true);
  f32 y = 0.0f;
  REQUIRE(collision.ground_height(wp(wx, wz), y));
  physics::CharacterConfig c;
  c.step_hz = 240;
  physics::CharacterBody body;
  REQUIRE(body.create(physics, c, place(Vec3{wx, y + 0.02f, wz})) == physics::Status::Ok);
  for (u32 tick = 0; tick < 120; ++tick)
    REQUIRE(body.step(physics::CharacterInput{}) == physics::Status::Ok);

  f32 worst_below = 0.0f;  // after a refresh, the feet under the collision ground
  f32 worst_off = 0.0f;    // after a frame, the feet off the drawn ground
  f32 worst_lag = 0.0f;    // a frame's move of the feet against the ground's, the difference
  f32 last_feet = local_of(body.feet()).y;
  f32 last_drawn = ground_at(g, wx, wz, 0.0);
  f32 top = last_feet;
  bool fell = false;
  for (u32 frame = 1; frame <= 120; ++frame) {
    time.time_a = static_cast<f64>((frame - 1) / 20);
    time.time_b = time.time_a + 1.0;
    time.blend = static_cast<f64>((frame - 1) % 20 + 1) / 20.0;
    collision.set_ground_time(time);
    for (u32 tick = 0; tick < 4; ++tick) {
      collision.follow(body);
      const Vec3 feet = local_of(body.feet());
      f32 held = 0.0f;
      REQUIRE(collision.ground_height(wp(feet.x, feet.z), held));
      worst_below = std::max(worst_below, held - feet.y);
      // Jump on the second rising second's first tick: 4 m/s against sand rising at 22.5.
      physics::CharacterInput in;
      in.jump = frame == 21 && tick == 0;
      REQUIRE(body.step(in) == physics::Status::Ok);
    }
    const Vec3 feet = local_of(body.feet());
    const f32 a = ground_at(g, feet.x, feet.z, time.time_a);
    const f32 b = ground_at(g, feet.x, feet.z, time.time_b);
    const f32 t = static_cast<f32>(time.blend);
    const f32 drawn = a * (1.0f - t) + b * t;
    // Standing, that is: the frame of the jump ends 6 cm up, which the next one's sand overtakes.
    if (frame != 21) worst_off = std::max(worst_off, std::fabs(feet.y - drawn));
    if (frame > 1 && frame != 21 && frame != 22) {
      worst_lag = std::max(worst_lag, std::fabs((feet.y - last_feet) - (drawn - last_drawn)));
    }
    if (feet.y < drawn - c.radius) fell = true;
    top = std::max(top, feet.y);
    last_feet = feet.y;
    last_drawn = drawn;
  }
  const Stats& s = collision.stats();
  MESSAGE("a ground rising and falling 0.375 m a frame: the feet at most "
          << worst_below << " m under the collision ground after a refresh, " << worst_off
          << " m off the drawn ground after a frame, a frame's move at most " << worst_lag
          << " m off the ground's; " << s.carries << " carries (at most " << s.max_carry_m
          << " m), " << s.lifts << " lifts (at most " << s.max_lift_m << " m), " << s.refreshes
          << " rebuilds; the feet rose to " << top << " m");
  CHECK_FALSE(fell);
  CHECK(worst_below <= 1.0e-5f);
  // On the collision ground (its lattice's triangulation is the drawn plane's own here, to a tenth
  // of a millimetre) to the backend's padding, and moving with it.
  CHECK(worst_off <= 0.03f);
  CHECK(worst_lag <= 1.0e-3f);
  CHECK(top > y + 22.0f);  // three game seconds at 7.5 m/s
  CHECK(s.carries > 100);
  CHECK(s.lifts > 0);  // the jump the sand caught
  CHECK(physics.body_count() == s.bodies);

  // On still ground `follow` is `refresh` and nothing else: no carry, no lift, no teleport in the
  // walker's hash chain.
  TestGround still;
  scene_gen::GroundProvider still_ground(&k_still_ops, &still);
  physics::World still_physics;
  REQUIRE(still_physics.init(physics_options()) == physics::Status::Ok);
  SceneCollision still_collision;
  REQUIRE(still_collision.create(still_physics, scene, &still_ground, Config{}, &error));
  world::World still_world(ring());
  still_world.add_consumer(still_collision.consumer());
  still_world.update(at(wx, wz), 0, true);
  REQUIRE(still_collision.ground_height(wp(wx, wz), y));
  physics::CharacterBody a;
  physics::CharacterBody b;
  REQUIRE(a.create(still_physics, c, place(Vec3{wx, y + 0.02f, wz})) == physics::Status::Ok);
  REQUIRE(b.create(still_physics, c, place(Vec3{wx, y + 0.02f, wz})) == physics::Status::Ok);
  for (u32 tick = 0; tick < 240; ++tick) {
    CHECK(still_collision.follow(a) == 0);
    REQUIRE(a.step(physics::CharacterInput{}) == physics::Status::Ok);
    REQUIRE(b.step(physics::CharacterInput{}) == physics::Status::Ok);
  }
  CHECK(a.hash() == b.hash());
  CHECK(still_collision.stats().carries == 0);
  CHECK(still_collision.stats().lifts == 0);
}

TEST_CASE("scene_collision: the tunables' defaults are the documented ones") {
  CHECK(spacing_tunable() == 1.0f);
  CHECK(radius_tunable() == 1.5f);
  CHECK(max_tiles_tunable() == 2);
  CHECK(mesh_error_tunable() == 0.05f);
  CHECK(ground_error_tunable() == 0.05f);
  CHECK(max_refreshes_tunable() == 2);
  CHECK(prefetch_tunable() == 1.0f);
  const world::RingParams p = ring_params_from_tunables(32.0f);
  CHECK(p.ring_count == 1);
  CHECK(p.radius[0] == 1.5f);
  CHECK(p.max_activations == 2);
  CHECK(p.max_deactivations == 4);
  CHECK(world::valid_ring_params(p));
  CHECK(std::string(k_determinism) == "hashed");
}

namespace {

// A tile source that takes `delay_ms` a call, as an authored ground's cold read or a rebuild's
// queue can: the periodic ground's heights, after a sleep, counted.
// The cases below check how builds are scheduled by counts and orders the machine's load cannot
// decide (T199): a fill's wall time on a busy machine is the scheduler's, and bounds on it failed
// the gate when three suites ran at once. What they count:
// - `now`/`most`: how many calls ran at once. With `meet` set, a call waits (a minute at most) for
//   that many to run at once before it goes on, so a pool that builds side by side is seen to
//   whenever its threads are scheduled, and one that cannot never is.
// - `hold_outside`: a call for a tile outside [x0, x1] x [z0, z1] (32 m tiles) waits until
//   `open()`, a minute at most, counted in `held_too_long` if it is still shut: a fill that waited
//   for a build past its own ring, or built one on the tick, would wait for it.
// - `hold_waited`: the call for the tile (wait_x, wait_z) waits until a tick of that collision has
//   begun to wait for a build (`prefetch_waits_begun`), so that tile's build is running when the
//   tick asks for it, however the two threads are scheduled (T482). `holding` says a call is in
//   that wait, and `begun_at_release` what the count read when it was let go. A minute at most,
//   counted in `held_too_long` too: the case fails on it. `open()` ends this wait as well, so a
//   case that fails early is not kept waiting by its own source.
// - `tick_calls`: the calls made on the thread named `tick`, which a case names while a worker
//   may be starting a call, so it is an atomic.
struct SlowSource {
  static constexpr auto k_deadline = std::chrono::seconds(60);
  u32 delay_ms = 0;
  std::atomic<u32> calls{0};
  std::atomic<u32> now{0};
  std::atomic<u32> most{0};
  u32 meet = 0;
  bool hold_outside = false;
  i64 x0 = 0, x1 = -1, z0 = 0, z1 = -1;
  bool opened = false;
  const SceneCollision* hold_waited = nullptr;
  i64 wait_x = 0, wait_z = 0;
  bool holding = false;
  std::atomic<u64> begun_at_release{0};
  std::atomic<u32> held_too_long{0};
  std::atomic<std::thread::id> tick{};
  std::atomic<u32> tick_calls{0};
  std::mutex mutex;
  std::condition_variable changed;
  void open() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      opened = true;
    }
    changed.notify_all();
  }
};
bool slow_heights(const void* state, f64 t, i64 spacing_mm, i64 filter_mm, i32 i0, i32 j0, u32 nx,
                  u32 nz, u32 b0, u32 b1, std::span<f32> out) noexcept {
  auto* s = static_cast<SlowSource*>(const_cast<void*>(state));
  s->calls.fetch_add(1);
  if (std::this_thread::get_id() == s->tick.load()) s->tick_calls.fetch_add(1);
  const u32 at_once = s->now.fetch_add(1) + 1;
  u32 most = s->most.load();
  while (at_once > most && !s->most.compare_exchange_weak(most, at_once)) {
  }
  {
    std::unique_lock<std::mutex> lock(s->mutex);
    s->changed.notify_all();
    const auto until = std::chrono::steady_clock::now() + SlowSource::k_deadline;
    if (s->meet > 0) s->changed.wait_until(lock, until, [s] { return s->most.load() >= s->meet; });
    // The tile this call is for: its window's middle, in 32 m tiles.
    const auto tile_of = [spacing_mm](i32 first, u32 n) {
      const f64 middle_m = (static_cast<f64>(first) + 0.5 * static_cast<f64>(n)) *
                           static_cast<f64>(spacing_mm) / 1000.0;
      return static_cast<i64>(std::floor(middle_m / 32.0));
    };
    const i64 x = tile_of(i0, nx);
    const i64 z = tile_of(j0, nz);
    if (s->hold_outside && (x < s->x0 || x > s->x1 || z < s->z0 || z > s->z1)) {
      if (!s->changed.wait_until(lock, until, [s] { return s->opened; }))
        s->held_too_long.fetch_add(1);
    }
    if (s->hold_waited != nullptr && x == s->wait_x && z == s->wait_z) {
      s->holding = true;
      s->changed.notify_all();
      lock.unlock();
      // The count has no notify, so it is looked at; the rest between looks decides nothing.
      const auto gate_open = [s] {
        std::lock_guard<std::mutex> look(s->mutex);
        return s->opened;
      };
      while (s->hold_waited->prefetch_waits_begun() == 0 && !gate_open() &&
             std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      s->begun_at_release.store(s->hold_waited->prefetch_waits_begun());
      if (s->begun_at_release.load() == 0) s->held_too_long.fetch_add(1);
    }
  }
  if (s->delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(s->delay_ms));
  s->now.fetch_sub(1);
  return periodic_heights(nullptr, t, spacing_mm, filter_mm, i0, j0, nx, nz, b0, b1, out);
}
constexpr scene_gen::TileSourceOps k_slow_ops{.heights = &slow_heights};

jobs::JobSystemConfig one_worker() {
  jobs::JobSystemConfig c;
  c.performance_workers = 1;
  c.pin_threads = false;
  return c;
}

struct WalkChain {
  Vector<u64> hashes;  // the character's state after every step
  Vector<WorldPos> feet;
  Stats stats;
  u32 built_alive = 0;  // the physics world's built shapes alive after the walk
};

// A placement generator of the test's own with many pieces a tile: on every tile within 12 of the
// origin, 24 low slabs in a 4 × 6 grid, each scaled by one of four factors that change with the
// tile and the slab — so a tile holds as many pieces as a grove of trees and asks for proxies at
// four scales. It counts the tiles it is asked for, which is how a test knows every build ran.
struct ManyState {
  std::atomic<u32> asked{0};
};
constexpr u32 k_many_pieces = 24;
bool many_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = new ManyState();
  return true;
}
void many_close(void* state) noexcept { delete static_cast<ManyState*>(state); }
bool many_tile(void* state, scene_gen::TileCoord tile, const scene_gen::Context& context,
               scene_gen::Placements& out, std::string*) {
  static_cast<ManyState*>(state)->asked.fetch_add(1);
  if (tile.x < -12 || tile.x > 12 || tile.z < -12 || tile.z > 12) return true;
  const f64 size = static_cast<f64>(context.tile_size);
  for (u32 k = 0; k < k_many_pieces; ++k) {
    scene_gen::Placement p;
    p.mesh = 0;
    const f32 s = 1.0f + 0.25f * static_cast<f32>((tile.x + tile.z + static_cast<i32>(k)) & 3);
    p.scale = Vec3{s, s, s};
    p.position = WorldPos{(static_cast<f64>(tile.x) + 0.125 + 0.25 * (k % 4)) * size, 0.0,
                          (static_cast<f64>(tile.z) + 0.08 + 0.16 * (k / 4)) * size};
    // On the walk's ground (`periodic_heights`, 2.0 to 2.28 m): its top a few centimetres out of
    // it where it is low, which a walker steps onto, and under it where it is high.
    p.position.y = 2.02;
    out.instances.push_back(p);
  }
  out.things = 1;
  return true;
}
bool many_occupies(const void*, scene_gen::TileCoord) noexcept { return true; }
constexpr scene_gen::PlacementGeneratorDesc k_many{.name = "collision_test_many",
                                                   .open = &many_open,
                                                   .close = &many_close,
                                                   .expand = &posts_expand,
                                                   .meshes = &posts_meshes,
                                                   .tile = &many_tile,
                                                   .occupies = &many_occupies};
const scene_gen::Registrar k_many_registrar{k_many};

// A streamed scene of the many-piece generator's slabs: 3 × 0.03 × 2.4 m, which a walker steps
// onto and over at every scale.
void many_scene(renderer::SceneData& scene) {
  const MeshSource meshes[] = {box_mesh(Vec3{1.5f, 0.015f, 1.2f})};
  build_scene(meshes, {}, scene);
  renderer::StreamedPlacements entry;
  entry.generator = "collision_test_many";
  entry.params = JsonValue::object();
  entry.where = "test.json: placements 0";
  entry.meshes.push_back(0);
  scene.streamed.push_back(entry);
  scene.world.enabled = true;
  scene.dynamic = true;
}

// A walker's host, as engine-view's: the ring updated once a tick from the feet before the step,
// a budget of two tiles, the collision `follow`ed — with the tiles built ahead or not, and with the
// many-piece generator's slabs on them or none.
// `runner` (T166): engine-view's walker since T166 — four workers, the builds handed over twice
// that many at a time by when the ring will want them, and a lead of 4 s along the walker's own
// velocity.
WalkChain walk_east(bool ahead, bool pieces = false, bool runner = false) {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  if (pieces) many_scene(scene);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystemConfig pool = one_worker();
  if (runner) pool.performance_workers = 4;
  jobs::JobSystem workers(pool);
  SceneCollision collision;
  Config config;
  config.prefetch_radius_tiles = ahead ? 2.5f : 0.0f;
  if (runner) {
    config.ring_radius_tiles = 1.5f;
    config.lead_s = 4.0f;
    config.prefetch_slots = 8;
  }
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source,
                                   ahead ? &workers : nullptr),
                  error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());
  sim::ObserverSet observers;
  const WorldPos start{5.0, 0.0, 7.0};
  collision.prefetch(start);
  // The start's builds given their time once (T285: `settle_ahead`), so the first fill takes
  // builds a worker finished whatever the machine's load, and the counts below that need one are
  // the case's; after it the workers race the walk, and only the bodies are held to.
  if (ahead) collision.settle_ahead();
  observers.add(start, 1.0f);
  world.update(observers, 0, true);
  physics::CharacterBody body;
  physics::CharacterConfig c;
  c.step_hz = 240;
  c.walk_speed = 12.0f;
  f32 y = 0.0f;
  REQUIRE(collision.ground_height(start, y));
  REQUIRE(body.create(physics, c, start + DVec3{0.0, static_cast<f64>(y) + 0.02, 0.0}) ==
          physics::Status::Ok);
  physics::CharacterInput east;
  east.move = Vec3{1.0f, 0.0f, 0.3f};
  WalkChain out;
  WorldPos last = body.feet();
  for (u64 tick = 1; tick <= 4800; ++tick) {
    const DVec3 moved = body.feet() - last;
    last = body.feet();
    collision.prefetch(body.feet(), Vec3{static_cast<f32>(moved.x * 240.0), 0.0f,
                                         static_cast<f32>(moved.z * 240.0)});
    observers.clear();
    observers.add(body.feet(), 1.0f);
    world.update(observers, tick, false);
    (void)collision.follow(body);
    REQUIRE(body.step(east) == physics::Status::Ok);
    out.hashes.push_back(body.hash());
    out.feet.push_back(body.feet());
  }
  out.stats = collision.stats();
  out.built_alive = physics.built_shape_count();
  return out;
}

}  // namespace

// **The ground built ahead of the ring changes no body** (scene_collision.md, "The ground built
// ahead of the ring"). A walker crossing tiles at 12 m/s with each tile's heights built on a worker
// before the ring takes it walks the same walk, state for state, as one whose ticks build every
// tile themselves: the bodies are made on the same ticks in the same order, so they get the same
// ids, and the heights are the same call's.
TEST_CASE("scene_collision: the ground built ahead of the ring changes no body") {
  const WalkChain plain = walk_east(false);
  const WalkChain ahead = walk_east(true);
  REQUIRE(plain.hashes.size() == ahead.hashes.size());
  u32 differ = 0;
  for (u32 k = 0; k < plain.hashes.size(); ++k)
    differ += plain.hashes[k] == ahead.hashes[k] ? 0u : 1u;
  const DVec3 walked = plain.feet.back() - plain.feet.front();
  MESSAGE("walked " << std::sqrt(walked.x * walked.x + walked.z * walked.z) << " m; "
                    << plain.stats.activated << " tiles activated; ahead: "
                    << ahead.stats.prefetch_submitted << " built ahead, " << ahead.stats.prefetched
                    << " taken ready, " << ahead.stats.prefetch_waits << " waited for, "
                    << ahead.stats.prefetch_inline << " built on the tick, "
                    << ahead.stats.prefetch_dropped << " let go; " << differ << " states differ");
  CHECK(differ == 0);
  CHECK(plain.feet.back() == ahead.feet.back());
  CHECK(plain.stats.bodies_created == ahead.stats.bodies_created);
  CHECK(plain.stats.activated == ahead.stats.activated);
  CHECK(plain.stats.prefetch_submitted == 0);
  CHECK(ahead.stats.prefetch_submitted > 0);
  CHECK(ahead.stats.prefetched > 0);
  CHECK(ahead.stats.prefetched + ahead.stats.prefetch_waits + ahead.stats.prefetch_inline <=
        ahead.stats.activated);
}

// **The placements built ahead of the ring change no body** (scene_collision.md, "The placements
// built ahead"). The same walk over tiles of 24 slabs each, at four scales: built ahead, each
// tile's generator call, its proxies' cut and their shapes and its compound's shape are a worker's,
// and the tick only adopts the compound and makes the bodies, in the ring's order — so the walker,
// which steps onto and over slabs all the way, walks the same walk state for state as one whose
// ticks build everything themselves, and nothing a build made outlives the walk.
TEST_CASE("scene_collision: the placements built ahead of the ring change no body") {
  const WalkChain plain = walk_east(false, true);
  const WalkChain ahead = walk_east(true, true);
  REQUIRE(plain.hashes.size() == ahead.hashes.size());
  u32 differ = 0;
  for (u32 k = 0; k < plain.hashes.size(); ++k)
    differ += plain.hashes[k] == ahead.hashes[k] ? 0u : 1u;
  const DVec3 walked = plain.feet.back() - plain.feet.front();
  MESSAGE("walked " << std::sqrt(walked.x * walked.x + walked.z * walked.z) << " m over "
                    << plain.stats.activated << " tiles of " << k_many_pieces << " slabs ("
                    << plain.stats.max_placements << " pieces held at most, " << plain.stats.proxies
                    << " proxies); ahead: " << ahead.stats.prefetch_submitted << " built ahead, "
                    << ahead.stats.placements_ahead << " activations' placements "
                    << "from a build, " << ahead.stats.prefetched << " ready, "
                    << ahead.stats.prefetch_waits << " waited for, " << ahead.stats.prefetch_inline
                    << " on the tick; the tick's placements " << plain.stats.placement_ns / 1000
                    << " us without, " << ahead.stats.placement_ns / 1000
                    << " us with (the worker's " << ahead.stats.ahead_placement_ns / 1000
                    << " us); " << differ << " states differ");
  CHECK(differ == 0);
  CHECK(plain.feet.back() == ahead.feet.back());
  CHECK(plain.stats.bodies_created == ahead.stats.bodies_created);
  CHECK(plain.stats.activated == ahead.stats.activated);
  CHECK(plain.stats.max_placements == ahead.stats.max_placements);
  CHECK(plain.stats.proxies == ahead.stats.proxies);
  CHECK(plain.stats.max_placements >= 9 * k_many_pieces / 2);
  CHECK(plain.stats.placements_ahead == 0);
  CHECK(ahead.stats.placements_ahead > 0);
  CHECK(ahead.stats.prefetched > 0);
  CHECK(ahead.stats.ahead_placement_ns > 0);
  // The walk went over the slabs, not round them: it is as long as the plain ground's.
  const WalkChain bare = walk_east(false, false);
  const DVec3 bare_walked = bare.feet.back() - bare.feet.front();
  CHECK(std::sqrt(walked.x * walked.x + walked.z * walked.z) >
        0.9 * std::sqrt(bare_walked.x * bare_walked.x + bare_walked.z * bare_walked.z));
  CHECK(bare.hashes.back() != plain.hashes.back());  // and the slabs were walked on
  // Without a build ahead the only built shapes are the cached proxies.
  CHECK(plain.built_alive == plain.stats.proxies);
}

// **Ahead of a running walker, the same walk** (T166; scene_collision.md, "Ahead of a running
// walker"). Four workers, the builds handed over by when the ring will want them and along the
// walker's velocity: only when and where a tile is built changes, so the walk over the slabs is
// the one whose ticks build everything themselves, state for state.
TEST_CASE("scene_collision: builds ahead of a runner, on four workers by need, change no body") {
  const WalkChain plain = walk_east(false, true);
  const WalkChain runner = walk_east(true, true, true);
  REQUIRE(plain.hashes.size() == runner.hashes.size());
  u32 differ = 0;
  for (u32 k = 0; k < plain.hashes.size(); ++k)
    differ += plain.hashes[k] == runner.hashes[k] ? 0u : 1u;
  MESSAGE(plain.stats.activated << " tiles; on four workers by need: "
                                << runner.stats.prefetch_submitted << " handed over, "
                                << runner.stats.prefetched << " ready, "
                                << runner.stats.prefetch_waits << " waited for, "
                                << runner.stats.prefetch_inline << " on the tick, "
                                << runner.stats.prefetch_dropped << " let go; " << differ
                                << " states differ");
  CHECK(differ == 0);
  CHECK(plain.feet.back() == runner.feet.back());
  CHECK(plain.stats.bodies_created == runner.stats.bodies_created);
  CHECK(plain.stats.activated == runner.stats.activated);
  CHECK(plain.stats.max_placements == runner.stats.max_placements);
  CHECK(plain.stats.proxies == runner.stats.proxies);
  CHECK(runner.stats.prefetched > 0);
  CHECK(runner.stats.placements_ahead > 0);
}

// **A build the walker turned away from leaks no shape** (docs: "The placements built ahead"). A
// tile's compound is built on the worker before the ring takes it; one whose tile the ring never
// activates is released with its build. Builds ahead of a camera at the origin finish, the ring
// takes its nine tiles, and the walker jumps 3 km away, to a tile's centre where the generator puts
// nothing: the builds left behind are dropped and freed, and the physics world holds the shapes of
// the tiles it holds and the cached proxies, and nothing else.
TEST_CASE("scene_collision: a tile left before activation leaks no shape") {
  renderer::SceneData scene;
  many_scene(scene);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystem workers(one_worker());
  u32 proxies = 0;
  {
    SceneCollision collision;
    Config config;
    config.prefetch_radius_tiles = 3.5f;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error, nullptr, &workers),
                    error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    const WorldPos origin{16.0, 0.0, 16.0};
    collision.prefetch(origin);
    const u64 submitted = collision.stats().prefetch_submitted;
    CHECK(submitted > 9);
    // Every build's job returned (T285: `settle_ahead`, where this case polled the shapes alive
    // and then took a job not quite returned as waited for): each made its tile's compound, and
    // the proxies are four, one per scale.
    collision.settle_ahead();
    REQUIRE(physics.built_shape_count() == submitted + 4);
    CHECK(physics.shape_count() == 0);  // nothing is in the world's table before an activation
    world.update(observer_at(origin), 0, true);
    const Stats& s = collision.stats();
    CHECK(s.tiles == 9);
    CHECK(s.prefetched == 9);
    CHECK(s.prefetch_waits == 0);
    CHECK(s.placements_ahead == 9);
    proxies = s.proxies;
    CHECK(proxies == 4);
    // The nine tiles' compounds are the world's now; the builds round them still hold theirs.
    CHECK(physics.shape_count() == 9);
    CHECK(physics.built_shape_count() == proxies + (submitted - 9));
    // Away: the builds left behind are let go, and freed once their jobs have returned (they all
    // have: settled above), with every compound they held, by the first call.
    const WorldPos away{3024.0, 0.0, 16.0};
    collision.prefetch(away);
    CHECK(collision.stats().prefetch_dropped == submitted - 9);
    CHECK(physics.built_shape_count() == proxies);
    // The builds handed over out here run out, and nothing is left alive of them at the next call
    // (a tick's); the case waited 50 ms for that until T285, which is the scheduler's.
    collision.settle_ahead();
    collision.prefetch(away);
    CHECK(physics.built_shape_count() == proxies);
    world.update(observer_at(away), 1, true);
    CHECK(collision.stats().tiles == 9);
    CHECK(collision.stats().placements == 0);  // nothing out here
    CHECK(physics.shape_count() == 0);
    // Back: the tiles are built again, from the proxies already cached.
    collision.prefetch(origin);
    world.update(observer_at(origin), 2, true);
    CHECK(collision.stats().placements == 9 * k_many_pieces);
    CHECK(collision.stats().proxies == proxies);
    CHECK(physics.shape_count() == 9);
  }
  // The consumer gone, nothing it built is alive.
  CHECK(physics.built_shape_count() == 0);
  CHECK(physics.shape_count() == 0);
}

// **The workers parked, for a test** (T285; scene_collision.md, "The workers parked, for a test"):
// builds handed over while the consumer is paused are kept back, so no worker runs one however
// long the tick takes (the source counts its calls, and only the tick's thread made any); the
// fill finds every build not started and makes each on the tick, and `settle_ahead` returns at
// once. Let go, the kept builds run (those the tick took run to nothing), and once settled the
// next fill finds every build it wants finished. A consumer gone while paused lets its kept builds
// go unrun. Every check is on a count a parked worker cannot change, never on a time.
TEST_CASE("scene_collision: parked workers build nothing until they are let go") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystem workers(one_worker());
  Config config;
  config.prefetch_radius_tiles = 2.5f;
  const WorldPos here{16.0, 0.0, 16.0};
  u64 handed = 0;
  {
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                    error);
    world::World world(ring(2));
    world.add_consumer(collision.consumer());
    collision.pause_ahead(true);
    collision.prefetch(here);
    handed = collision.stats().prefetch_submitted;
    collision.settle_ahead();  // at once: nothing it could wait for was handed over
    CHECK(slow.calls.load() == 0);
    slow.tick = std::this_thread::get_id();
    world.update(observer_at(here), 0, true);
    const Stats s = collision.stats();  // a copy: the counters go on below
    MESSAGE(handed << " builds kept back; the fill's " << s.activated
                   << " activations: " << s.prefetched << " ready, " << s.prefetch_waits
                   << " waited for, " << s.prefetch_inline << " made on the tick");
    CHECK(handed > s.activated);
    CHECK(s.activated == 9);
    CHECK(s.prefetch_inline == s.activated);
    CHECK(s.prefetched == 0);
    CHECK(s.prefetch_waits == 0);
    CHECK(slow.calls.load() == s.activated);
    CHECK(slow.tick_calls.load() == s.activated);
    // Let go: each kept build runs once, those the fill took to nothing.
    collision.pause_ahead(false);
    collision.settle_ahead();
    CHECK(slow.calls.load() == handed);
    // A tile on, the ring's new tiles are the builds that ran.
    const WorldPos next{48.0, 0.0, 16.0};
    collision.prefetch(next);
    collision.settle_ahead();
    const u64 inline_before = collision.stats().prefetch_inline;
    world.update(observer_at(next), 1, true);
    const Stats t = collision.stats();
    CHECK(t.prefetched > 0);
    CHECK(t.prefetched == t.activated - s.activated);
    CHECK(t.prefetch_waits == 0);
    CHECK(t.prefetch_inline == inline_before);
    CHECK(slow.tick_calls.load() == s.activated);
  }
  // Gone while paused: what it kept back is let go unrun, and nothing waits for it.
  const u32 calls = slow.calls.load();
  {
    SceneCollision parked;
    std::string error;
    REQUIRE_MESSAGE(parked.create(physics, scene, &ground, config, &error, &source, &workers),
                    error);
    parked.pause_ahead(true);
    parked.prefetch(here);
    CHECK(parked.stats().prefetch_submitted == handed);
  }
  CHECK(slow.calls.load() == calls);
}

// **The question a held walker asks** (W200; scene_collision.md, "The walker held, not the
// frame"): with its builds kept back the ring is not ready, and asking builds nothing, on this
// thread or another; once they have run it is ready, and the fill it answered for takes every tile
// finished. With no job system nothing is on the way and nothing is waited for: ready at once, the
// tick building its tiles as it always did. Every check is on a count a parked worker cannot
// change. Red when `ring_ready` answers from the builds asked for rather than the ones finished,
// or builds or waits itself, or answers false where no worker will ever answer (a walker held to
// the bound for nothing).
TEST_CASE("scene_collision: a ring is ready once every tile's build has finished") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystem workers(one_worker());
  Config config;
  config.prefetch_radius_tiles = 2.5f;
  config.ring_radius_tiles = 1.5f;
  const WorldPos here{16.0, 0.0, 16.0};
  std::string error;
  {
    SceneCollision collision;
    REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                    error);
    world::World world(ring(2));
    world.add_consumer(collision.consumer());
    CHECK(!collision.ring_ready(here));  // nothing asked for yet
    collision.pause_ahead(true);
    collision.prefetch(here);
    CHECK(!collision.ring_ready(here));
    CHECK(slow.calls.load() == 0);
    collision.pause_ahead(false);
    collision.settle_ahead();
    slow.tick = std::this_thread::get_id();
    CHECK(collision.ring_ready(here));
    world.update(observer_at(here), 0, true);
    const Stats s = collision.stats();
    CHECK(s.activated == 9);
    CHECK(s.prefetched == s.activated);
    CHECK(s.prefetch_waits == 0);
    CHECK(s.prefetch_inline == 0);
    CHECK(slow.tick_calls.load() == 0);
    CHECK(collision.ring_ready(here));  // every tile held
  }
  {
    SceneCollision alone;
    REQUIRE_MESSAGE(alone.create(physics, scene, &ground, config, &error, &source, nullptr), error);
    CHECK(alone.ring_ready(here));
  }
}

// **A tile the last look for tiles was short of** (W200): `prefetch` looks for tiles again only
// once the walker has moved a metre, and a held walker does not move, so a ring with a wanted tile
// nobody has begun must bring the next look on, or the hold would run to its bound with nothing
// being built. Here the reach is the ring's own 1.5 tiles: at x = 31.5 m the tile centred at 80 m
// is 1.52 tiles off, and 0.75 m on it is 1.49.
TEST_CASE("scene_collision: a ring that is not ready has its missing tile begun") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystem workers(one_worker());
  Config config;
  config.prefetch_radius_tiles = 1.5f;
  config.ring_radius_tiles = 1.5f;
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                  error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());
  const WorldPos first{31.5, 0.0, 16.0};
  const WorldPos later{32.25, 0.0, 16.0};
  collision.prefetch(first);
  collision.settle_ahead();
  REQUIRE(collision.ring_ready(first));
  world.update(observer_at(first), 0, true);
  const u64 before = collision.stats().prefetch_submitted;
  collision.prefetch(later);
  CHECK(collision.stats().prefetch_submitted == before);  // under a metre: no look
  CHECK(!collision.ring_ready(later));
  collision.prefetch(later);
  CHECK(collision.stats().prefetch_submitted == before + 1);
  collision.settle_ahead();
  CHECK(collision.ring_ready(later));
  world.update(observer_at(later), 1, true);
  CHECK(collision.stats().prefetched == collision.stats().activated);
}

// **A fill asked for only when its ring is ready never blocks** (W200): the slow source of the
// cases beside this one, 40 ms a tile on four workers. The loop stands for the held ticks: it asks
// and goes on, `prefetch` a turn as a held walker's tick does; then the fill takes nine finished
// builds, none waited for and none made here. Counted, never timed: the minute is the deadline of
// a pool that never answers, and fails the case.
TEST_CASE("scene_collision: a fill that waited for a ready ring takes finished builds alone") {
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  slow.delay_ms = 40;
  slow.tick = std::this_thread::get_id();
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystemConfig pool = one_worker();
  pool.performance_workers = 4;
  jobs::JobSystem workers(pool);
  Config config;
  config.prefetch_radius_tiles = 2.5f;
  config.ring_radius_tiles = 1.5f;
  config.prefetch_slots = 8;
  SceneCollision collision;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                  error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());
  const WorldPos there{4016.0, 0.0, -2000.0};
  u32 held = 0;
  const auto until = std::chrono::steady_clock::now() + SlowSource::k_deadline;
  while (!collision.ring_ready(there)) {
    REQUIRE(std::chrono::steady_clock::now() < until);
    collision.prefetch(there);
    ++held;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  world.update(observer_at(there), 0, true);
  const Stats& s = collision.stats();
  MESSAGE("held " << held << " turns; " << s.activated << " activations, " << s.prefetched
                  << " ready, " << s.prefetch_waits << " waited for, " << s.prefetch_inline
                  << " made on the tick");
  CHECK(held > 0);
  CHECK(s.activated == 9);
  CHECK(s.prefetched == s.activated);
  CHECK(s.prefetch_waits == 0);
  CHECK(s.prefetch_inline == 0);
  CHECK(slow.tick_calls.load() == 0);
}

// **A tile whose build is pending blocks only for its own tile.** A teleport's first fill
// activates every tile of the ring at once, while the worker is still building them ahead from a
// source that takes 40 ms a tile: each activation takes its finished build, waits for the one
// running, or builds its own on the tick — one tile's 40 ms at most, never the queue's. Here the
// one worker is on the ring's tile (126, -62) when the tick asks for it, and the source keeps it
// there until the tick has begun to wait (`hold_waited`), so the fill waits for that build once
// and makes the other eight itself, whatever the machine's load (T482).
TEST_CASE("scene_collision: a tile activated with its build pending waits for that tile alone") {
  constexpr u32 k_delay_ms = 40;
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  slow.delay_ms = k_delay_ms;
  // The ring round (4016, -2000): tiles 124 to 126 across, -64 to -62 along. The builds queued
  // past it wait until the fill is over, so a fill that waited for the queue, or built a tile of
  // it on the tick, would wait a minute for a shut gate and count it (T199: this case held the
  // slowest activation and wait under 120 ms, and on a busy machine took 244).
  slow.hold_outside = true;
  slow.x0 = 124;
  slow.x1 = 126;
  slow.z0 = -64;
  slow.z1 = -62;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystem workers(one_worker());
  SceneCollision collision;
  Config config;
  config.prefetch_radius_tiles = 2.5f;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                  error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());
  // Looked for first from round (4080, -1904): in tile order the first of its tiles is the ring's
  // (126, -62) and the second, (127, -62), is past the ring. So the worker builds the one, held
  // until the tick waits for it, and then stops at the shut gate with the rest behind it.
  slow.hold_waited = &collision;
  slow.wait_x = 126;
  slow.wait_z = -62;
  // The gate opens on every way out. A REQUIRE that fails before `slow.open()` below would leave
  // the held build and every build queued behind the shut gate to their minute each, and the
  // collision's end waits for them all: a failure told after twenty minutes instead of seconds.
  struct OpenOnExit {
    SlowSource& source;
    ~OpenOnExit() { source.open(); }
  } open_on_exit{slow};
  collision.prefetch(WorldPos{4080.0, 0.0, -1904.0});
  {
    std::unique_lock<std::mutex> lock(slow.mutex);
    REQUIRE(slow.changed.wait_for(lock, SlowSource::k_deadline, [&] { return slow.holding; }));
  }
  const WorldPos there{4016.0, 0.0, -2000.0};
  collision.prefetch(there);
  const u64 queued = collision.stats().prefetch_submitted;
  slow.tick = std::this_thread::get_id();
  const auto from = std::chrono::steady_clock::now();
  world.update(observer_at(there), 0, true);
  const f64 fill_ms =
      std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - from).count();
  slow.tick = std::thread::id{};
  const u32 tick_calls = slow.tick_calls.load();
  const u32 held = slow.held_too_long.load();
  slow.open();
  const Stats& s = collision.stats();
  const f64 most_ms = static_cast<f64>(s.max_activate_ns) / 1.0e6;
  const f64 wait_ms = static_cast<f64>(s.max_prefetch_wait_ns) / 1.0e6;
  MESSAGE(queued << " tiles queued at 40 ms each; the fill's " << s.activated
                 << " activations took " << fill_ms << " ms, the slowest " << most_ms << " ms; "
                 << s.prefetched << " ready, " << s.prefetch_waits << " waited for (the longest "
                 << wait_ms << " ms), " << s.prefetch_inline << " built on the tick");
  CHECK(s.tiles == 9);
  CHECK(queued > s.activated);
  CHECK(s.prefetched + s.prefetch_waits + s.prefetch_inline == s.activated);
  // The wait the case is named for: the build that was running when the tick asked for it, seen by
  // that build itself while it was held, and no other.
  CHECK(slow.begun_at_release.load() == 1);
  CHECK(s.prefetch_waits == 1);
  CHECK(collision.prefetch_waits_begun() == s.prefetch_waits);
  CHECK(s.prefetched == 0);
  CHECK(s.prefetch_inline == 8);
  // One tile's work at most: the fill finished while every build past the ring was still shut, so
  // no activation waited for the queue; and the tick asked the source once for each tile it built
  // itself and for nothing else.
  CHECK(held == 0);
  CHECK(tick_calls == s.prefetch_inline);
  // And the ground is the source's wherever it was built: (4016, -2000) is a lattice point.
  f32 h = 0.0f;
  REQUIRE(collision.ground_height(there, h));
  f32 expect[1] = {0.0f};
  REQUIRE(
      periodic_heights(nullptr, 0.0, 1000, 0, 4016, -2000, 1, 1, 0, 1, std::span<f32>(expect, 1)));
  CHECK(h == expect[0]);
}

// **A drop's ring is built on every worker at once** (T166; scene_collision.md, "Ahead of a
// running walker"). The owner's walk of the forest filled a dropped walker's ring tile after tile
// on the tick — seven tiles, 873 ms — while one worker sat behind a queue in tile order. With four
// workers and slots, the ring's tiles are handed over first and together, the tick building one of
// them itself, so a fill of nine tiles at 40 ms each takes a few tiles' time, not nine; and the
// slots keep the tiles past the ring waiting their turn instead of queued in front of them.
TEST_CASE("scene_collision: a drop's ring is built on every worker at once") {
  constexpr u32 k_delay_ms = 40;
  const auto fill = [&](u32 workers_n, u32 slots, u32 meet, u64& submitted, Stats& out, u32& most) {
    TestGround g;
    scene_gen::GroundProvider ground(&k_still_ops, &g);
    SlowSource slow;
    slow.delay_ms = k_delay_ms;
    slow.meet = meet;
    const scene_gen::TileSource source{&k_slow_ops, &slow};
    renderer::SceneData scene;
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    jobs::JobSystemConfig pool = one_worker();
    pool.performance_workers = workers_n;
    jobs::JobSystem workers(pool);
    SceneCollision collision;
    Config config;
    config.prefetch_radius_tiles = 2.5f;
    config.ring_radius_tiles = 1.5f;
    config.prefetch_slots = slots;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                    error);
    world::World world(ring(2));
    world.add_consumer(collision.consumer());
    const WorldPos there{4016.0, 0.0, -2000.0};
    collision.prefetch(there);
    submitted = collision.stats().prefetch_submitted;
    const auto from = std::chrono::steady_clock::now();
    world.update(observer_at(there), 0, true);
    const f64 ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - from).count();
    out = collision.stats();
    most = slow.most.load();
    f32 h = 0.0f;
    CHECK(collision.ground_height(there, h));
    return ms;
  };
  u64 serial_submitted = 0;
  u64 parallel_submitted = 0;
  Stats serial;
  Stats parallel;
  u32 serial_most = 0;
  u32 parallel_most = 0;
  const f64 serial_ms = fill(1, 0, 0, serial_submitted, serial, serial_most);
  const f64 parallel_ms = fill(4, 8, 3, parallel_submitted, parallel, parallel_most);
  MESSAGE("a fill of " << serial.activated << " tiles at 40 ms: one worker, every build queued ("
                       << serial_submitted << "): " << serial_ms << " ms, " << serial_most
                       << " at once, " << serial.prefetch_inline
                       << " on the tick; four workers by need (" << parallel_submitted
                       << " handed over): " << parallel_ms << " ms, " << parallel_most
                       << " at once, " << parallel.prefetch_inline << " on the tick, "
                       << parallel.prefetch_waits << " waited for");
  CHECK(serial.tiles == 9);
  CHECK(parallel.tiles == 9);
  // The ring's tiles alone were handed over: the rest wait their turn behind them.
  CHECK(parallel_submitted == parallel.activated);
  CHECK(parallel_submitted < serial_submitted);
  // Nine tiles on five threads (four workers and the tick) take two or three tiles' time; one
  // after another take nine. Counted, not timed (T199: the time is the scheduler's on a busy
  // machine): one worker and the tick build two tiles at once at most, four workers and the tick
  // were seen to build three.
  CHECK(serial_most <= 2);
  CHECK(parallel_most >= 3);
}

// **A flight that outruns the builds hands none over** (T172; scene_collision.md, "Ahead of a
// running walker"). The owner's drop after a flight at 1,375 m/s found its four workers on builds
// the flight had passed. With builds taking 40 ms here and a reach of 2.5 tiles of 32 m, a camera
// faster than 160 m in 40 ms (4,000 m/s) is gone before any build it asks for is done: nothing is
// handed over while it flies that fast, a walker's pace and a drop are handed over as before, and
// the estimate the rule reads is the builds' own time.
TEST_CASE("scene_collision: a flight that outruns the builds hands none over") {
  constexpr u32 k_delay_ms = 40;
  TestGround g;
  scene_gen::GroundProvider ground(&k_still_ops, &g);
  SlowSource slow;
  slow.delay_ms = k_delay_ms;
  const scene_gen::TileSource source{&k_slow_ops, &slow};
  renderer::SceneData scene;
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystemConfig pool = one_worker();
  pool.performance_workers = 4;
  jobs::JobSystem workers(pool);
  SceneCollision collision;
  Config config;
  config.prefetch_radius_tiles = 2.5f;
  config.ring_radius_tiles = 1.5f;
  config.prefetch_slots = 8;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, &ground, config, &error, &source, &workers),
                  error);
  world::World world(ring(2));
  world.add_consumer(collision.consumer());
  // No build has run: nothing is outrun, whatever the speed.
  const WorldPos there{4016.0, 0.0, -2000.0};
  collision.prefetch(there, Vec3{20000.0f, 0.0f, 0.0f});
  CHECK(collision.stats().prefetch_outrun == 0);
  CHECK(collision.stats().prefetch_submitted > 0);
  world.update(observer_at(there), 0, true);
  const f64 estimate = collision.stats().build_estimate_s;
  CHECK(estimate >= 0.001 * k_delay_ms);
  // At 20 km/s the reach's 160 m pass in 8 ms: a build of 40 ms is of no use.
  const WorldPos away{9016.0, 0.0, -2000.0};
  const u64 before = collision.stats().prefetch_submitted;
  collision.prefetch(away, Vec3{20000.0f, 0.0f, 0.0f});
  CHECK(collision.stats().prefetch_submitted == before);
  CHECK(collision.stats().prefetch_outrun == 1);
  // At a walker's pace the same place's builds are handed over.
  collision.prefetch(away, Vec3{5.0f, 0.0f, 0.0f});
  const u64 walking = collision.stats().prefetch_submitted;
  CHECK(walking > before);
  // And a drop there (no velocity) as well, after a flight that handed nothing over.
  const WorldPos further{14016.0, 0.0, -2000.0};
  collision.prefetch(further, Vec3{20000.0f, 0.0f, 0.0f});
  CHECK(collision.stats().prefetch_submitted == walking);
  collision.prefetch(further);
  CHECK(collision.stats().prefetch_submitted > walking);
  MESSAGE("builds at " << k_delay_ms << " ms: estimate " << estimate * 1000.0 << " ms; "
                       << collision.stats().prefetch_outrun << " ticks outrun");
}

namespace {

// T169: a placement generator whose `tile` takes 40 ms, as a forest tile's did in its kit reads
// and recipe hashing, and counts how many of its calls ran at once. Under two names: one that says
// nothing, which the collision asks under its one lock, and one whose tile says it is reentrant.
std::atomic<u32> g_slow_now{0};
std::atomic<u32> g_slow_most{0};
// With `g_slow_meet` set, a call waits (a minute at most) until that many have run at once, as
// `SlowSource::meet` does: side by side is then seen whenever the threads are scheduled (T199).
std::atomic<u32> g_slow_meet{0};
std::mutex g_slow_mutex;
std::condition_variable g_slow_changed;
constexpr u32 k_slow_tile_ms = 40;
bool slow_tile(void*, scene_gen::TileCoord tile, const scene_gen::Context& context,
               scene_gen::Placements& out, std::string*) {
  const u32 now = g_slow_now.fetch_add(1) + 1;
  u32 most = g_slow_most.load();
  while (now > most && !g_slow_most.compare_exchange_weak(most, now)) {
  }
  {
    std::unique_lock<std::mutex> lock(g_slow_mutex);
    g_slow_changed.notify_all();
    const u32 meet = g_slow_meet.load();
    if (meet > 0)
      g_slow_changed.wait_until(lock, std::chrono::steady_clock::now() + std::chrono::seconds(60),
                                [meet] { return g_slow_most.load() >= meet; });
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(k_slow_tile_ms));
  g_slow_now.fetch_sub(1);
  const f64 size = static_cast<f64>(context.tile_size);
  scene_gen::Placement p;
  p.mesh = 0;
  p.position = WorldPos{(static_cast<f64>(tile.x) + 0.5) * size, 0.0,
                        (static_cast<f64>(tile.z) + 0.5) * size};
  out.instances.push_back(p);
  out.things = 1;
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_slow{.name = "collision_test_slow",
                                                   .open = &posts_open,
                                                   .close = &posts_close,
                                                   .expand = &posts_expand,
                                                   .meshes = &posts_meshes,
                                                   .tile = &slow_tile};
const scene_gen::Registrar k_slow_registrar{k_slow};
constexpr scene_gen::PlacementGeneratorDesc k_slow_side{.name = "collision_test_slow_side",
                                                        .open = &posts_open,
                                                        .close = &posts_close,
                                                        .expand = &posts_expand,
                                                        .meshes = &posts_meshes,
                                                        .tile = &slow_tile,
                                                        .tile_reentrant = true};
const scene_gen::Registrar k_slow_side_registrar{k_slow_side};

// The many-piece generator under a name whose tile says it is reentrant, which it is: it reads
// nothing but its arguments and counts its calls atomically.
constexpr scene_gen::PlacementGeneratorDesc k_many_side{.name = "collision_test_many_side",
                                                        .open = &many_open,
                                                        .close = &many_close,
                                                        .expand = &posts_expand,
                                                        .meshes = &posts_meshes,
                                                        .tile = &many_tile,
                                                        .occupies = &many_occupies,
                                                        .tile_reentrant = true};
const scene_gen::Registrar k_many_side_registrar{k_many_side};

// A streamed scene of one box and one entry of `generator`, which places on mesh 0.
void one_entry_scene(const char* generator, renderer::SceneData& scene) {
  const MeshSource meshes[] = {box_mesh(Vec3{0.5f, 0.5f, 0.5f})};
  build_scene(meshes, {}, scene);
  renderer::StreamedPlacements entry;
  entry.generator = generator;
  entry.params = JsonValue::object();
  entry.where = "test.json: placements 0";
  entry.meshes.push_back(0);
  scene.streamed.push_back(entry);
  scene.world.enabled = true;
  scene.dynamic = true;
}

}  // namespace

// **A ring's tiles are built side by side where their generator says so** (T169;
// scene_collision.md, "Ahead of a running walker"). The drop above with the 40 ms in the
// generator's `tile` instead of the ground's heights: four workers and the tick build the ring's
// nine tiles, and a generator that says nothing is asked one call at a time under the collision's
// one lock — the forest's 339 ms drop after T166 — while one whose tile is reentrant is asked on
// all five threads at once.
TEST_CASE("scene_collision: a drop's ring asks a reentrant generator side by side") {
  const auto fill = [&](const char* generator, u32 meet, u32& most, Stats& out) {
    renderer::SceneData scene;
    one_entry_scene(generator, scene);
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    jobs::JobSystemConfig pool = one_worker();
    pool.performance_workers = 4;
    jobs::JobSystem workers(pool);
    SceneCollision collision;
    Config config;
    config.prefetch_radius_tiles = 2.5f;
    config.ring_radius_tiles = 1.5f;
    config.prefetch_slots = 8;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error, nullptr, &workers),
                    error);
    world::World world(ring(2));
    world.add_consumer(collision.consumer());
    g_slow_now = 0;
    g_slow_most = 0;
    g_slow_meet = meet;
    const WorldPos there{4016.0, 0.0, -2000.0};
    collision.prefetch(there);
    const auto from = std::chrono::steady_clock::now();
    world.update(observer_at(there), 0, true);
    const f64 ms =
        std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - from).count();
    out = collision.stats();
    most = g_slow_most.load();
    g_slow_meet = 0;
    return ms;
  };
  u32 locked_most = 0;
  u32 side_most = 0;
  Stats locked;
  Stats side;
  const f64 locked_ms = fill("collision_test_slow", 0, locked_most, locked);
  const f64 side_ms = fill("collision_test_slow_side", 2, side_most, side);
  MESSAGE("a fill of " << locked.activated << " tiles whose generator takes 40 ms, on four workers "
                       << "and the tick: under the one lock " << locked_ms << " ms (at most "
                       << locked_most << " call at once), side by side " << side_ms
                       << " ms (at most " << side_most << " at once; " << side.prefetch_inline
                       << " on the tick, " << side.prefetch_waits << " waited for)");
  CHECK(locked.tiles == 9);
  CHECK(side.tiles == 9);
  CHECK(locked.placements == 9);
  CHECK(side.placements == 9);
  CHECK(locked_most == 1);
  CHECK(side_most > 1);
  // Nine calls of 40 ms one after another (a floor no load lowers), against calls side by side:
  // counted above, not timed (T199: the side-by-side fill's time is the scheduler's on a busy
  // machine, and once took 348 ms against the locked fill's 454).
  CHECK(locked_ms > 7.0 * k_slow_tile_ms);
  MESSAGE("side by side " << side_ms << " ms against " << locked_ms << " ms under the lock");
}

namespace {

// Everything a ring holds, word for word (T169): every held tile's coordinate and every piece of
// it — the mesh, the entry, the instance, its place and turn to the bit, and its proxy's triangles,
// vertices and parts — and a grid of rays straight down over the ring: each answer's height to the
// bit, the compound's child it met and the normal there, or a miss.
struct RingBytes {
  Vector<u32> pieces;
  Vector<u64> rays;
  u32 hits = 0;
  Stats stats;
};

void push_bits(Vector<u32>& out, f32 v) { out.push_back(std::bit_cast<u32>(v)); }

void held_bytes(const SceneCollision& collision, const physics::World& physics, WorldPos centre,
                RingBytes& out) {
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    out.pieces.push_back(static_cast<u32>(tile.coord.x));
    out.pieces.push_back(static_cast<u32>(tile.coord.z));
    out.pieces.push_back(tile.pieces);
    for (u32 k = 0; k < tile.pieces; ++k) {
      HeldPiece p;
      REQUIRE(collision.held_piece(t, k, p));
      out.pieces.push_back(p.mesh);
      out.pieces.push_back(p.instance);
      out.pieces.push_back(p.entry);
      push_bits(out.pieces, p.offset.x);
      push_bits(out.pieces, p.offset.y);
      push_bits(out.pieces, p.offset.z);
      push_bits(out.pieces, p.rotation.x);
      push_bits(out.pieces, p.rotation.y);
      push_bits(out.pieces, p.rotation.z);
      push_bits(out.pieces, p.rotation.w);
      out.pieces.push_back(static_cast<u32>(p.vertices.size()));
      for (const Vec3& v : p.vertices) {
        push_bits(out.pieces, v.x);
        push_bits(out.pieces, v.y);
        push_bits(out.pieces, v.z);
      }
      for (const u32 i : p.indices)
        out.pieces.push_back(i);
      for (const u32 part : p.parts)
        out.pieces.push_back(part);
    }
  }
  for (f64 z = centre.z - 76.0; z < centre.z + 76.0; z += 1.9) {
    for (f64 x = centre.x - 76.0; x < centre.x + 76.0; x += 1.9) {
      physics::RayHit hit;
      if (!physics.cast_ray(WorldPos{x, 500.0, z}, Vec3{0.0f, -1000.0f, 0.0f}, hit)) {
        out.rays.push_back(~u64{0});
        continue;
      }
      ++out.hits;
      out.rays.push_back(std::bit_cast<u64>(hit.position.y));
      out.rays.push_back(hit.child);
      out.rays.push_back((u64{std::bit_cast<u32>(hit.normal.x)} << 32) |
                         u64{std::bit_cast<u32>(hit.normal.z)});
    }
  }
}

// The ring of radius 2.5 tiles at the origin and then two tiles east, over the many-piece slabs
// (24 a tile at four scales, a scene mesh's proxies) and the fixture's rocks (a tile-handed mesh a
// tile, at two scales): with no job system, every tile built on the tick one after another; with
// `workers`, built ahead on that many workers, the ring's tiles all handed over at once and the
// tick building or waiting for the rest — both generators' tiles side by side.
RingBytes ring_bytes(u32 workers_n) {
  renderer::SceneData scene;
  many_scene(scene);
  scene.streamed[0].generator = "collision_test_many_side";
  test::register_tile_rocks();
  renderer::StreamedPlacements rocks;
  rocks.generator = "test-tile-rocks";
  REQUIRE(parse_json("{\"reach\":5,\"n\":12,\"share\":1}", rocks.params).ok);
  rocks.where = "test.json: placements 1";
  rocks.tile_meshes = true;
  scene.streamed.push_back(rocks);
  scene.tile_meshes = true;
  physics::World physics;
  physics::WorldOptions options = physics_options();
  options.max_bodies = 4096;
  REQUIRE(physics.init(options) == physics::Status::Ok);
  jobs::JobSystemConfig pool = one_worker();
  pool.performance_workers = workers_n > 0 ? workers_n : 1;
  jobs::JobSystem workers(pool);
  SceneCollision collision;
  Config config;
  config.keep_shapes = true;
  config.prefetch_radius_tiles = 3.5f;
  config.ring_radius_tiles = 2.5f;
  config.prefetch_slots = 2 * workers_n;
  std::string error;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error, nullptr,
                                   workers_n > 0 ? &workers : nullptr),
                  error);
  world::RingParams params = ring();
  params.radius[0] = 2.5f;
  world::World world(params);
  world.add_consumer(collision.consumer());
  RingBytes out;
  const WorldPos stops[] = {WorldPos{16.0, 0.0, 16.0}, WorldPos{80.0, 0.0, 16.0}};
  for (u32 k = 0; k < 2; ++k) {
    collision.prefetch(stops[k]);
    // The first ring's builds given their time (T285), so some activation takes a worker's whatever
    // the load; the second ring's are left to race the tick, which is what side by side means.
    if (k == 0 && workers_n > 0) collision.settle_ahead();
    world.update(observer_at(stops[k]), k, true);
    held_bytes(collision, physics, stops[k], out);
  }
  out.stats = collision.stats();
  return out;
}

u32 words_differ(const Vector<u32>& a, const Vector<u32>& b) {
  u32 differ = a.size() > b.size() ? a.size() - b.size() : b.size() - a.size();
  for (u32 k = 0; k < a.size() && k < b.size(); ++k)
    differ += a[k] == b[k] ? 0u : 1u;
  return differ;
}
u32 words_differ(const Vector<u64>& a, const Vector<u64>& b) {
  u32 differ = a.size() > b.size() ? a.size() - b.size() : b.size() - a.size();
  for (u32 k = 0; k < a.size() && k < b.size(); ++k)
    differ += a[k] == b[k] ? 0u : 1u;
  return differ;
}

}  // namespace

// **A tile built beside others is the tile built alone, to the bit** (T169; scene_collision.md,
// "Ahead of a running walker"): the content build's rule, for the collision. The same two rings
// over slabs at four scales and tile-handed rocks at two, built on the tick one tile after another
// and then twice on eight workers with every generator asked side by side: every held piece, every
// proxy's triangles and every ray's answer the same, word for word.
TEST_CASE("scene_collision: a ring built side by side on eight threads is the ring built alone") {
  const RingBytes alone = ring_bytes(0);
  const RingBytes side = ring_bytes(8);
  const RingBytes again = ring_bytes(8);
  MESSAGE("two rings of " << alone.stats.tiles << " tiles held, " << alone.pieces.size()
                          << " words of pieces, " << alone.rays.size() << " words of rays ("
                          << alone.hits << " hits); on eight workers: "
                          << side.stats.prefetch_submitted << " built ahead, "
                          << side.stats.prefetched << " ready, " << side.stats.prefetch_waits
                          << " waited for, " << side.stats.prefetch_inline << " on the tick");
  CHECK(alone.stats.prefetch_submitted == 0);
  CHECK(side.stats.prefetch_submitted > 0);
  CHECK(side.stats.placements_ahead > 0);
  CHECK(alone.hits > 0);
  CHECK(alone.stats.tile_proxies > 0);
  CHECK(words_differ(alone.pieces, side.pieces) == 0);
  CHECK(words_differ(alone.pieces, again.pieces) == 0);
  CHECK(words_differ(alone.rays, side.rays) == 0);
  CHECK(words_differ(alone.rays, again.rays) == 0);
  // The proxies' counts are not compared: the builds ahead of tiles the ring has not taken hold
  // proxies of their own (docs: "The leak rule"). What the held tiles' pieces name is in `pieces`.
  CHECK(alone.stats.bodies_created == side.stats.bodies_created);
  CHECK(alone.stats.activated == side.stats.activated);
}

namespace {

// Two placement generators of the test's own, for what an entry is handed of the entries before it
// (T114; docs: "The entries before this one"). `collision_test_tread` occupies a tread — a band
// along z = 16 m from x = -40 to 72 m, 1.5 m either side of its line, handed as a shape on every
// tile it reaches, as `domain/routes` hands its treads — and stands one post at (8, 8) m. Then
// `collision_test_probe` stands a post on every point of a 2 m lattice of the world's that neither
// the exclusion nor an earlier footprint covers: the question the sward, the scatter and the litter
// each ask of a candidate (`Context::excluded_mm`, `Context::earlier`).
constexpr i64 k_tread_z_mm = 16000;
constexpr i64 k_tread_half_mm = 1500;
bool tread_tile(void*, scene_gen::TileCoord tile, const scene_gen::Context& context,
                scene_gen::Placements& out, std::string*) {
  const i64 size = scene_gen::nearest_mm(static_cast<f64>(context.tile_size));
  const i64 z0 = tile.z * size;
  if (k_tread_z_mm + k_tread_half_mm >= z0 && k_tread_z_mm - k_tread_half_mm <= z0 + size)
    out.shapes.add(
        scene_gen::Footprint::band(-40000, k_tread_z_mm, 72000, k_tread_z_mm, k_tread_half_mm));
  if (tile.x == 0 && tile.z == 0) {
    scene_gen::Placement p;
    p.mesh = 0;
    p.position = WorldPos{8.0, 0.0, 8.0};
    out.instances.push_back(p);
  }
  out.things = out.instances.size();
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_tread{.name = "collision_test_tread",
                                                    .open = &posts_open,
                                                    .close = &posts_close,
                                                    .expand = &posts_expand,
                                                    .meshes = &posts_meshes,
                                                    .tile = &tread_tile};
const scene_gen::Registrar k_tread_registrar{k_tread};

u32 g_probe_earlier = 0;  // the footprints the probe was last handed in `earlier`
bool probe_tile(void*, scene_gen::TileCoord tile, const scene_gen::Context& context,
                scene_gen::Placements& out, std::string*) {
  g_probe_earlier = static_cast<u32>(context.earlier.size());
  const i64 size = scene_gen::nearest_mm(static_cast<f64>(context.tile_size));
  for (i64 z = tile.z * size; z < (tile.z + 1) * size; z += 2000)
    for (i64 x = tile.x * size; x < (tile.x + 1) * size; x += 2000) {
      if (context.excluded_mm(x, z)) continue;
      bool covered = false;
      for (const scene_gen::Footprint& f : context.earlier)
        covered = covered || f.covers_mm(x, z);
      if (covered) continue;
      scene_gen::Placement p;
      p.mesh = 0;
      p.position = WorldPos{static_cast<f64>(x) / 1000.0, 0.0, static_cast<f64>(z) / 1000.0};
      out.instances.push_back(p);
    }
  out.things = out.instances.size();
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_probe{.name = "collision_test_probe",
                                                    .open = &posts_open,
                                                    .close = &posts_close,
                                                    .expand = &posts_expand,
                                                    .meshes = &posts_meshes,
                                                    .tile = &probe_tile};
const scene_gen::Registrar k_probe_registrar{k_probe};

}  // namespace

// **The collision's tile is the drawn tile** (T114): each streamed entry is handed the entries
// before it on the tile — their placements' discs and their shapes in `Context::earlier`, their
// shapes in the tile's exclusion — as `world::PlacementTiles::build` hands them, so a later entry
// that keeps off a tread on the drawn tile makes no body on it here. Before, `context_for` handed
// no `earlier` and `gather_placements` no shape: the probe's posts stood on the band and on the
// tread's post here, and the walker below was stopped by the first of them at x 1.38 (measured
// against the base's gather, 2026-11-11).
TEST_CASE("scene_collision: a later entry keeps off a tread's band as on the drawn tile") {
  const MeshSource meshes[] = {box_mesh(Vec3{0.3f, 0.75f, 0.3f})};
  renderer::SceneData scene;
  build_scene(meshes, {}, scene);
  for (const char* generator : {"collision_test_tread", "collision_test_probe"}) {
    renderer::StreamedPlacements entry;
    entry.generator = generator;
    entry.params = JsonValue::object();
    entry.where = std::string("test.json: ") + generator;
    entry.meshes.push_back(0);
    scene.streamed.push_back(entry);
  }
  scene.world.enabled = true;
  scene.world.tile_size = 32.0f;
  scene.dynamic = true;

  // The drawn tile (0, 0): the world's placements consumer, as a host builds it.
  world::PlacementTiles drawn;
  world::PlacementTilesConfig drawn_config;
  drawn_config.tile_size = 32.0f;
  drawn_config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(drawn.create(scene, drawn_config, &error), error);
  const world::TileConsumer drawn_consumer = drawn.consumer();
  world::TileEvent event;
  event.tile = {0, 0};
  event.to = 0;
  REQUIRE(drawn_consumer.activate(drawn_consumer.context, event));
  drawn_consumer.commit(drawn_consumer.context);
  CHECK(g_probe_earlier == 2);  // the tread's post, then its band
  using Point = std::pair<i64, i64>;
  std::vector<Point> drawn_probes;
  for (const renderer::SceneInstance& instance : drawn.tile_instances(event.tile))
    drawn_probes.push_back(
        {scene_gen::nearest_mm(instance.origin.x), scene_gen::nearest_mm(instance.origin.z)});
  // The tread's post, then 16 x 16 probes less the band's row and the post's point.
  REQUIRE(drawn_probes.size() == 1u + 16u * 16u - 16u - 1u);
  drawn_probes.erase(drawn_probes.begin());
  std::sort(drawn_probes.begin(), drawn_probes.end());

  // The collision of the same tile: the same probes, piece for piece.
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  physics::ShapeId floor_shape;
  REQUIRE(physics.create_box(Vec3{100.0f, 0.5f, 100.0f}, floor_shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = floor_shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId floor_body;
  REQUIRE(physics.create_body(floor, floor_body) == physics::Status::Ok);
  Config config;
  config.keep_shapes = true;
  SceneCollision collision;
  REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
  world::World world(ring());
  world.add_consumer(collision.consumer());
  world.update(at(16.0f, 16.0f), 0, true);
  std::vector<Point> held_probes;
  for (u32 t = 0; t < collision.held_tiles(); ++t) {
    HeldTile tile;
    REQUIRE(collision.held_tile(t, tile));
    if (tile.coord.x != 0 || tile.coord.z != 0) continue;
    for (u32 k = 0; k < tile.pieces; ++k) {
      HeldPiece piece;
      REQUIRE(collision.held_piece(t, k, piece));
      if (piece.entry != 1) continue;
      held_probes.push_back(
          {scene_gen::nearest_mm(tile.corner.x + static_cast<f64>(piece.offset.x)),
           scene_gen::nearest_mm(tile.corner.z + static_cast<f64>(piece.offset.z))});
    }
  }
  std::sort(held_probes.begin(), held_probes.end());
  CHECK(held_probes == drawn_probes);
  // Straight down on the band's line meets the floor, beside it a probe's top.
  for (const f32 x : {4.0f, 30.0f}) {
    f32 floor_top = 1.0f;
    REQUIRE(hit_below(physics, x, 16.0f, floor_top));
    CHECK(std::fabs(floor_top) < 1.0e-3f);
  }
  f32 top = 0.0f;
  REQUIRE(hit_below(physics, 4.0f, 14.0f, top));
  CHECK(top == doctest::Approx(1.5f).epsilon(1.0e-3));

  // A walker going east along the tread's line meets nothing on it.
  physics::CharacterBody walker;
  physics::CharacterConfig c;
  c.step_hz = 240;
  REQUIRE(walker.create(physics, c, place(Vec3{1.0f, 0.02f, 16.0f})) == physics::Status::Ok);
  physics::CharacterInput east;
  east.move = Vec3{1.0f, 0.0f, 0.0f};
  for (u32 k = 0; k < 10 * 240; ++k)
    REQUIRE(walker.step(east) == physics::Status::Ok);
  const Vec3 stood = local_of(walker.state().position);
  MESSAGE("walked east along the tread from x 1: stood at x " << stood.x << ", z " << stood.z);
  CHECK(stood.x > 1.0f + 10.0f * c.walk_speed - 0.5f);
  CHECK(std::fabs(stood.z - 16.0f) < 0.05f);
}
