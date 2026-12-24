// A large placement kept by its size (W84; scatter.md, "A large placement is kept by its size"):
// the inequality on the load's table of ring forms; a layer told nothing places in every ring what
// its kinds' `far` alone placed; told the least scales a ring still sees, a far tile is the near
// tile's placements at or over them, in their order; and through the renderer's reader and the
// world's placements consumer, a boulder field whose far ring held nothing holds its large ones,
// which stand where the near ring stood them. No device.
#include <core/math/world.h>
#include <core/schema/json_reflect.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/ring_forms.h>
#include <systems/renderer/scene.h>
#include <systems/scatter/scatter.h>
#include <systems/world/placement_tiles.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <limits>
#include <span>
#include <string>

using namespace engine;
using namespace engine::scatter;

namespace {

constexpr f32 k_never = std::numeric_limits<f32>::infinity();

f64 rise(const void*, i64 x_mm, i64 z_mm) noexcept {
  return 0.02 * static_cast<f64>(x_mm) / 1000.0 - 0.01 * static_cast<f64>(z_mm) / 1000.0;
}

scene_gen::Ground rising() {
  scene_gen::Ground g;
  g.surface_fn = &rise;
  return g;
}

// Boulders to 200 m at half to twice their size, and scrub to 100 m, under a cap.
Layer two_kinds() {
  Layer layer;
  layer.name = "keep";
  layer.seed = 84;
  layer.region.kind = RegionKind::Scene;
  layer.density.per_m2 = 0.06;
  layer.meshes = "rocks";  // in the scratch directory
  Kind boulder;
  boulder.name = "boulder";
  boulder.rock = Rock{};
  boulder.spacing = 4.0f;
  boulder.scale_min = 0.5f;
  boulder.scale_max = 2.0f;
  boulder.far = 200.0f;
  Kind scrub;
  scrub.name = "scrub";
  scrub.rock = Rock{};
  scrub.spacing = 2.0f;
  scrub.clearance = 1.0f;
  scrub.far = 100.0f;
  layer.kinds.push_back(boulder);
  layer.kinds.push_back(scrub);
  layer.budget.per_tile = 40;
  return layer;
}

// Rings of 1.5, 8, 24 and 64 tiles of 32 m: their nearest tiles 0, 48, 256 and 768 m out.
scene::WorldRings four_rings() {
  scene::WorldRings world;
  world.tile_size = 32.0f;
  for (const f32 radius : {1.5f, 8.0f, 24.0f, 64.0f}) {
    scene::WorldRing ring;
    ring.radius = radius;
    world.rings.push_back(ring);
  }
  return world;
}

// The layer opened through the registry, as a host opens it, and closed with the case.
struct Opened {
  const scene_gen::PlacementGeneratorDesc* desc = nullptr;
  void* state = nullptr;
  ~Opened() {
    if (state != nullptr) desc->close(state);
  }
};

bool same(const scene_gen::Placement& a, const scene_gen::Placement& b) {
  return a.position == b.position && a.rotation == b.rotation && a.scale.x == b.scale.x &&
         a.mesh == b.mesh && a.tag == b.tag;
}

world::TileEvent event(world::TileEventKind kind, u8 from, u8 to) {
  world::TileEvent e;
  e.tile = world::TileCoord{0, 0};
  e.kind = kind;
  e.from = from;
  e.to = to;
  return e;
}

}  // namespace

