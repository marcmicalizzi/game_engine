// A tile's meshes in the collision (docs/subsystems/scene_collision.md, "A tile's meshes"; roadmap
// R145): a placement generator whose tile hands its own mesh — the fixture's rock a tile
// (tests/support/tile_mesh_fixture.h) — gets a proxy keyed by the mesh's identity, built from the
// recipe with no device and no GPU scene, resident while a held tile or a build ahead names it.

#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <domain/physics/character.h>
#include <domain/physics/physics.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/scene_collision/scene_collision.h>
#include <systems/world/world.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::scene_collision;

namespace {

WorldPos place(Vec3 local) { return absolute(WorldPos::origin(), local); }
Vec3 local_of(WorldPos p) { return relative(p, WorldPos::origin()); }

world::RingParams ring() {
  world::RingParams p;
  p.tile_size = 32.0f;
  p.ring_count = 1;
  for (f32& r : p.radius)
    r = 0.0f;
  p.radius[0] = 1.5f;
  return p;
}

sim::ObserverSet at(f64 x, f64 z) {
  sim::ObserverSet set;
  set.add(WorldPos{x, 0.0, z}, 1.0f);
  return set;
}

physics::WorldOptions physics_options() {
  physics::WorldOptions o;
  o.max_bodies = 1024;
  o.max_body_pairs = 4096;
  o.max_contact_constraints = 4096;
  return o;
}

bool hit_below(const physics::World& world, f32 x, f32 z, f32& y) {
  physics::RayHit hit;
  if (!world.cast_ray(place(Vec3{x, 500.0f, z}), Vec3{0.0f, -1000.0f, 0.0f}, hit)) return false;
  y = local_of(hit.position).y;
  return true;
}

// A streamed scene with no mesh of its own and one entry of the fixture's rocks: every tile within
// `reach` of the origin hands its rock, two placements of it (one at scale 1 at (0.3, 0.35) of the
// tile, one at 0.75 turned a quarter at (0.7, 0.65)). `ddc` empty builds every mesh in memory.
void rocks_scene(i32 reach, i32 share, const std::string& ddc, renderer::SceneData& scene) {
  test::register_tile_rocks();
  renderer::StreamedPlacements entry;
  entry.generator = "test-tile-rocks";
  const std::string params =
      "{\"reach\":" + std::to_string(reach) + ",\"n\":12,\"share\":" + std::to_string(share) + "}";
  REQUIRE(parse_json(params, entry.params).ok);
  entry.where = "test.json: placements 0";
  entry.tile_meshes = true;
  scene.streamed.push_back(entry);
  scene.tile_meshes = true;
  scene.mesh_options.ddc = ddc;
  scene.mesh_options.cache = !ddc.empty();
  scene.terrain_mesh = ~0u;
  scene.world.enabled = true;
  scene.dynamic = true;
}

// A flat floor at y = 0 for a walker (the scene has no ground provider).
void add_floor(physics::World& physics) {
  physics::ShapeId shape;
  REQUIRE(physics.create_box(Vec3{200.0f, 0.5f, 200.0f}, shape) == physics::Status::Ok);
  physics::BodyDesc floor;
  floor.shape = shape;
  floor.transform.position = place(Vec3{0.0f, -0.5f, 0.0f});
  floor.motion = physics::MotionType::Static;
  floor.layer = physics::Layer::Static;
  physics::BodyId body;
  REQUIRE(physics.create_body(floor, body) == physics::Status::Ok);
}

}  // namespace

