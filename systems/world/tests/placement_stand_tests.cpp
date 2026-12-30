// The surface the placements stand on owns the description its sampler reads (W453;
// docs/subsystems/world.md, "Builds off the frame's thread"). A `renderer::TerrainSampler` keeps
// the address of the `TerrainDesc` it is made over and hands it back through `desc()`, so a stand
// whose description died with the block that made it answers from memory that is gone. Each case
// reads the description through the stand at one moment of its life: while the `restand` that made
// it is still building, after that `restand` has returned, and after the stand has moved on to the
// job that builds on it. One read a case, so a sanitizer's report names the moment.
//
// A placement generator of the test's own over the default ground, one tile, no device and no
// capability: it runs in every configuration with the world.
#include <core/jobs/job_system.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/world/placement_tiles.h>

#include <doctest/doctest.h>

#include <string>
#include <utility>

using namespace engine;
using namespace engine::world;

namespace {

constexpr f64 k_scene_s = 1000.0;  // the scene's own time
constexpr f64 k_first_s = 2000.0;  // the first surface a case moves on to
constexpr f64 k_second_s = 3000.0;

// What the generator reads when a tile is asked of it standing on a moved surface. `tiles` null, as
// it is for every case but the first: it reads nothing and writes nothing, so a job may ask it.
struct Reading {
  const PlacementTiles* tiles = nullptr;
  u32 asked = 0;
  f64 time_s = 0.0;
};
Reading& reading() {
  static Reading r;
  return r;
}

bool reader_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = &reading();
  return true;
}
void reader_close(void*) noexcept {}
bool no_expand(void*, const scene_gen::Context&, scene_gen::Placements&, std::string*) {
  return true;
}
// One placement in the middle of the tile, on the surface it is handed.
bool reader_tile(void* state, scene_gen::TileCoord t, const scene_gen::Context& context,
                 scene_gen::Placements& out, std::string*) {
  Reading& r = *static_cast<Reading*>(state);
  if (r.tiles != nullptr && context.stand.present()) {
    const renderer::TerrainSampler* stand = r.tiles->stand_sampler();
    if (stand != nullptr) {
      ++r.asked;
      r.time_s = stand->desc().time_s;
    }
  }
  const f64 size = static_cast<f64>(context.tile_size);
  scene_gen::Placement p;
  p.mesh = 0;
  p.position = WorldPos{(static_cast<f64>(t.x) + 0.5) * size, 0.0,
                        (static_cast<f64>(t.z) + 0.5) * size};
  const scene_gen::Ground& ground = context.stand.present() ? context.stand : context.ground;
  p.position.y = ground.surface(p.position);
  p.id = 1;
  out.instances.push_back(p);
  out.things += 1;
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_reader{.name = "test-stand-reader",
                                                     .open = &reader_open,
                                                     .close = &reader_close,
                                                     .expand = &no_expand,
                                                     .tile = &reader_tile};
const scene_gen::Registrar k_reader_registrar{k_reader};

// What the scene reader would leave for the consumer: a ground at `k_scene_s`, one resident mesh of
// one cluster, and the generator's entry.
renderer::SceneData stand_scene() {
  renderer::SceneData scene;
  scene.terrain.enabled = true;
  scene.terrain.time_s = k_scene_s;
  scene.parts.resize(1);
  scene.parts[0].first_cluster = 0;
  scene.parts[0].cluster_count = 1;
  renderer::StreamedPlacements entry;
  entry.generator = "test-stand-reader";
  entry.where = "placements 0";
  entry.meshes.push_back(0);
  scene.streamed.push_back(std::move(entry));
  scene.world.tile_size = 32.0f;
  scene.dynamic = true;
  scene.pair_count = 0;
  return scene;
}

TileEvent arrival() {
  TileEvent e;
  e.tile = TileCoord{0, 0};
  e.kind = TileEventKind::Activate;
  e.from = k_inactive;
  e.to = 0;
  return e;
}

// One tile held, built where it is asked for and standing on the scene's own ground.
void hold_a_tile(PlacementTiles& tiles, const renderer::SceneData& scene) {
  std::string error;
  REQUIRE_MESSAGE(tiles.create(scene, PlacementTilesConfig{}, &error), error);
  const TileConsumer consumer = tiles.consumer();
  REQUIRE(consumer.activate(consumer.context, arrival()));
  consumer.commit(consumer.context);
  REQUIRE(tiles.tile_instances(TileCoord{0, 0}).size() == 1u);
  REQUIRE(tiles.stand_time() == k_scene_s);
  REQUIRE(tiles.stand_sampler() == nullptr);  // no surface but the scene's yet
}

}  // namespace

TEST_CASE("placement stand: a generator a restand asks reads the description it stands on") {
  const renderer::SceneData scene = stand_scene();
  PlacementTiles tiles;
  hold_a_tile(tiles, scene);
  // The tile is built inside `restand`, on this thread, and the generator reads the stand there.
  reading() = Reading{.tiles = &tiles};
  const u32 built = tiles.restand(k_first_s, 1);
  const Reading got = reading();
  reading() = Reading{};
  REQUIRE_MESSAGE(built == 1u, "the held tile is built again on the moved surface");
  REQUIRE_MESSAGE(got.asked == 1u, "its generator was handed the stand");
  CHECK(got.time_s == k_first_s);
}

TEST_CASE("placement stand: the description is there after the restand that made it") {
  const renderer::SceneData scene = stand_scene();
  PlacementTiles tiles;
  hold_a_tile(tiles, scene);
  REQUIRE(tiles.restand(k_first_s, 1) == 1u);
  const renderer::TerrainSampler* stand = tiles.stand_sampler();
  REQUIRE_MESSAGE(stand != nullptr, "the tiles stand on a surface that is not the scene's");
  CHECK(stand->desc().time_s == k_first_s);
  CHECK(stand->desc().seed == scene.terrain.seed);
}

TEST_CASE("placement stand: a job in flight keeps the description of the surface it builds on") {
  const renderer::SceneData scene = stand_scene();
  // Before the tiles, which wait for their job when they go.
  jobs::JobSystem pool(jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 1, .pin_threads = false});
  PlacementTiles tiles;
  hold_a_tile(tiles, scene);
  tiles.set_build_jobs(&pool);
  tiles.begin_update(1);
  REQUIRE_MESSAGE(tiles.restand(k_first_s, 1) == 1u, "the tile is due on the first surface");
  const renderer::TerrainSampler* first = tiles.stand_sampler();
  REQUIRE(first != nullptr);
  // The commit starts the job on the first surface. **It is in flight until the consumer collects
  // it, however soon the worker is done**: `restand` with a job system collects nothing, so the
  // move below is the same every run.
  const TileConsumer consumer = tiles.consumer();
  consumer.commit(consumer.context);
  REQUIRE_MESSAGE(tiles.stats().jobs == 1u, "a job was started");
  REQUIRE(tiles.restand(k_second_s, 1) == 0u);  // the tile is the job's: none is made due
  REQUIRE_MESSAGE(tiles.stats().collected == 0u, "the job is still in flight");
  REQUIRE(tiles.stats().discarded == 0u);
  REQUIRE_MESSAGE(tiles.stand_sampler() != first, "the consumer has moved on to another surface");
  CHECK(first->desc().time_s == k_first_s);
  CHECK(tiles.stand_sampler()->desc().time_s == k_second_s);
  // And the job did build on the first: its tile still has to be stood on the second. `first` is
  // gone from here.
  tiles.settle();
  REQUIRE(tiles.stats().collected == 1u);
  CHECK(tiles.restand(k_second_s, 1) == 1u);
}