TEST_CASE("scatter keep: the least scale kept is the ring's pixel inequality, and is drawn") {
  using namespace engine::renderer;
  const f32 floors[4] = {0.0f, 10.0f, 100.0f, 1000.0f};
  // A 1 m mesh (scene mesh 1) at a projection of 1000: 1 px at a kilometre at scale 1.
  const RingCut cuts[4] = {{1, 100}, {2, 20}, {3, 4}, {3, 4}};
  RingFormRules rules;
  rules.proj_scale = 1000.0f;
  RingFormTable table;
  table.rings = 4;
  for (u32 r = 0; r < 4; ++r)
    table.floor_m[r] = floors[r];
  table.meshes.resize(4);
  table.meshes[1] = choose_ring_forms(1, 100, 1.0f, floors, cuts, {}, rules);
  REQUIRE(table.meshes[1].active);
  CHECK(least_kept_scale(table, 1, 1, 8.0f) == doctest::Approx(0.08f));
  CHECK(least_kept_scale(table, 1, 2, 8.0f) == doctest::Approx(0.8f));
  CHECK(least_kept_scale(table, 1, 3, 8.0f) == doctest::Approx(8.0f));
  // Asked for less than a ring draws, it answers the ring's own bound, so nothing kept is unseen.
  for (const f32 px : {0.25f, 1.0f, 4.0f}) {
    for (u32 r = 1; r < 4; ++r) {
      const f32 least = least_kept_scale(table, 1, r, px);
      CHECK(least >= table.meshes[1].ring[r].none_below_scale);
      CHECK(pick_ring_form(table, 1, r, Vec3{least, least, least}) != k_no_ring_form);
    }
  }
  CHECK(least_kept_scale(table, 1, 3, 0.25f) == table.meshes[1].ring[3].none_below_scale);
  // A ring past the table's is its last. Ring 0, a mesh with no forms, one past the table, no
  // pixels and no table keep nothing.
  CHECK(least_kept_scale(table, 1, 6, 8.0f) == least_kept_scale(table, 1, 3, 8.0f));
  CHECK(least_kept_scale(table, 1, 0, 8.0f) == k_never);
  CHECK(least_kept_scale(table, 0, 2, 8.0f) == k_never);
  CHECK(least_kept_scale(table, 40, 2, 8.0f) == k_never);
  CHECK(least_kept_scale(table, 1, 2, 0.0f) == k_never);
  CHECK(least_kept_scale(RingFormTable{}, 1, 2, 8.0f) == k_never);
}

TEST_CASE("scatter keep: told nothing, every ring's tile is the kinds its distance places") {
  const test::TempDir tmp("scatter_keep_off");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.path();
  const Layer layer = two_kinds();
  const scene::WorldRings world = four_rings();
  scene_gen::Context context;
  context.world_seed = 7;
  context.dir = dir;
  context.where = "scene.json: placements 0";
  context.ground = rising();
  context.world = &world;
  Opened opened;
  opened.desc = scene_gen::GeneratorRegistry::global().find_placement(k_placement_generator);
  REQUIRE(opened.desc != nullptr);
  std::string error;
  REQUIRE_MESSAGE(opened.desc->open(schema::to_json(layer), context, &opened.state, &error), error);
  Placer placer;
  REQUIRE_MESSAGE(placer.open(layer, dir, 7, &error), error);
  // Both kinds within 100 m, neither past 200: the masks and the tiers before W84.
  const u32 masks[4] = {3u, 3u, 0u, 0u};
  const u8 tiers[4] = {0, 0, 2, 2};
  // A host that says no scale is seen says what one that says nothing does.
  const f32 none[2] = {k_never, k_never};
  u32 placed = 0;
  for (u8 ring = 0; ring < 4; ++ring) {
    context.ring = ring;
    context.kept_scale = {};
    CHECK(placer.ring_kind_mask(context) == masks[ring]);
    CHECK(placer.ring_kinds(context).whole == masks[ring]);
    CHECK(placer.ring_kinds(context).some == 0u);
    CHECK(opened.desc->representation(opened.state, context) == tiers[ring]);
    for (i32 x = -2; x < 2; ++x) {
      const scene_gen::TileCoord at{x, 1};
      Vector<Point> want;
      placer.place_tile(at, rising(), masks[ring], want);
      context.kept_scale = {};
      scene_gen::Placements bare;
      REQUIRE(opened.desc->tile(opened.state, at, context, bare, &error));
      context.kept_scale = none;
      scene_gen::Placements never;
      REQUIRE(opened.desc->tile(opened.state, at, context, never, &error));
      REQUIRE(bare.instances.size() == want.size());
      REQUIRE(never.instances.size() == want.size());
      CHECK(bare.kind == tiers[ring]);
      CHECK(never.kind == tiers[ring]);
      for (u32 i = 0; i < want.size(); ++i) {
        CHECK(bare.instances[i].position == position(want[i]));
        CHECK(bare.instances[i].rotation == want[i].rotation);
        CHECK(bare.instances[i].scale.x == want[i].scale);
        CHECK(bare.instances[i].mesh == want[i].kind);
        CHECK(same(never.instances[i], bare.instances[i]));
      }
      placed += want.size();
    }
  }
  CHECK(placed > 0u);
}