TEST_CASE("scene_collision: a tile's own mesh has a proxy, stood on and walked into") {
  renderer::SceneData scene;
  rocks_scene(2, 1, std::string(), scene);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  add_floor(physics);
  const u32 builds_before = test::tile_rock_builds().load();
  {
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    CHECK(collision.streamed());
    // Nothing is built when the consumer is made: a region nobody is near costs its entry.
    CHECK(test::tile_rock_builds().load() == builds_before);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    world.update(at(16.0, 16.0), 0, true);
    // The 3 x 3 tiles round (0, 0): a rock each, two placements of it at two scales.
    const Stats& s = collision.stats();
    CHECK(s.tiles == 9);
    CHECK(s.placements == 18);
    CHECK(s.bodies == 9);
    CHECK(s.tile_proxies == 18);
    CHECK(s.proxies == 18);
    CHECK(s.proxy_triangles > 0);
    CHECK(s.proxy_bytes > 0);
    // One build a rock, though each is cut at two scales.
    CHECK(test::tile_rock_builds().load() == builds_before + 9);
    MESSAGE("nine tiles' rocks: " << s.tile_proxies << " proxies of " << s.proxy_triangles
                                  << " triangles, " << s.proxy_bytes << " bytes; compounds "
                                  << s.compound_bytes << " bytes");

    // The rock of tile (0, 0) at scale 1 stands at (9.6, 11.2): a dome 6 m across, at least a
    // metre high at its middle and down to the floor at its edge.
    f32 top = 0.0f;
    REQUIRE(hit_below(physics, 9.6f, 11.2f, top));
    CHECK(top > 0.95f);
    CHECK(top < 3.0f);
    REQUIRE(hit_below(physics, 16.0f, 2.0f, top));  // between rocks: the floor
    CHECK(top == doctest::Approx(0.0f).epsilon(1.0e-3));

    // A walker dropped onto the dome comes to rest on it, above the floor.
    physics::CharacterBody stander;
    physics::CharacterConfig c;
    c.step_hz = 240;
    REQUIRE(stander.create(physics, c, place(Vec3{9.6f, 4.0f, 11.2f})) == physics::Status::Ok);
    for (u32 k = 0; k < 2 * 240; ++k)
      REQUIRE(stander.step(physics::CharacterInput{}) == physics::Status::Ok);
    const Vec3 stood = local_of(stander.state().position);
    MESSAGE("dropped onto the rock at (9.6, 11.2): came to rest at y " << stood.y);
    CHECK(stood.y > 0.9f);

    // And one walking east along the floor into the dome is stopped at its edge (the rock's side
    // reaches the floor at x = 6.6): it does not walk through the rock.
    physics::CharacterBody walker;
    REQUIRE(walker.create(physics, c, place(Vec3{4.0f, 0.02f, 11.2f})) == physics::Status::Ok);
    physics::CharacterInput east;
    east.move = Vec3{1.0f, 0.0f, 0.0f};
    f32 highest = 0.0f;
    for (u32 k = 0; k < 4 * 240; ++k) {
      REQUIRE(walker.step(east) == physics::Status::Ok);
      highest = std::max(highest, local_of(walker.state().position).y);
    }
    const Vec3 walked = local_of(walker.state().position);
    MESSAGE("walked east at the rock from x 4: at x " << walked.x << ", highest y " << highest);
    CHECK(walked.x < 8.0f);  // four seconds of walking would have carried it past x = 9.6
    CHECK(highest < 1.0f);

    // Away: the tiles go, and every proxy of theirs with them (residency by the collision's tiles).
    world.update(at(3216.0, 16.0), 1, true);
    CHECK(collision.stats().tiles == 9);
    CHECK(collision.stats().placements == 0);
    CHECK(collision.stats().tile_proxies == 0);
    CHECK(collision.stats().proxy_triangles == 0);
    CHECK(collision.stats().proxy_bytes == 0);
    // Back: built again (no cache here, so each is a build).
    world.update(at(16.0, 16.0), 2, true);
    CHECK(collision.stats().tile_proxies == 18);
    CHECK(test::tile_rock_builds().load() == builds_before + 18);
  }
  // The floor's box is the only shape left in the table; nothing built is alive.
  CHECK(physics.built_shape_count() == 0);
  CHECK(physics.shape_count() == 1);
}

TEST_CASE("scene_collision: tiles handing one recipe share one proxy, read from the cache") {
  test::TempDir scratch("collision-tile-meshes");
  const std::string ddc = scratch.file("ddc");
  renderer::SceneData scene;
  rocks_scene(3, 2, ddc, scene);  // each 2 x 2 group of tiles names one rock
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  const u32 builds_before = test::tile_rock_builds().load();
  {
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    world.update(at(16.0, 16.0), 0, true);
    // Tiles -1..1 squared fall in four groups: (-1, -1), (-1, 0), (0, -1), (0, 0).
    CHECK(collision.stats().placements == 18);
    CHECK(collision.stats().tile_proxies == 8);  // four rocks at two scales
    CHECK(test::tile_rock_builds().load() == builds_before + 4);
    // One tile east: column x = 2 comes in (group 1, a new rock), column -1 goes — and with it the
    // last tiles of the x = -1 groups, whose proxies go.
    world.update(at(48.0, 16.0), 1, true);
    CHECK(collision.stats().placements == 18);
    CHECK(collision.stats().tile_proxies == 8);
    CHECK(test::tile_rock_builds().load() == builds_before + 6);
    // Back west: the x = -1 groups' rocks again, out of the cache this time — a read, not a build.
    world.update(at(16.0, 16.0), 2, true);
    CHECK(collision.stats().tile_proxies == 8);
    CHECK(test::tile_rock_builds().load() == builds_before + 6);
  }
  CHECK(physics.built_shape_count() == 0);
  CHECK(physics.shape_count() == 0);
}

// **A kept copy cuts the proxy a fresh read gives** (T166; scene_collision.md, "Ahead of a running
// walker"). The same walk east and back over tiles whose rocks are handed at two scales, once
// reading each tile's meshes for every gather (as before T166) and once from the copies kept
// between gathers: the same proxies, triangle for triangle and byte for byte, and the same rays'
// answers to the bit over a grid of the held tiles — with fewer reads.
TEST_CASE("scene_collision: a tile's mesh cut from a kept copy is the proxy a fresh read gives") {
  test::TempDir scratch("collision-mesh-copies");
  const std::string ddc = scratch.file("ddc");
  struct Run {
    Vector<u32> hits;  // the bits of each ray's height, or ~0 for a miss
    u32 tile_proxies = 0;
    u32 triangles = 0;
    u64 bytes = 0;
    u64 copy_hits = 0;
    u64 copy_reads = 0;
  };
  const auto walk = [&](u64 copy_bytes) {
    renderer::SceneData scene;
    rocks_scene(3, 1, ddc, scene);
    physics::World physics;
    REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
    Run out;
    SceneCollision collision;
    Config config;
    config.mesh_copy_bytes = copy_bytes;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, config, &error), error);
    world::World world(ring());
    world.add_consumer(collision.consumer());
    const f64 xs[] = {16.0, 48.0, 80.0, 48.0, 16.0};
    for (u32 k = 0; k < 5; ++k) {
      world.update(at(xs[k], 16.0), k, true);
      for (f32 z = -12.0f; z < 44.0f; z += 1.75f)
        for (f32 x = static_cast<f32>(xs[k]) - 28.0f; x < static_cast<f32>(xs[k]) + 28.0f;
             x += 1.75f) {
          f32 y = 0.0f;
          out.hits.push_back(hit_below(physics, x, z, y) ? std::bit_cast<u32>(y) : ~0u);
        }
    }
    const Stats& s = collision.stats();
    out.tile_proxies = s.tile_proxies;
    out.triangles = s.proxy_triangles;
    out.bytes = s.proxy_bytes;
    out.copy_hits = s.mesh_copy_hits;
    out.copy_reads = s.mesh_copy_reads;
    return out;
  };
  const Run read = walk(0);
  const Run kept = walk(u64{64} << 20);
  MESSAGE("read each time: " << read.tile_proxies << " proxies of " << read.triangles
                             << " triangles, " << read.bytes
                             << " bytes; kept copies: " << kept.copy_reads << " reads, "
                             << kept.copy_hits << " cut from a copy");
  REQUIRE(read.hits.size() == kept.hits.size());
  u32 differ = 0;
  u32 hit = 0;
  for (u32 k = 0; k < read.hits.size(); ++k) {
    differ += read.hits[k] == kept.hits[k] ? 0u : 1u;
    hit += read.hits[k] != ~0u && read.hits[k] != std::bit_cast<u32>(0.0f) ? 1u : 0u;
  }
  CHECK(hit > 0);  // the grid met rocks, not only the floor
  CHECK(differ == 0);
  CHECK(read.tile_proxies == kept.tile_proxies);
  CHECK(read.triangles == kept.triangles);
  CHECK(read.bytes == kept.bytes);
  CHECK(read.copy_reads == 0);
  CHECK(kept.copy_hits > 0);
}