TEST_CASE("scatter keep: a far tile is the near tile's placements the ring still sees") {
  const test::TempDir tmp("scatter_keep_on");
  REQUIRE(tmp.ok());
  const std::string dir = tmp.path();
  const scene::WorldRings world = four_rings();
  scene_gen::Context context;
  context.world_seed = 7;
  context.dir = dir;
  context.where = "scene.json: placements 0";
  context.ground = rising();
  context.world = &world;
  Opened opened;
  opened.desc = scene_gen::GeneratorRegistry::global().find_placement(k_placement_generator);
  REQUIRE(opened.desc != nullptr);
  std::string error;
  REQUIRE_MESSAGE(opened.desc->open(schema::to_json(two_kinds()), context, &opened.state, &error),
                  error);
  // The tile in `ring`, told the ring keeps boulders from `boulders` up and scrub from `scrub`.
  const auto tile = [&](i32 x, u8 ring, f32 boulders, f32 scrub, scene_gen::Placements& out) {
    const f32 kept[2] = {boulders, scrub};
    context.ring = ring;
    context.kept_scale = kept;
    const bool ok = opened.desc->tile(opened.state, scene_gen::TileCoord{x, 1}, context, out,
                                      &error);
    context.kept_scale = {};
    return ok;
  };
  const auto tier = [&](u8 ring, f32 boulders, f32 scrub) {
    const f32 kept[2] = {boulders, scrub};
    context.ring = ring;
    context.kept_scale = kept;
    const u8 answer = opened.desc->representation(opened.state, context);
    context.kept_scale = {};
    return answer;
  };
  u32 large = 0;
  u32 small = 0;
  for (i32 x = -2; x < 2; ++x) {
    scene_gen::Placements near;
    REQUIRE(tile(x, 0, k_never, k_never, near));
    // Ring 2 sees boulders of 1.2 and up, ring 3 of 1.6 and up: the near tile's, in its order, so
    // the farther ring's are the nearer's and none is added.
    for (const u8 ring : {u8{2}, u8{3}}) {
      const f32 least = ring == 2 ? 1.2f : 1.6f;
      scene_gen::Placements far;
      REQUIRE(tile(x, ring, least, k_never, far));
      u32 at = 0;
      for (const scene_gen::Placement& p : near.instances) {
        if (p.mesh != 0 || p.scale.x < least) {
          small += p.mesh == 0 ? 1u : 0u;
          continue;
        }
        REQUIRE(at < far.instances.size());
        CHECK(same(far.instances[at++], p));
        ++large;
      }
      CHECK(at == far.instances.size());
    }
    // Every boulder seen: the kind whole, all of the near tile's, the same tile in both rings.
    u32 boulders = 0;
    for (const scene_gen::Placement& p : near.instances)
      boulders += p.mesh == 0 ? 1u : 0u;
    scene_gen::Placements two;
    scene_gen::Placements three;
    REQUIRE(tile(x, 2, 0.4f, k_never, two));
    REQUIRE(tile(x, 3, 0.45f, k_never, three));
    REQUIRE(two.instances.size() == boulders);
    REQUIRE(three.instances.size() == boulders);
    for (u32 i = 0; i < two.instances.size(); ++i)
      CHECK(same(two.instances[i], three.instances[i]));
    // None large enough: the tile a ring past every `far` has always been.
    scene_gen::Placements nothing;
    REQUIRE(tile(x, 3, 2.5f, k_never, nothing));
    CHECK(nothing.instances.empty());
  }
  CHECK(large > 0u);
  CHECK(small > 0u);
  // A ring change is a build only where the tile's placements differ.
  CHECK(tier(0, 1.2f, k_never) == 0u);
  CHECK(tier(2, 1.2f, k_never) != tier(3, 1.6f, k_never));
  CHECK(tier(2, 1.2f, k_never) > k_max_kinds);
  CHECK(tier(2, 0.4f, k_never) == 1u);
  CHECK(tier(3, 0.45f, k_never) == 1u);
  CHECK(tier(3, 2.5f, k_never) == 2u);
}