TEST_CASE("scene_collision: a tile's mesh built ahead and never activated leaks no proxy") {
  renderer::SceneData scene;
  rocks_scene(6, 1, std::string(), scene);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  jobs::JobSystemConfig one;
  one.performance_workers = 1;
  one.efficiency_workers = 1;
  jobs::JobSystem workers(one);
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
    // Every build ahead makes its tile's compound and two proxies: every job returned (T285).
    collision.settle_ahead();
    REQUIRE(physics.built_shape_count() == submitted * 3);
    world.update(at(16.0, 16.0), 0, true);
    CHECK(collision.stats().tiles == 9);
    CHECK(collision.stats().placements_ahead == 9);
    CHECK(collision.stats().placements == 18);
    CHECK(collision.stats().tile_proxies == submitted * 2);  // the held tiles' and the builds'
    // Away: the builds left behind are let go and their proxies with them; then the tiles.
    const WorldPos away{3216.0, 0.0, 16.0};
    collision.prefetch(away);
    // The builds handed over out here run out (T285: where this case slept 50 ms, which is the
    // scheduler's), and the next call, a tick's, frees what was let go.
    collision.settle_ahead();
    collision.prefetch(away);
    world.update(at(3216.0, 16.0), 1, true);
    CHECK(collision.stats().tile_proxies == 0);
    CHECK(physics.built_shape_count() == 0);
    CHECK(physics.shape_count() == 0);
  }
  CHECK(physics.built_shape_count() == 0);
}

namespace {
// A placement generator that keeps the root each open is handed (T119), and whether the load keeps
// derived data (W459): what the collision's open of a streamed entry gives it.
std::string g_opened_root;
bool g_opened_keep = true;
bool probe_open(const JsonValue&, const scene_gen::Context& c, void** state, std::string*) {
  g_opened_root = std::string(c.ddc);
  g_opened_keep = c.keep;
  *state = nullptr;
  return true;
}
void probe_close(void*) noexcept {}
bool probe_expand(void*, const scene_gen::Context&, scene_gen::Placements&, std::string*) {
  return true;
}
bool probe_tile(void*, scene_gen::TileCoord, const scene_gen::Context&, scene_gen::Placements&,
                std::string*) {
  return true;
}
bool probe_occupies(const void*, scene_gen::TileCoord) noexcept { return false; }
u8 probe_representation(const void*, const scene_gen::Context&) noexcept { return 0; }
constexpr scene_gen::PlacementGeneratorDesc k_root_probe{.name = "test-root-probe",
                                                         .open = &probe_open,
                                                         .close = &probe_close,
                                                         .expand = &probe_expand,
                                                         .tile = &probe_tile,
                                                         .occupies = &probe_occupies,
                                                         .representation = &probe_representation};
const scene_gen::Registrar k_root_probe_registrar{k_root_probe};
}  // namespace

// **The collision opens a streamed entry with the whole read's root** (T119; scene_gen.md, "The
// derived-data root"): the root the reader opened it with (`StreamedPlacements::ddc`), never an
// empty one a generator would fill from the scene's directory or the working directory. And it is
// told whether that read kept derived data (`StreamedPlacements::keep`; W459).
TEST_CASE("scene_collision: a streamed entry is opened under the whole read's root") {
  renderer::SceneData scene;
  renderer::StreamedPlacements entry;
  entry.generator = "test-root-probe";
  entry.where = "test.json: placements 0";
  entry.ddc = "D:/somewhere/the-host/ddc";
  scene.streamed.push_back(entry);
  physics::World physics;
  REQUIRE(physics.init(physics_options()) == physics::Status::Ok);
  g_opened_root.clear();
  {
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    CHECK(g_opened_root == "D:/somewhere/the-host/ddc");
    CHECK(g_opened_keep);
  }
  scene.streamed[0].keep = false;
  {
    SceneCollision collision;
    std::string error;
    REQUIRE_MESSAGE(collision.create(physics, scene, nullptr, Config{}, &error), error);
    CHECK_FALSE(g_opened_keep);
  }
  physics.shutdown();
}