TEST_CASE("scatter keep: a streamed boulder field keeps its large ones in a far ring") {
  // Off is the default, in the config and in the tunable it is written from.
  world::PlacementTilesConfig config;
  CHECK(config.keep_px == 0.0f);
  world::admission_tunables(config);
  CHECK(config.keep_px == 0.0f);

  const test::TempDir tmp("scatter_keep_world");
  REQUIRE(tmp.ok());
  const std::string text =
      R"({"format":"engine.scene.v1","name":"keep",)"
      R"("terrain":{"size":33,"extent":128,"seed":3,"dune_height":0.0},)"
      R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":8},{"radius":24},)"
      R"({"radius":64}]},)"
      R"("placements":[{"generator":"scatter","params":{"name":"field","seed":84,"tile_size":32,)"
      R"("region":{"kind":"Scene"},"density":{"per_m2":0.04},"meshes":"rocks","kinds":[)"
      R"({"name":"boulder","spacing":3,"scale_min":0.5,"scale_max":2,"far":60,)"
      R"("rock":{"seed":3,"size_x":1.2,"size_y":0.8,"size_z":1.0,"detail":1}}]}}]})";
  const std::string path = (tmp.native() / "scene.json").generic_string();
  REQUIRE(io::write_file(path, text) == io::Status::Ok);
  renderer::SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(renderer::read_scene_file(path, desc, error), error);
  desc.ddc = (tmp.native() / "ddc").generic_string();
  renderer::SceneData scene;
  REQUIRE_MESSAGE(renderer::load_scene(desc, scene, error), error);
  REQUIRE(scene.streamed.size() == 1u);
  const u32 rock = scene.streamed[0].meshes[0];
  REQUIRE(scene.ring_forms.rings == 4u);
  REQUIRE(rock < scene.ring_forms.meshes.size());
  REQUIRE(scene.ring_forms.meshes[rock].active);
  config.tile_size = 32.0f;
  config.ring_count = 4;

  // Off, ring 2 (its nearest tile 256 m out, the kind's `far` 60) holds none of them.
  {
    world::PlacementTiles tiles;
    REQUIRE_MESSAGE(tiles.create(scene, config, &error), error);
    const world::TileConsumer consumer = tiles.consumer();
    REQUIRE(consumer.activate(consumer.context,
                              event(world::TileEventKind::Activate, world::k_inactive, 2)));
    consumer.commit(consumer.context);
    CHECK(tiles.tile_instances(world::TileCoord{0, 0}).empty());
  }

  // On, at the pixels a boulder of 1.2 is across at that ring's floor.
  config.keep_px = scene.ring_forms.meshes[rock].px_m * 1.2f / scene.ring_forms.floor_m[2];
  REQUIRE(config.keep_px > 1.0f);
  const f32 least = renderer::least_kept_scale(scene.ring_forms, rock, 2, config.keep_px);
  CHECK(least == doctest::Approx(1.2f));
  world::PlacementTiles tiles;
  REQUIRE_MESSAGE(tiles.create(scene, config, &error), error);
  const world::TileConsumer consumer = tiles.consumer();
  REQUIRE(consumer.activate(consumer.context,
                            event(world::TileEventKind::Activate, world::k_inactive, 0)));
  consumer.commit(consumer.context);
  Vector<renderer::SceneInstance> near;
  const std::span<const renderer::SceneInstance> drawn =
      tiles.tile_instances(world::TileCoord{0, 0});
  near.assign(drawn.begin(), drawn.end());
  REQUIRE(!near.empty());

  // Outward: the large ones, where they stood, each a form of the same rock; one scaled past what
  // a ring's cut serves (`renderer.forms.cut_scale`, 1.5) is the rock itself.
  u32 whole = 0;
  REQUIRE(consumer.change_ring(consumer.context, event(world::TileEventKind::ChangeRing, 0, 2)));
  consumer.commit(consumer.context);
  const std::span<const renderer::SceneInstance> far = tiles.tile_instances(world::TileCoord{0, 0});
  u32 at = 0;
  for (const renderer::SceneInstance& s : near) {
    if (s.transform.scale.x < least) continue;
    REQUIRE(at < far.size());
    CHECK(far[at].origin == s.origin);
    CHECK(far[at].transform == s.transform);
    CHECK(scene.form_source[far[at].mesh] == rock);
    if (s.transform.scale.x > 1.5f) {
      CHECK(far[at].mesh == rock);
      ++whole;
    }
    ++at;
  }
  CHECK(at == far.size());
  CHECK(at > 0u);
  CHECK(at < near.size());
  CHECK(whole > 0u);
  MESSAGE(near.size() << " boulders on the near tile, " << at << " of them in ring 2, " << whole
                      << " as the whole mesh");

  // And back: the near tile again, instance for instance.
  REQUIRE(consumer.change_ring(consumer.context, event(world::TileEventKind::ChangeRing, 2, 0)));
  consumer.commit(consumer.context);
  const std::span<const renderer::SceneInstance> back =
      tiles.tile_instances(world::TileCoord{0, 0});
  REQUIRE(back.size() == near.size());
  for (u32 i = 0; i < back.size(); ++i) {
    CHECK(back[i].origin == near[i].origin);
    CHECK(back[i].transform == near[i].transform);
    CHECK(back[i].mesh == near[i].mesh);
  }
}
