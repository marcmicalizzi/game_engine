// A tile's meshes: residency by reference (docs/subsystems/world.md, "A tile's meshes: residency by
// reference"; scene_gen.md, "A tile's meshes"; roadmap R142), with the fixture generators of
// tests/support/tile_mesh_fixture.h — a placement generator whose tile hands its own rock — and a
// sink that records what a renderer would be told, in order, and checks the one rule a renderer
// relies on: no tail names a mesh that is not admitted.
//
// What the cases hold: nothing is built when the scene is opened, a tile's mesh is built and
// admitted when its tile is first held, kept while any tile held names it, and retired after the
// last — after the linger, or at once with none — with the room's bytes counted at each step; two
// tiles that hand one recipe share one mesh; the room's refusal withholds the farthest tiles and
// keeps every tile drawn nearer than every tile withheld as the observer moves; two walks to one
// place hold the same tail; and with builds on a job system and a budgeted update, a tile waits
// for its mesh and no frame is handed an instance of a mesh that is not there.
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/memory/memory.h>
#include <core/profiling/startup_trace.h>
#include <systems/renderer/scene.h>
#include <systems/world/placement_tiles.h>
#include <systems/world/scene_consumers.h>
#include <systems/world/world.h>
#include <systems/world/world_log.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <tile_mesh_fixture.h>

using namespace engine;
using namespace engine::world;

namespace {

constexpr u32 k_first_mesh = 7;  // where a renderer would say its mesh slots start
constexpr u64 k_cluster_bytes = 3000;

// What a renderer would be told, as it was told: the meshes admitted now (each with the path it
// was built from and its clusters), every event in order, and the tails checked against them.
struct Recorder {
  struct Held {
    u32 mesh = 0;
    std::string path;
    u32 clusters = 0;
  };
  Vector<Held> held;
  std::string log;
  u32 admissions = 0;
  u32 retirements = 0;
  u32 violations = 0;  // a tail instance of a mesh not admitted
  u32 clusters = 0;
  u32 room = ~0u;  // clusters the room holds
  u32 most = ~0u;  // meshes the room holds, for a test that counts in rocks
  // The most one mesh may have, as the renderer's room holds each mesh to `max_clusters` and to a
  // run of its own (R218): a sum of reservations handed over as one mesh's count is refused here as
  // it was there. And the largest count the room was asked about as one mesh.
  u32 per_mesh = ~0u;
  u32 asked_most = 0;
  Vector<renderer::SceneInstance> tail;
  // R402: a sink that holds every mesh for its pipelines while `hold` is set, as the renderer's
  // queue does (`SceneRenderer::mesh_held`); `held_asks` counts the table's questions.
  bool hold = false;
  u32 held_asks = 0;
  Vector<u32> refused_held;  // meshes `admit` refused while `hold` was set
  u32 held_refusals = 0;     // admissions refused for a hold

  const Held* find(u32 mesh) const {
    for (const Held& h : held)
      if (h.mesh == mesh) return &h;
    return nullptr;
  }
  // The mesh and what nearer meshes being built again reserve, against the clusters it holds.
  static bool fits(void* context, u32 mesh_clusters, u32, u64 reserved, u64) {
    auto* self = static_cast<Recorder*>(context);
    self->asked_most = std::max(self->asked_most, mesh_clusters);
    return mesh_clusters <= self->per_mesh &&
           u64{self->clusters} + reserved + mesh_clusters <= self->room &&
           self->held.size() < self->most;
  }
  static bool admit(void* context, u32 mesh, const renderer::PlacementMeshData& data,
                    std::string* error) {
    auto* self = static_cast<Recorder*>(context);
    if (self->hold) {
      bool known = false;
      for (const u32 refused : self->refused_held)
        known = known || refused == mesh;
      if (!known) self->refused_held.push_back(mesh);
      ++self->held_refusals;
      if (error != nullptr) *error = "held until its pipelines are made";
      return false;
    }
    if (self->find(mesh) != nullptr) {
      if (error != nullptr) *error = "the slot holds a mesh";
      return false;
    }
    Held h;
    h.mesh = mesh;
    h.path = data.source.path;
    h.clusters = data.lod.mesh.clusters.size();
    self->held.push_back(h);
    self->clusters += h.clusters;
    ++self->admissions;
    self->log += "+" + std::to_string(mesh) + " ";
    return true;
  }
  static void retire(void* context, u32 mesh) {
    auto* self = static_cast<Recorder*>(context);
    for (u32 k = 0; k < self->held.size(); ++k) {
      if (self->held[k].mesh != mesh) continue;
      self->clusters -= self->held[k].clusters;
      self->held.erase(self->held.begin() + k);
      ++self->retirements;
      self->log += "-" + std::to_string(mesh) + " ";
      return;
    }
    ++self->violations;  // retired what was never admitted
  }
  static bool runs(void* context, std::span<const PlacementTiles::TileRange> ranges, std::string*) {
    auto* self = static_cast<Recorder*>(context);
    self->tail.clear();
    self->log += "t ";
    for (const PlacementTiles::TileRange& range : ranges) {
      for (u32 k = 0; k < range.count; ++k) {
        const renderer::SceneInstance& instance = range.instances[k];
        if (self->find(instance.mesh) == nullptr) ++self->violations;
        self->tail.push_back(instance);
      }
    }
    return true;
  }
  TileMeshSink sink() {
    // No texture hooks: this host draws nothing, and its builds leave the textures out.
    return TileMeshSink{this,    &Recorder::fits, &Recorder::admit, &Recorder::retire,
                        nullptr, nullptr,         nullptr,          nullptr};
  }
  // Holds only a mesh its own `admit` refused while `hold` was set, as the renderer holds only
  // what `admit_mesh` held: so the first commit runs the table's check after a refused admission
  // and every later one its check before.
  static bool held_for_pipelines(void* context, u32 mesh, const renderer::PlacementMeshData&) {
    auto* self = static_cast<Recorder*>(context);
    ++self->held_asks;
    if (!self->hold) return false;
    for (const u32 refused : self->refused_held)
      if (refused == mesh) return true;
    return false;
  }
  TileMeshSink sink_that_holds() {
    TileMeshSink with = sink();
    with.held = &Recorder::held_for_pipelines;
    return with;
  }
  // W170: a sink whose textures lack a level while `coarse` is set (`SceneRenderer::
  // textures_ready`), and what it was asked: how often, and with how many instances it could not
  // have placed, their mesh not being admitted.
  bool coarse = false;
  u32 texture_asks = 0;
  u32 asked_early = 0;
  static bool has_levels(void* context, std::span<const renderer::SceneInstance> instances) {
    auto* self = static_cast<Recorder*>(context);
    ++self->texture_asks;
    for (const renderer::SceneInstance& instance : instances)
      self->asked_early += self->find(instance.mesh) == nullptr ? 1u : 0u;
    return !self->coarse;
  }
  TileMeshSink sink_that_reads() {
    TileMeshSink with = sink();
    with.textures_ready = &Recorder::has_levels;
    return with;
  }
};

renderer::SceneData scene_of(const test::TempDir& tmp, const char* params) {
  test::register_tile_rocks();
  renderer::SceneData scene;
  renderer::StreamedPlacements entry;
  entry.generator = "test-tile-rocks";
  REQUIRE(parse_json(params, entry.params).ok);
  entry.where = "placements 0";
  entry.tile_meshes = true;
  scene.streamed.push_back(std::move(entry));
  scene.tile_meshes = true;
  scene.world.tile_size = 32.0f;
  scene.dynamic = true;
  scene.mesh_options.ddc = tmp.file("ddc");
  scene.mesh_options.cache = true;
  return scene;
}

RingParams ring(f32 radius) {
  RingParams params;
  params.ring_count = 1;
  params.radius[0] = radius;
  params.max_activations = 0;
  params.max_deactivations = 0;
  return params;
}

sim::ObserverSet at(f64 tile_x, f64 tile_z) {
  sim::ObserverSet set;
  set.add(WorldPos{(tile_x + 0.5) * 32.0, 0.0, (tile_z + 0.5) * 32.0}, 1.0f);
  return set;
}

TileMeshConfig room(u32 slots, u32 clusters, u32 linger) {
  TileMeshConfig config;
  config.first_mesh = k_first_mesh;
  config.slots = slots;
  config.clusters = clusters;
  config.max_clusters = 4096;
  config.cluster_bytes = k_cluster_bytes;
  config.linger = linger;
  return config;
}

// One update as a host makes it: whole (`budget` 0) or budgeted.
void step(World& world, PlacementTiles& placements, const sim::ObserverSet& observers, u64 tick,
          u32 budget = 0) {
  placements.begin_update(budget);
  world.update(observers, tick);
  (void)placements.end_update();
}

}  // namespace

TEST_CASE("tile meshes: nothing exists before its tile, and nothing stays after its last") {
  test::TempDir tmp{"engine_world_tile_meshes"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  const u32 before = test::tile_rock_builds().load();
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 2), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));  // the observer's tile alone
  add_scene_consumers(world, nullptr, &placements);
  // Opened, and nobody near anything: no mesh was built, none is known, the room holds nothing.
  CHECK(test::tile_rock_builds().load() == before);
  CHECK(placements.meshes().stats().known == 0);
  CHECK(placements.meshes().stats().bytes == 0);
  CHECK(told.admissions == 0);

  step(world, placements, at(0, 0), 0);
  CHECK(test::tile_rock_builds().load() == before + 1);  // its tile's, and no other
  REQUIRE(told.held.size() == 1);
  CHECK(told.held[0].mesh == k_first_mesh);
  CHECK(told.held[0].path.find("rock_0_0") != std::string::npos);
  const u32 clusters = told.held[0].clusters;
  REQUIRE(clusters > 0);
  CHECK(placements.meshes().stats().resident == 1);
  CHECK(placements.meshes().stats().clusters == clusters);
  CHECK(placements.meshes().stats().bytes == u64{clusters} * k_cluster_bytes);
  CHECK(placements.meshes().stats().host_bytes == 0);  // the scene has it: the host's copy went
  // The tile's instances name it, and the mesh was admitted before the tail that draws it.
  const std::span<const renderer::SceneInstance> held = placements.tile_instances(TileCoord{0, 0});
  REQUIRE(held.size() == 2);
  CHECK(held[0].mesh == k_first_mesh);
  CHECK(told.log == "+7 t ");
  CHECK(placements.stats().pairs == 2 * clusters);

  // The observer moves two tiles on: the first tile is let go, and its mesh lingers, unnamed.
  step(world, placements, at(2, 0), 1);
  CHECK(test::tile_rock_builds().load() == before + 2);
  CHECK(told.held.size() == 2);
  CHECK(placements.meshes().stats().lingering == 1);
  CHECK(placements.tile_instances(TileCoord{0, 0}).empty());
  CHECK(told.retirements == 0);
  // Two commits later it is gone — after a tail that no longer names it — and the bytes with it.
  step(world, placements, at(2, 0), 2);
  CHECK(told.retirements == 0);
  step(world, placements, at(2, 0), 3);
  CHECK(told.retirements == 1);
  REQUIRE(told.held.size() == 1);
  CHECK(told.held[0].path.find("rock_2_0") != std::string::npos);
  CHECK(placements.meshes().stats().resident == 1);
  CHECK(placements.meshes().stats().lingering == 0);
  CHECK(placements.meshes().stats().bytes == u64{told.held[0].clusters} * k_cluster_bytes);
  CHECK(told.log.find("t -7 ") != std::string::npos);

  // Back within the linger of the next: the mesh that was let go is built again (a cache hit: the
  // generator does not run) and takes the slot that came free.
  step(world, placements, at(0, 0), 4);
  CHECK(test::tile_rock_builds().load() == before + 2);
  CHECK(told.held.size() == 2);
  // And when the world lets every tile go, every mesh follows.
  world.clear(5);
  for (u64 tick = 6; tick < 10; ++tick)
    step(world, placements, sim::ObserverSet{}, tick);
  CHECK(told.held.empty());
  CHECK(told.admissions == told.retirements);
  CHECK(placements.meshes().stats().known == 0);
  CHECK(placements.meshes().stats().bytes == 0);
  CHECK(told.violations == 0);
}

// R402 (ADR-0087 decision 6): a mesh the sink holds for its pipelines is not ready, never failed:
// its first admission is refused and the table asks the sink whether that was a hold; later
// commits ask before the admission, so it is refused once. Its tile draws what it drew (here
// nothing, a first build), and it is admitted, with its tile, the commit the hold ends. Without
// the question after a refusal, the refusal reads as a failure: the tile's instances of the mesh
// are dropped and never come back (`failures` 1, and none of the tile's two instances).
TEST_CASE("tile meshes: a mesh held for its pipelines waits, and comes in when they are made") {
  test::TempDir tmp{"engine_world_tile_meshes_held"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  Recorder told;
  told.hold = true;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 2), told.sink_that_holds());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));  // the observer's tile alone
  add_scene_consumers(world, nullptr, &placements);

  step(world, placements, at(0, 0), 0);
  CHECK(told.admissions == 0);
  CHECK(told.held_refusals == 1);  // asked once, refused for the hold
  CHECK(told.held_asks >= 2);      // before the admission (false), and after its refusal (true)
  CHECK(told.held.empty());
  CHECK(placements.meshes().stats().failures == 0);
  CHECK(placements.meshes().stats().held >= 1);
  CHECK(placements.meshes().stats().resident == 0);
  CHECK(placements.tile_instances(TileCoord{0, 0}).empty());  // a first build: nothing meanwhile
  const u64 held_once = placements.meshes().stats().held;

  // Held again before its admission is asked: one more hold a commit, no refusal, no failure.
  step(world, placements, at(0, 0), 1);
  step(world, placements, at(0, 0), 2);
  CHECK(told.admissions == 0);
  CHECK(told.held_refusals == 1);  // held before its admission: not asked again
  CHECK(placements.meshes().stats().failures == 0);
  CHECK(placements.meshes().stats().held >= held_once + 2);

  // The pipelines are in: the next commit admits it, and the tile draws its build.
  told.hold = false;
  step(world, placements, at(0, 0), 3);
  CHECK(told.admissions == 1);
  REQUIRE(told.held.size() == 1);
  CHECK(told.held[0].mesh == k_first_mesh);
  CHECK(placements.meshes().stats().resident == 1);
  CHECK(placements.tile_instances(TileCoord{0, 0}).size() == 2);
  CHECK(told.log.find("+7 t ") != std::string::npos);
  CHECK(told.violations == 0);
}

// W170: a tile whose meshes are resident waits for the levels their textures lack, as it waits for
// a mesh: it draws what it drew (here nothing, a first build), nothing of it fails, and it is asked
// about again each budgeted commit until the sink has them. A tile that finds its mesh resident is
// asked about as it is installed. A whole commit asks nothing: a restart ends with its tiles drawn.
TEST_CASE("tile meshes: a tile waits for its textures' levels, and a whole commit does not") {
  test::TempDir tmp{"engine_world_tile_meshes_levels"};
  // Every 2 x 2 group of tiles names one rock.
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10,"share":2})");
  Recorder told;
  told.coarse = true;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 2), told.sink_that_reads());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));  // the observer's tile alone
  add_scene_consumers(world, nullptr, &placements);

  // Budgeted, with no job system: built and admitted in the commit, and kept back.
  u64 tick = 0;
  for (; tick < 3; ++tick)
    step(world, placements, at(0, 0), tick, 1);
  CHECK(told.admissions == 1);
  CHECK(told.texture_asks >= 2);  // and again: once is not for ever
  CHECK(told.tail.empty());
  CHECK(placements.tile_instances(TileCoord{0, 0}).empty());
  CHECK(placements.stats().mesh_waiting == 1);
  CHECK(placements.stats().mesh_starved == 0);  // the room refused it nothing
  CHECK(placements.meshes().stats().failures == 0);

  // The levels are in: the next commit draws it, and nothing is asked once nothing waits.
  told.coarse = false;
  step(world, placements, at(0, 0), tick++, 1);
  CHECK(placements.stats().mesh_waiting == 0);
  CHECK(placements.tile_instances(TileCoord{0, 0}).size() == 2);
  CHECK(told.tail.size() == 2);
  const u32 asks = told.texture_asks;
  step(world, placements, at(0, 0), tick++, 1);
  CHECK(told.texture_asks == asks);

  // The next tile of the group, whose mesh is resident: it waits all the same.
  told.coarse = true;
  step(world, placements, at(1, 0), tick++, 1);
  CHECK(told.admissions == 1);
  CHECK(told.texture_asks > asks);
  CHECK(placements.tile_instances(TileCoord{1, 0}).empty());
  CHECK(placements.stats().mesh_waiting == 1);

  // A whole commit finishes it without asking.
  const u32 before = told.texture_asks;
  step(world, placements, at(1, 0), tick++);
  CHECK(told.texture_asks == before);
  CHECK(placements.stats().mesh_waiting == 0);
  CHECK(placements.tile_instances(TileCoord{1, 0}).size() == 2);
  CHECK(told.asked_early == 0);
  CHECK(told.violations == 0);
}

TEST_CASE("tile meshes: a mesh goes with its last tile at once with no linger, and is shared") {
  test::TempDir tmp{"engine_world_tile_meshes_shared"};
  // Every 2 x 2 group of tiles names one rock.
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10,"share":2})");
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 0), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));
  add_scene_consumers(world, nullptr, &placements);
  const u32 before = test::tile_rock_builds().load();
  step(world, placements, at(0, 0), 0);
  CHECK(told.admissions == 1);
  // The next tile of the group: the same mesh, by reference — nothing built, nothing admitted.
  step(world, placements, at(1, 0), 1);
  CHECK(test::tile_rock_builds().load() == before + 1);
  CHECK(told.admissions == 1);
  CHECK(told.retirements == 0);
  CHECK(told.held.size() == 1);
  REQUIRE(placements.tile_instances(TileCoord{1, 0}).size() == 2);
  CHECK(placements.tile_instances(TileCoord{1, 0})[0].mesh == k_first_mesh);
  // The next group's tile: the first group's mesh has no tile left, and with no linger it goes in
  // the commit that let its last tile go.
  step(world, placements, at(2, 0), 2);
  CHECK(told.admissions == 2);
  CHECK(told.retirements == 1);
  REQUIRE(told.held.size() == 1);
  CHECK(told.held[0].path.find("rock_1_0") != std::string::npos);
  CHECK(told.violations == 0);
}

TEST_CASE("tile meshes: the room's refusal withholds the farthest tiles, whichever came first") {
  test::TempDir tmp{"engine_world_tile_meshes_budget"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  // A room that holds three rocks, whatever their clusters.
  std::string error;
  Recorder told;
  told.most = 3;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(32, 1u << 20, 0), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));  // nine tiles round the observer
  add_scene_consumers(world, nullptr, &placements);

  // Every tile drawn is at least as near as every tile the room withholds.
  const auto ordered = [&](f64 ox, f64 oz) {
    f64 farthest_drawn = 0.0;
    f64 nearest_withheld = 1e30;
    u32 drawn = 0;
    for (i32 z = -8; z <= 8; ++z) {
      for (i32 x = -8; x <= 8; ++x) {
        const f64 dx = (static_cast<f64>(x) + 0.5) - (ox + 0.5);
        const f64 dz = (static_cast<f64>(z) + 0.5) - (oz + 0.5);
        const f64 d = dx * dx + dz * dz;
        if (d > 1.5 * 1.5) continue;  // not in the ring
        if (!placements.tile_instances(TileCoord{x, z}).empty()) {
          ++drawn;
          farthest_drawn = d > farthest_drawn ? d : farthest_drawn;
        } else {
          nearest_withheld = d < nearest_withheld ? d : nearest_withheld;
        }
      }
    }
    CHECK(drawn == 3);
    CHECK(farthest_drawn <= nearest_withheld);
    return drawn;
  };
  step(world, placements, at(0, 0), 0);
  CHECK(told.held.size() == 3);
  CHECK(placements.stats().mesh_starved >= 5);
  CHECK(placements.stats().mesh_waiting == placements.stats().mesh_starved);
  ordered(0, 0);
  // The observer walks: the tiles that are now nearest take the room from the ones that were, the
  // farthest first, and nothing that is drawn is farther than anything withheld.
  u64 tick = 1;
  for (const f64 x : {1.0, 2.0, 3.0, 2.0}) {
    // A yielded tile is built again at the next commit, so the order settles a commit later.
    step(world, placements, at(x, 0), tick++);
    step(world, placements, at(x, 0), tick++);
    step(world, placements, at(x, 0), tick++);
    CHECK(told.held.size() == 3);
    ordered(x, 0);
  }
  CHECK(placements.stats().mesh_yielded > 0);
  CHECK(told.violations == 0);
}

namespace {

// A room of three rocks (`most`) that is only fragmented: what the scene answers when it is asked
// for a run (R222), and with `made` its room holds every rock from then on.
struct Fragmented : Recorder {
  renderer::MeshRun answer = renderer::MeshRun::none;
  u32 asks = 0;
  static renderer::MeshRun make_run(void* context, u32 mesh_clusters, u32, u64, u64) {
    auto* self = static_cast<Fragmented*>(static_cast<Recorder*>(context));
    ++self->asks;
    if (mesh_clusters == 0) ++self->violations;
    if (self->answer == renderer::MeshRun::made) self->most = ~0u;
    return self->answer;
  }
  TileMeshSink sink_that_moves() {
    TileMeshSink with = sink();
    with.make_run = &Fragmented::make_run;
    return with;
  }
};

}  // namespace

// R222 (world.md, "A run is made before a tile yields"): a mesh the room refuses asks for a run
// before anything a farther tile draws is given up; one that is made lets it in at that commit; one
// under way is waited for, with nothing withheld, built again or yielded, for so many commits and
// no more; and a whole commit, which settles the scene, waits for none.
TEST_CASE("tile meshes: a run is made before a farther tile yields, and waited for a while") {
  test::TempDir tmp{"engine_world_tile_meshes_run"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  {
    Fragmented told;
    told.most = 3;
    told.answer = renderer::MeshRun::made;
    PlacementTiles placements;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink_that_moves());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));  // nine tiles round the observer
    add_scene_consumers(world, nullptr, &placements);
    step(world, placements, at(0, 0), 0);
    CHECK(told.held.size() == 9);
    CHECK(told.asks == 1);  // of the fourth rock; the rest had room
    CHECK(placements.meshes().stats().runs_made == 1);
    CHECK(placements.meshes().stats().run_waits == 0);
    CHECK(placements.meshes().stats().rebuilds == 0);
    CHECK(placements.stats().mesh_starved == 0);
    CHECK(placements.stats().mesh_yielded == 0);
    CHECK(told.violations == 0);
  }
  {
    Fragmented told;
    told.most = 3;
    told.answer = renderer::MeshRun::moving;
    PlacementTiles placements;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink_that_moves());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    const TileMeshStats& s = placements.meshes().stats();
    u32 waited = 0;  // commits a rock waited and nothing was withheld or given up
    u64 tick = 0;
    for (; tick < 400 && placements.stats().mesh_starved == 0; ++tick) {
      const u64 before = s.run_waits;
      step(world, placements, at(0, 0), tick, 64);
      if (placements.stats().mesh_starved != 0) break;
      CHECK(placements.stats().mesh_yielded == 0);
      CHECK(s.shelved == 0);
      CHECK(told.retirements == 0);
      waited += s.run_waits != before ? 1u : 0u;
    }
    MESSAGE(waited << " commits waited for a run, " << s.run_waits << " counted, " << told.asks
                   << " asked");
    CHECK(waited >= TileMeshes::k_run_waits);
    // The wait ran out: the room's refusal withholds, as it does with no run to make.
    CHECK(placements.stats().mesh_starved > 0);
    CHECK(told.held.size() == 3);
    CHECK(s.runs_made == 0);
    CHECK(told.violations == 0);
  }
  {
    // A whole commit waits for nothing: the farthest are withheld in it.
    Fragmented told;
    told.most = 3;
    told.answer = renderer::MeshRun::moving;
    PlacementTiles placements;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink_that_moves());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    step(world, placements, at(0, 0), 0);
    CHECK(told.held.size() == 3);
    CHECK(placements.stats().mesh_starved >= 5);
    CHECK(placements.meshes().stats().run_waits == 0);
    CHECK(told.violations == 0);
  }
  // The order itself: one tile's walk, after which a nearer tile is refused while a farther one
  // draws. With no run to be made the farther tile yields, which is what shows there was one to
  // give up; with one made it keeps what it draws. A run asked for after the yield fails here.
  for (const bool makes : {false, true}) {
    CAPTURE(makes);
    Fragmented told;
    told.most = 3;
    PlacementTiles placements;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink_that_moves());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    step(world, placements, at(0, 0), 0);
    REQUIRE(told.held.size() == 3);
    REQUIRE(placements.stats().mesh_yielded == 0);
    const u32 asked = told.asks;
    if (makes) told.answer = renderer::MeshRun::made;
    step(world, placements, at(1, 0), 1);
    if (makes) {
      CHECK(placements.stats().mesh_yielded == 0);
      CHECK(placements.stats().mesh_starved == 0);
      CHECK(placements.meshes().stats().runs_made == 1);
      CHECK(told.asks == asked + 1);
    } else {
      CHECK(placements.stats().mesh_yielded > 0);
      CHECK(placements.meshes().stats().runs_made == 0);
    }
    CHECK(told.violations == 0);
  }
}

// W51-5 (world.md, "A withheld mesh is let go and built again"): standing where the room is full,
// the withheld tiles' meshes hold no host bytes and nothing is built again while the room stays
// full; when it frees, each is built again — on the job system under budgeted updates, so the
// committing thread only collects — and the world holds the tail a room that was never full holds.
TEST_CASE("tile meshes: a withheld mesh is let go, and built again when the room can take it") {
  test::TempDir tmp{"engine_world_tile_meshes_shelved"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  // Each instance as what it is, as the walks case reads a tail.
  const auto tail_of = [](const Recorder& told) {
    Vector<std::string> out;
    for (const renderer::SceneInstance& instance : told.tail) {
      const Recorder::Held* mesh = told.find(instance.mesh);
      REQUIRE(mesh != nullptr);
      out.push_back(mesh->path + " " + std::to_string(instance.origin.x) + " " +
                    std::to_string(instance.origin.z) + " " +
                    std::to_string(instance.transform.scale.x));
    }
    std::sort(out.begin(), out.end());
    return out;
  };
  // The tail a room that holds every rock draws, standing at (0, 0).
  Vector<std::string> whole_room;
  {
    Recorder told;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    for (u64 tick = 0; tick < 3; ++tick)
      step(world, placements, at(0, 0), tick);
    CHECK(told.held.size() == 9);
    whole_room = tail_of(told);
  }
  REQUIRE(whole_room.size() == 18);

  for (const bool on_jobs : {false, true}) {
    CAPTURE(on_jobs);
    jobs::JobSystem pool(jobs::JobSystemConfig{.performance_workers = 2, .pin_threads = false});
    Recorder told;
    told.most = 3;  // a room of three rocks, whatever their clusters
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink(), on_jobs ? &pool : nullptr);
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    // Whole updates until the room is full and the order has settled.
    u64 tick = 0;
    for (; tick < 3; ++tick)
      step(world, placements, at(0, 0), tick);
    const TileMeshStats& s = placements.meshes().stats();
    CHECK(told.held.size() == 3);
    const u32 withheld = placements.stats().mesh_starved;
    CHECK(withheld >= 5);
    // The withheld rocks are known by their counts alone: no host bytes, none waiting.
    CHECK(s.shelved == withheld);
    CHECK(s.waiting == 0);
    CHECK(s.host_bytes == 0);
    CHECK(s.rebuilds == 0);
    // Standing with the room full, nothing is built again however many commits pass.
    const u64 builds = s.builds;
    for (u32 k = 0; k < 8; ++k)
      step(world, placements, at(0, 0), tick++, on_jobs ? 4u : 0u);
    CHECK(s.builds == builds);
    CHECK(s.rebuilds == 0);
    CHECK(s.shelved == withheld);
    // The room grows: every shelved rock is built again and admitted. Whole updates do it in the
    // commit; budgeted ones on the job system collect the builds over the commits after.
    told.most = 9;
    for (u32 tries = 0; tries < 4000 && told.held.size() < 9; ++tries) {
      step(world, placements, at(0, 0), tick++, on_jobs ? 4u : 0u);
      if (on_jobs) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    step(world, placements, at(0, 0), tick++, 0);  // a whole one, so the tail is the settled one
    CHECK(told.held.size() == 9);
    CHECK(s.rebuilds == withheld);
    CHECK(s.shelved == 0);
    CHECK(s.waiting == 0);
    CHECK(s.host_bytes == 0);
    CHECK(placements.stats().mesh_waiting == 0);
    CHECK(s.failures == 0);
    CHECK(told.violations == 0);
    const Vector<std::string> settled = tail_of(told);
    REQUIRE(settled.size() == whole_room.size());
    for (u32 k = 0; k < settled.size(); ++k)
      CHECK(settled[k] == whole_room[k]);
  }
}

namespace {

// A room that also holds textures as a renderer's scene does (`GpuScene::acquire_texture`): by
// key, with a count of who holds each — the table while a mesh waits, the mesh once it is in — and
// a texture nobody holds is gone, so a mesh that lets its references go uploads again.
struct TexturedRoom : Recorder {
  struct Texture {
    u64 key = 0;
    u32 refs = 0;
  };
  struct Mesh {
    u32 mesh = 0;
    Vector<u64> keys;
  };
  Vector<Texture> textures;
  Vector<Mesh> meshes;
  u32 uploads = 0;

  static TexturedRoom* of(void* context) {
    return static_cast<TexturedRoom*>(static_cast<Recorder*>(context));
  }
  Texture* texture_of(u64 key) {
    for (Texture& t : textures)
      if (t.key == key) return &t;
    return nullptr;
  }
  void drop_texture(u64 key) {
    for (u32 k = 0; k < textures.size(); ++k) {
      if (textures[k].key != key) continue;
      if (--textures[k].refs == 0) textures.erase(textures.begin() + k);
      return;
    }
    ++violations;
  }
  static bool admit_textured(void* context, u32 mesh, const renderer::PlacementMeshData& data,
                             std::string* error) {
    TexturedRoom* self = of(context);
    if (!Recorder::admit(context, mesh, data, error)) return false;
    Mesh held;
    held.mesh = mesh;
    for (const renderer::PlacementTexture& texture : data.textures) {
      Texture* there = self->texture_of(texture.key);
      if (there == nullptr) {
        ++self->violations;  // admitted naming a texture the scene does not hold
        continue;
      }
      ++there->refs;
      held.keys.push_back(texture.key);
    }
    self->meshes.push_back(std::move(held));
    return true;
  }
  static void retire_textured(void* context, u32 mesh) {
    TexturedRoom* self = of(context);
    Recorder::retire(context, mesh);
    for (u32 k = 0; k < self->meshes.size(); ++k) {
      if (self->meshes[k].mesh != mesh) continue;
      for (const u64 key : self->meshes[k].keys)
        self->drop_texture(key);
      self->meshes.erase(self->meshes.begin() + k);
      return;
    }
  }
  static TileMeshSink::Texture texture(void* context, const renderer::PlacementTexture& wanted,
                                       std::string*) {
    TexturedRoom* self = of(context);
    if (Texture* there = self->texture_of(wanted.key)) {
      ++there->refs;
      return TileMeshSink::Texture::held;
    }
    if (wanted.data.levels.empty()) return TileMeshSink::Texture::need_bytes;
    self->textures.push_back(Texture{wanted.key, 1});
    ++self->uploads;
    return TileMeshSink::Texture::held;
  }
  static void release(void* context, u64 key) { of(context)->drop_texture(key); }
  static bool resident(void* context, u64 key) { return of(context)->texture_of(key) != nullptr; }
  TileMeshSink textured_sink() {
    return TileMeshSink{static_cast<Recorder*>(this),  &Recorder::fits,
                        &TexturedRoom::admit_textured, &TexturedRoom::retire_textured,
                        &TexturedRoom::texture,        &TexturedRoom::release,
                        &TexturedRoom::resident,       nullptr};
  }
};

// Two entries of the fixture's rocks: small textured rocks every 2 x 2 tiles share, dealt among
// five base colour maps, and one large untextured rock at tile (0, 0) alone.
renderer::SceneData shared_and_large_scene(const test::TempDir& tmp) {
  renderer::SceneData scene = scene_of(tmp, R"({"reach":3,"n":8,"share":2,"look":1,"sets":5})");
  renderer::StreamedPlacements large;
  large.generator = "test-tile-rocks";
  REQUIRE(parse_json(R"({"reach":0,"n":96})", large.params).ok);
  large.where = "placements 1";
  large.tile_meshes = true;
  scene.streamed.push_back(std::move(large));
  return scene;
}

}  // namespace

// W51-5b, H1 (world.md, "A withheld mesh is let go and built again"): with the room full, a tile
// nearer than a commit's first refusal fills in a bounded number of commits whatever farther tiles
// ask for. Tile (-1, 0)'s rock is shared with the tiles of its 2 x 2 group, one of them a corner
// farther than tile (0, 0), whose large rock the room can never take; the rock's base colour map
// takes a commit of its own under the allowance. Until this case a farther tile of the group
// shelved the rock the nearest tile was admitting — its texture let go — in every commit the large
// rock was refused, so the nearest tile never filled and the rock was built again every other
// commit.
TEST_CASE("tile meshes: a farther tile never shelves a mesh a nearer one is admitting") {
  test::TempDir tmp{"engine_world_tile_meshes_nearer"};
  const renderer::SceneData scene = shared_and_large_scene(tmp);
  // The rocks' clusters, from a room that holds everything.
  u32 large = 0;
  u32 small = 0;
  {
    Recorder told;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    for (u64 tick = 0; tick < 2; ++tick)
      step(world, placements, at(0, 0), tick);
    for (const Recorder::Held& h : told.held) {
      if (h.clusters > large) {
        small = std::max(small, large);
        large = h.clusters;
      } else {
        small = std::max(small, h.clusters);
      }
    }
  }
  REQUIRE(small > 0);
  const u32 room_clusters = 12 * small;  // every small rock in reach, and not the large one
  REQUIRE(large > room_clusters);

  TexturedRoom told;
  told.room = room_clusters;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.max_clusters = large;  // admissible, so refused for room rather than failed
  meshes.admissions = 0;
  meshes.admission_bytes = 1500;  // a 32 x 32 base colour map (1,392 staged bytes) fills a commit
  placements.set_meshes(meshes, told.textured_sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  // Standing where tile (0, 0) is in reach and none of the group of (-1, 0): the large rock is
  // refused and shelved; the small ones arrive.
  u64 tick = 0;
  for (; tick < 16; ++tick)
    step(world, placements, at(1, 0), tick, 64);
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(s.shelved >= 1);
  for (const Recorder::Held& h : told.held)
    REQUIRE(h.clusters <= small);
  // One tile to the west: tile (-1, 0) is the nearest, and its rock is new.
  u32 commits = 0;
  bool drawn = false;
  const u64 rebuilds = s.rebuilds;
  for (; commits < 40 && !drawn; ++commits) {
    step(world, placements, at(-1, 0), tick++, 64);
    drawn = !placements.tile_instances(TileCoord{-1, 0}).empty();
  }
  MESSAGE("the nearest tile filled after " << commits << " commits (drawn " << drawn
                                           << "); shelved meshes built again "
                                           << s.rebuilds - rebuilds << " times");
  CHECK(drawn);
  CHECK(commits <= 4);  // its texture, then the mesh, and a commit's slack
  CHECK(told.violations == 0);
}

// W51-5b, M1 (world.md, "A withheld mesh is let go and built again"): a shelved mesh's build
// again reserves the room it was asked for, so room for one starts one build. Six rocks shelved
// standing in a room of three; the room frees by one rock's clusters (any rock's, never two): a
// budgeted commit starts one build, on the committing thread or the job system, and a whole commit
// after it admits that one and starts no other. Until this every shelved rock that fitted alone
// was built again in the same commit, and all but one shelved again a commit or two later.
TEST_CASE("tile meshes: room for one shelved mesh starts one build") {
  test::TempDir tmp{"engine_world_tile_meshes_reserved"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  // The rocks' clusters, from a room that holds them all.
  u32 least = ~0u;
  u32 most = 0;
  {
    Recorder told;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    for (u64 tick = 0; tick < 2; ++tick)
      step(world, placements, at(0, 0), tick);
    REQUIRE(told.held.size() == 9);
    for (const Recorder::Held& h : told.held) {
      least = std::min(least, h.clusters);
      most = std::max(most, h.clusters);
    }
  }
  REQUIRE(least > 0);
  for (const bool on_jobs : {false, true}) {
    CAPTURE(on_jobs);
    jobs::JobSystem pool(jobs::JobSystemConfig{.performance_workers = 2, .pin_threads = false});
    Recorder told;
    told.most = 3;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink(), on_jobs ? &pool : nullptr);
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    u64 tick = 0;
    for (; tick < 3; ++tick)
      step(world, placements, at(0, 0), tick);
    const TileMeshStats& s = placements.meshes().stats();
    REQUIRE(told.held.size() == 3);
    const u32 shelved = s.shelved;
    REQUIRE(shelved >= 5);
    // Room for any one rock more, and never for two.
    told.most = ~0u;
    told.room = told.clusters + most + least - 1;
    const u64 rebuilds = s.rebuilds;
    step(world, placements, at(0, 0), tick++, 4);
    MESSAGE("room for one rock: " << s.rebuilds - rebuilds << " of " << shelved
                                  << " shelved rocks built again in the commit");
    CHECK(s.rebuilds - rebuilds == 1);
    CHECK(s.shelved == shelved - 1);
    // Whole: the one built is admitted, and nothing else is started.
    step(world, placements, at(0, 0), tick++, 0);
    CHECK(told.held.size() == 4);
    CHECK(s.rebuilds - rebuilds == 1);
    CHECK(s.shelved == shelved - 1);
    CHECK(s.waiting == 0);
    CHECK(s.host_bytes == 0);
    CHECK(told.violations == 0);
  }
}

TEST_CASE("tile meshes: two walks to one place hold the same tail") {
  test::TempDir tmp{"engine_world_tile_meshes_walks"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  // Each walk ends at tile (1, 1) and settles there; its tail is read as what each instance is.
  const auto tail_at = [&](std::initializer_list<std::pair<f64, f64>> path, Recorder& told,
                           Vector<std::string>& out) {
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(64, 1u << 20, 3), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    u64 tick = 0;
    for (const auto& [x, z] : path)
      step(world, placements, at(x, z), tick++);
    for (u32 k = 0; k < 6; ++k)
      step(world, placements, at(1, 1), tick++);
    // Each instance as what it is: the recipe its mesh was built from, and where it stands.
    out.clear();
    for (const renderer::SceneInstance& instance : told.tail) {
      const Recorder::Held* mesh = told.find(instance.mesh);
      REQUIRE(mesh != nullptr);
      out.push_back(mesh->path + " " + std::to_string(instance.origin.x) + " " +
                    std::to_string(instance.origin.z) + " " +
                    std::to_string(instance.transform.scale.x));
    }
    CHECK(told.held.size() == 9);  // the nine tiles' rocks, and nothing that lingered
  };
  Recorder a;
  Recorder b;
  Vector<std::string> first;
  Vector<std::string> second;
  tail_at({{-3.0, 0.0}, {-2.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {1.0, 1.0}}, a, first);
  tail_at({{4.0, 4.0}, {3.0, 3.0}, {2.0, 2.0}, {1.0, 1.0}}, b, second);
  REQUIRE(first.size() == 18);
  REQUIRE(second.size() == first.size());
  for (u32 k = 0; k < first.size(); ++k)
    CHECK(first[k] == second[k]);
  // The walks gave their rocks different slots; nothing the tail says depends on which.
  CHECK(a.log != b.log);
  CHECK(a.violations + b.violations == 0);
}

TEST_CASE("tile meshes: built on the job system, a tile waits and no tail names a missing mesh") {
  test::TempDir tmp{"engine_world_tile_meshes_jobs"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":16})");
  jobs::JobSystem pool(jobs::JobSystemConfig{.performance_workers = 2, .pin_threads = false});
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(64, 1u << 20, 2);
  meshes.admissions = 1;  // one a commit: the walk's tiles arrive over several
  placements.set_meshes(meshes, told.sink(), &pool);
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  u32 most_a_commit = 0;
  u32 waited = 0;
  for (const f64 x : {0.0, 1.0, 2.0, 3.0}) {
    // Budgeted updates until the tiles round `x` are all in: each admits at most one mesh.
    for (u32 tries = 0; tries < 4000; ++tries) {
      const u32 had = told.admissions;
      step(world, placements, at(x, 0), tick++, 4);
      most_a_commit = told.admissions - had > most_a_commit ? told.admissions - had : most_a_commit;
      waited += placements.stats().mesh_waiting != 0 ? 1u : 0u;
      if (placements.stats().mesh_waiting == 0 && placements.stats().pending == 0 &&
          placements.meshes().stats().building == 0 && placements.meshes().stats().waiting == 0) {
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(placements.stats().mesh_waiting == 0);
    u32 drawn = 0;
    for (i32 z = -1; z <= 1; ++z) {
      for (i32 dx = -1; dx <= 1; ++dx)
        drawn += placements.tile_instances(TileCoord{static_cast<i32>(x) + dx, z}).size() == 2;
    }
    CHECK(drawn == 9);
  }
  CHECK(most_a_commit == 1);  // the allowance
  CHECK(waited > 0);          // some commit had a tile waiting, drawn as it was
  CHECK(told.violations == 0);
  CHECK(placements.meshes().stats().failures == 0);
  // A whole update is whole: it waits for its builds and admits them all.
  step(world, placements, at(8, 0), tick++, 0);  // past the entry's reach: every tile leaves
  step(world, placements, at(-4, 0), tick++, 0);
  CHECK(placements.stats().mesh_waiting == 0);
  CHECK(placements.meshes().stats().building == 0);
  u32 drawn = 0;
  for (i32 z = -1; z <= 1; ++z) {
    for (i32 dx = -1; dx <= 1; ++dx)
      drawn += placements.tile_instances(TileCoord{-4 + dx, z}).size() == 2;
  }
  CHECK(drawn == 9);
  CHECK(told.violations == 0);
}

// T497 (world.md, "A tile's meshes: residency by reference"): each list a build fills is swapped
// with a held twin at the next one (`stage`), and what a tile lets go is kept for the next tile. So
// a twin with no room grew at a tile's second build, on the frame's thread, which over a path flown
// twice is a frame of the second flight. The one tile is built, drawn, let go and built again, each
// build taken from the job between two updates (`settle_within`) and that call's allocations on
// this thread counted: the first makes the room of both sides, though its tile only waits then,
// and the second makes none. The mesh lingers throughout, so the second build finds it.
TEST_CASE("tile meshes: a tile built again after it was let go allocates nothing as it is taken") {
  test::TempDir tmp{"engine_world_tile_meshes_again"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  jobs::JobSystem pool(jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 1, .pin_threads = false});
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 100'000), told.sink(), &pool);
  placements.set_build_jobs(&pool);
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));  // the observer's tile alone
  add_scene_consumers(world, nullptr, &placements);
  const TileCoord tile{0, 0};
  u64 tick = 0;
  // One update asks for the tile and starts its job; what taking it allocates is the answer.
  const auto take_build = [&](u64 builds) {
    step(world, placements, at(0, 0), tick++, 1);
    REQUIRE(placements.stats().jobs == builds);
    REQUIRE(placements.stats().collected == builds - 1);
    const u64 before = mem::allocations_on_thread();
    const bool settled = placements.settle_within(60'000);
    const u64 made = mem::allocations_on_thread() - before;
    REQUIRE(settled);
    REQUIRE(placements.stats().collected == builds);
    return made;
  };

  const u64 first = take_build(1);
  REQUIRE(first > 0);  // a tile's first build does allocate, and is counted
  const u64 tile_room = placements.room_bytes();
  for (u32 tries = 0; tries < 60'000 && placements.tile_instances(tile).empty(); ++tries) {
    step(world, placements, at(0, 0), tick++, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  const usize drawn = placements.tile_instances(tile).size();
  REQUIRE(drawn == 2);
  REQUIRE(told.admissions == 1);

  // Past the entry's reach, where no tile is occupied: the tile is let go and nothing takes its
  // place, and its mesh stays in.
  step(world, placements, at(100, 0), tick++, 1);
  REQUIRE(placements.tile_instances(tile).empty());
  REQUIRE(placements.meshes().stats().lingering == 1);

  const u64 second = take_build(2);
  REQUIRE(placements.tile_instances(tile).size() == drawn);  // the same size, and drawn at once
  REQUIRE(told.admissions == 1);
  CHECK(second == 0);
  CHECK(placements.room_bytes() == tile_room);  // both sides had it when the first was taken
  MESSAGE("allocations as a build is taken: " << first << " for the first, " << second
                                              << " for the second; " << tile_room
                                              << " bytes of room");
  CHECK(told.violations == 0);
}

// R218 (world.md, "A tile's meshes: residency by reference", the budget and what is withheld): a
// room with room admits the nearest waiting tile's mesh, whatever a farther tile's mesh being built
// again holds. Textured rocks, one of the room's worth and a half (never two): filled standing at
// the field's middle, the eye flown away until the room is empty, then walked back across it a tile
// at a time. On the owner's walk of the forest (2026-11-24) the room went on refusing with nothing
// in it: a shelved mesh built again reserves its room (W51-5b), the reservation was counted against
// every mesh asked, nearer ones included, and once its texture had started it was kept whenever a
// nearer refusal came first in a commit — which that very reservation caused, every commit after.
// The case counts, commit by commit, those where every waiting tile is withheld (the nearest
// included) while the room's resident meshes leave room for a rock.
TEST_CASE("tile meshes: a room with room admits the nearest waiting tile's mesh") {
  test::TempDir tmp{"engine_world_tile_meshes_room"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10,"look":1,"sets":25})");
  u32 least = ~0u;
  u32 most = 0;
  {
    Recorder told;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    for (u64 tick = 0; tick < 2; ++tick)
      step(world, placements, at(0, 0), tick);
    REQUIRE(told.held.size() == 9);
    for (const Recorder::Held& h : told.held) {
      least = std::min(least, h.clusters);
      most = std::max(most, h.clusters);
    }
  }
  REQUIRE(least > 0);
  TexturedRoom told;
  told.room = most + most / 2;
  REQUIRE(2 * least > told.room);  // one rock at a time
  // One mesh is one rock at most, as the renderer's `max_clusters` is: the room must be asked for
  // the mesh alone, and the reservations beside it, never their sum as one mesh (R218's second
  // fault, review M2).
  told.per_mesh = most;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.admissions = 0;
  meshes.admission_bytes = 1500;  // a 32 x 32 map (1,392 staged bytes) fills a commit
  placements.set_meshes(meshes, told.textured_sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  const struct {
    f64 x;
    u32 commits;
  } path[] = {{0, 12}, {40, 6}, {0, 12}, {1, 2}, {2, 24}, {3, 2}, {2, 3}, {1, 24}, {0, 24}};
  u64 tick = 0;
  u32 commits = 0;
  u32 spare_withheld = 0;  // every waiting tile withheld while the room has room for a rock
  u32 empty_withheld = 0;  // the same with nothing in the room
  u32 drawn_last = 0;
  std::string trace;
  for (const auto& leg : path) {
    trace += "\n x=" + std::to_string(static_cast<i32>(leg.x)) + ":";
    for (u32 c = 0; c < leg.commits; ++c) {
      step(world, placements, at(leg.x, 0), tick++, 64);
      ++commits;
      const PlacementTilesStats& p = placements.stats();
      const bool all_withheld = p.mesh_waiting != 0 && p.mesh_starved == p.mesh_waiting;
      const bool spare = told.room - told.clusters >= most;
      spare_withheld += all_withheld && spare ? 1u : 0u;
      empty_withheld += all_withheld && told.held.empty() ? 1u : 0u;
      trace += " " + std::to_string(told.held.size()) + "/" + std::to_string(p.mesh_starved) + "/" +
               std::to_string(p.mesh_waiting);
    }
    drawn_last =
        static_cast<u32>(placements.tile_instances(TileCoord{static_cast<i32>(leg.x), 0}).size());
  }
  MESSAGE("resident/withheld/waiting a commit:" << trace);
  MESSAGE(commits << " commits; every waiting tile withheld with room for a rock: "
                  << spare_withheld << ", with the room empty: " << empty_withheld);
  MESSAGE("reservations a nearer rock took from a farther one: "
          << placements.meshes().stats().reservations_taken);
  MESSAGE("the largest count the room was asked about as one mesh: "
          << told.asked_most << " (a rock: " << most << ")");
  CHECK(spare_withheld == 0);
  CHECK(empty_withheld == 0);
  CHECK(drawn_last == 2);  // the walk's last tile draws its rock
  CHECK(told.asked_most <= most);
  CHECK(told.violations == 0);
}

// R218 review, M1 (world.md, "A withheld mesh is let go and built again"): a reservation is let go
// only when letting it go can help. The room refuses a mesh for its free total, which the
// reservations bear on, or for want of a free run of its own clusters or materials, which they do
// not; a refusal of the second kind takes no reservation, so a farther mesh being built again keeps
// its build, its room and its texture progress. Textured rocks in a room of four: the one edge tile
// withheld is the nearest waiting, so room for one rock more builds its rock again, which reserves
// it and takes its first texture the commit after. Then the room refuses every rock whatever is
// freed, as a fragmented room refuses for want of a run, and the eye steps toward a withheld corner
// on the far side, which is now asked before the edge. Until the mend that refusal let the edge's
// reservation go and shelved its rock, its texture with it, for nothing.
TEST_CASE("tile meshes: a refusal reservations cannot answer takes none") {
  test::TempDir tmp{"engine_world_tile_meshes_run"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10,"look":1,"sets":25})");
  u32 least = ~0u;
  u32 most = 0;
  {
    Recorder told;
    PlacementTiles placements;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.sink());
    placements.set_run_sink(&Recorder::runs, &told);
    World world(ring(1.5f));
    add_scene_consumers(world, nullptr, &placements);
    for (u64 tick = 0; tick < 2; ++tick)
      step(world, placements, at(0, 0), tick);
    REQUIRE(told.held.size() == 9);
    for (const Recorder::Held& h : told.held) {
      least = std::min(least, h.clusters);
      most = std::max(most, h.clusters);
    }
  }
  REQUIRE(2 * least > most);  // room for one rock more is never room for two
  TexturedRoom told;
  told.most = 4;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.admissions = 0;
  meshes.admission_bytes = 1500;  // a 32 x 32 map (1,392 staged bytes) fills a commit
  placements.set_meshes(meshes, told.textured_sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 3; ++tick)
    step(world, placements, at(0, 0), tick);
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(told.held.size() == 4);
  TileCoord edge;
  u32 edges_withheld = 0;
  for (const TileCoord c : {TileCoord{1, 0}, TileCoord{-1, 0}, TileCoord{0, 1}, TileCoord{0, -1}}) {
    if (!placements.tile_instances(c).empty()) continue;
    edge = c;
    ++edges_withheld;
  }
  REQUIRE(edges_withheld == 1);
  // Room for one rock more: the edge's rock is built again and reserves it, then takes its first
  // texture (the commit's bytes) and waits.
  told.most = ~0u;
  told.room = told.clusters + most;
  const u64 rebuilds = s.rebuilds;
  step(world, placements, at(0, 0), tick++, 64);
  REQUIRE(s.rebuilds == rebuilds + 1);
  step(world, placements, at(0, 0), tick++, 64);
  REQUIRE(placements.tile_instances(edge).empty());
  const u64 reserved = s.reserved_clusters;
  REQUIRE(reserved != 0);
  // Nothing fits whatever is let go, and a corner on the far side is nearer than the edge.
  told.most = 0;
  const f64 x = -0.3 * edge.x + 0.3 * edge.z;
  const f64 z = -0.3 * edge.z + 0.3 * edge.x;
  const u64 taken = s.reservations_taken;
  const u64 kept = s.kept_textures;
  step(world, placements, at(x, z), tick++, 64);
  MESSAGE("edge (" << edge.x << ", " << edge.z << "); reservations taken " << s.reservations_taken
                   << " (were " << taken << "), reserved clusters " << s.reserved_clusters
                   << " (were " << reserved << "), kept for their textures "
                   << s.kept_textures - kept);
  CHECK(placements.stats().mesh_starved != 0);
  CHECK(s.reservations_taken == taken);
  CHECK(s.reserved_clusters == reserved);  // the edge's rock keeps its build and its room
  CHECK(told.violations == 0);
}

// W285 (world.md, "What a commit's meshes cost"): a commit's meshes are stages of the trace, one a
// mesh the scene admitted and one a mesh it retired, each under the placements' own stage, so a
// flight's trace names what the frame record's `world.meshes_ms` spent. The second case's walk with
// no linger: two admissions and one retirement. With the stages taken out every count is 0.
TEST_CASE("tile meshes: a commit's admissions and retirements are stages of the trace") {
  test::TempDir tmp{"engine_world_tile_meshes_trace"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10,"share":2})");
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 0), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));
  add_scene_consumers(world, nullptr, &placements);
  profiling::TraceOptions options;
  options.sample_ms = 0;  // no sampler thread: the stages alone
  options.capacity = 4096;
  REQUIRE(profiling::trace_start(options));
  step(world, placements, at(0, 0), 0);
  step(world, placements, at(1, 0), 1);
  step(world, placements, at(2, 0), 2);
  profiling::trace_stop();
  Vector<profiling::TraceEvent> events;
  profiling::trace_snapshot(events);
  const u32 dropped = profiling::trace_dropped();
  profiling::trace_reset();
  CHECK(dropped == 0);
  REQUIRE(told.admissions == 2);
  REQUIRE(told.retirements == 1);
  const auto named = [](const profiling::TraceEvent& e, const char* name) {
    return e.kind == profiling::TraceKind::stage && std::strcmp(e.name, name) == 0;
  };
  // Whether a stage has an ancestor of `name`, walking the parents by id.
  const auto under = [&events, &named](const profiling::TraceEvent& e, const char* name) {
    u32 parent = e.parent;
    for (u32 depth = 0; depth < 64 && parent != profiling::k_trace_none; ++depth) {
      const profiling::TraceEvent* found = nullptr;
      for (const profiling::TraceEvent& other : events) {
        if (other.kind == profiling::TraceKind::stage && other.id == parent) found = &other;
      }
      if (found == nullptr) return false;
      if (named(*found, name)) return true;
      parent = found->parent;
    }
    return false;
  };
  u32 admits = 0;
  u32 admits_under = 0;
  u32 retires = 0;
  u32 retires_under = 0;
  u32 commits = 0;
  u32 meshes = 0;
  for (const profiling::TraceEvent& e : events) {
    if (named(e, "meshes admit")) {
      ++admits;
      admits_under += under(e, "placements meshes") ? 1u : 0u;
    } else if (named(e, "meshes retire")) {
      ++retires;
      retires_under += under(e, "placements commit") ? 1u : 0u;
    } else if (named(e, "placements commit")) {
      ++commits;
    } else if (named(e, "placements meshes")) {
      ++meshes;
    }
  }
  CHECK(admits == told.admissions);
  CHECK(admits_under == admits);
  CHECK(retires == told.retirements);
  CHECK(retires_under == retires);
  // Every commit's meshes are one stage of it.
  CHECK(commits > 0);
  CHECK(meshes == commits);
  CHECK(told.violations == 0);
}

// W285 with R402 (world.md, "What a commit's meshes cost"): a mesh the sink holds for its pipelines
// opens one `meshes admit` that stages nothing, so it counts no bytes; the commit that admits it
// opens another that counts them. Counted at the refusal, the trace's bytes staged would sum two
// meshes' payloads for the one the scene took.
TEST_CASE("tile meshes: a mesh held for its pipelines counts no bytes staged") {
  test::TempDir tmp{"engine_world_tile_meshes_held_trace"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  Recorder told;
  told.hold = true;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(16, 1u << 20, 2), told.sink_that_holds());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.5f));  // the observer's tile alone
  add_scene_consumers(world, nullptr, &placements);
  profiling::TraceOptions options;
  options.sample_ms = 0;  // no sampler thread: the stages alone
  options.capacity = 4096;
  REQUIRE(profiling::trace_start(options));
  step(world, placements, at(0, 0), 0);  // refused for the hold, once
  told.hold = false;
  step(world, placements, at(0, 0), 1);  // admitted
  profiling::trace_stop();
  Vector<profiling::TraceEvent> events;
  profiling::trace_snapshot(events);
  const u32 dropped = profiling::trace_dropped();
  profiling::trace_reset();
  CHECK(dropped == 0);
  REQUIRE(told.held_refusals == 1);
  REQUIRE(told.admissions == 1);
  u32 admits = 0;
  u32 counted = 0;
  for (const profiling::TraceEvent& e : events) {
    if (e.kind != profiling::TraceKind::stage || std::strcmp(e.name, "meshes admit") != 0) continue;
    ++admits;
    counted += e.items != 0 ? 1u : 0u;
  }
  CHECK(admits == told.admissions + told.held_refusals);  // the hold's stage, and the admission's
  CHECK(counted == told.admissions);                      // bytes only where they were staged
  CHECK(told.violations == 0);
}

namespace {

// R223's fixture: rocks every tile names alone, untextured, measured in a room that holds them all
// (the least and the most clusters a rock has).
struct RockSizes {
  u32 least = ~0u;
  u32 most = 0;
};
RockSizes rock_sizes(const renderer::SceneData& scene) {
  RockSizes out;
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(32, 1u << 20, 0), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  for (u64 tick = 0; tick < 2; ++tick)
    step(world, placements, at(0, 0), tick);
  REQUIRE(told.held.size() == 9);
  for (const Recorder::Held& h : told.held) {
    out.least = std::min(out.least, h.clusters);
    out.most = std::max(out.most, h.clusters);
  }
  return out;
}

// What one pacing walk did (R223, the case below).
struct Pacing {
  u64 taken = 0;
  u64 declined = 0;
  u64 rebuilds = 0;
  u64 yielded = 0;
  bool near_drawn = false;  // tile (0, 0)
  bool far_drawn = false;   // tile (1, 0)
  Vector<u8> far_by_commit;  // whether (1, 0) was drawn after each commit of the walk
  u32 violations = 0;
};

// Tiles (0, 0) and (1, 0) alone in a ring of 0.75 tiles (24 m), the walker 3.2 m either side of
// the border between them: 12.8 m from one centre and 19.2 m from the other, a gap of 6.4 m that
// flips sides every commit. The room holds one rock and a half, never two, and nothing is in it:
// both rocks are refused once (the room shut) and shelved, then the room opens and the walker
// paces, `swaps` commits after the first, budgeted. With `stay` the walker steps to (1, 0)'s side
// once and stays there, 12.8 m from it and 19.2 m from (0, 0), for the band's bound in commits.
Pacing pace(const renderer::SceneData& scene, const RockSizes& sizes, f32 band_m, u32 takes,
            u32 swaps, u32 band_commits = 0, bool stay = false) {
  Recorder told;
  told.room = sizes.most + sizes.most / 2;
  told.most = 0;  // shut: every rock refused at its first admission
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.take_band_m = band_m;
  meshes.takes_per_commit = takes;
  meshes.take_band_commits = band_commits;  // 0: the band never lapses
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.75f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 2; ++tick)
    step(world, placements, at(0.4, 0), tick, 64);
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(s.shelved == 2);
  REQUIRE(s.resident == 0);
  told.most = ~0u;  // open: room for one rock
  step(world, placements, at(0.4, 0), tick++, 64);  // (0, 0) is nearer: its rock is built again
  REQUIRE(s.rebuilds == 1);
  const u64 taken = s.reservations_taken;
  const u64 yielded = placements.stats().mesh_yielded;
  Pacing out;
  for (u32 k = 0; k < swaps; ++k) {
    step(world, placements, at(stay || k % 2 == 0 ? 0.6 : 0.4, 0), tick++, 64);
    out.far_by_commit.push_back(placements.tile_instances(TileCoord{1, 0}).empty() ? 0 : 1);
  }
  out.taken = s.reservations_taken - taken;
  out.declined = s.takes_declined;
  out.rebuilds = s.rebuilds;
  out.yielded = placements.stats().mesh_yielded - yielded;
  out.near_drawn = !placements.tile_instances(TileCoord{0, 0}).empty();
  out.far_drawn = !placements.tile_instances(TileCoord{1, 0}).empty();
  out.violations = told.violations;
  return out;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): a walker
// pacing between two waiting tiles. With no band (the rule before R223) the tile the walker is
// nearer takes the other's reservation every commit, so each swap throws a build away and neither
// tile is ever drawn: one taking a swap, exactly, by the commit-by-commit trace on the page. With a
// band wider than the 6.4 m gap the rock being built keeps its room, is admitted the commit after
// and is never yielded back: no taking. With a band narrower than the gap the nearer tile still
// takes at once, every swap — a tile nearer by more than the band never waits behind a farther
// one. A count of one a commit changes nothing here, where one taking a commit is all there is.
TEST_CASE("tile meshes: a walker pacing between two waiting tiles throws no build away a swap") {
  test::TempDir tmp{"engine_world_tile_meshes_pacing"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(sizes.least > 0);
  REQUIRE(2 * sizes.least > sizes.most + sizes.most / 2);  // one rock at a time
  constexpr u32 k_swaps = 8;
  const Pacing off = pace(scene, sizes, 0.0f, 0, k_swaps);
  const Pacing narrow = pace(scene, sizes, 4.0f, 0, k_swaps);
  const Pacing wide = pace(scene, sizes, 16.0f, 0, k_swaps);
  const Pacing counted = pace(scene, sizes, 0.0f, 1, k_swaps);
  MESSAGE("over " << k_swaps << " swaps, reservations taken: no band " << off.taken
                  << ", 4 m band " << narrow.taken << ", 16 m band " << wide.taken
                  << ", one a commit " << counted.taken << "; builds again " << off.rebuilds
                  << ", " << narrow.rebuilds << ", " << wide.rebuilds << ", " << counted.rebuilds);
  CHECK(off.taken == k_swaps);
  CHECK(off.rebuilds == 1 + k_swaps);
  CHECK(!off.near_drawn);
  CHECK(!off.far_drawn);
  CHECK(narrow.taken == k_swaps);  // nearer by 6.4 m, more than the band: taken at once
  CHECK(wide.taken == 0);
  CHECK(wide.rebuilds == 1);
  CHECK(wide.yielded == 0);
  CHECK(wide.near_drawn);
  CHECK(!wide.far_drawn);
  CHECK(counted.taken == k_swaps);
  CHECK(counted.declined == 0);
  CHECK(off.violations + narrow.violations + wide.violations + counted.violations == 0);
}

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): the band holds
// a nearer tile back for at most `take_band_commits` commits of its waiting. The walker steps to
// (1, 0)'s side and stays, 6.4 m nearer it than (0, 0), whose rock is in. With a 16 m band that
// never lapses (0) (1, 0) is never drawn, which is what the bound is for; with bounds of six and
// eight it is drawn and (0, 0) yields once, and the bound of eight draws it exactly two commits
// after the bound of six, since both count from the commit (1, 0) began to wait.
TEST_CASE("tile meshes: the band lapses for a tile that has waited its bound in commits") {
  test::TempDir tmp{"engine_world_tile_meshes_band_bound"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(2 * sizes.least > sizes.most + sizes.most / 2);  // one rock at a time
  constexpr u32 k_stand = 16;
  const Pacing never = pace(scene, sizes, 16.0f, 0, k_stand, 0, true);
  const Pacing six = pace(scene, sizes, 16.0f, 0, k_stand, 6, true);
  const Pacing eight = pace(scene, sizes, 16.0f, 0, k_stand, 8, true);
  const auto first = [](const Vector<u8>& drawn) {
    for (u32 k = 0; k < drawn.size(); ++k)
      if (drawn[k] != 0) return static_cast<i32>(k);
    return -1;
  };
  const i32 at_six = first(six.far_by_commit);
  const i32 at_eight = first(eight.far_by_commit);
  MESSAGE("standing 6.4 m nearer (1, 0) behind a 16 m band, (1, 0) first drawn after commit "
          << first(never.far_by_commit) << " with no bound, " << at_six << " with six, "
          << at_eight << " with eight");
  CHECK(first(never.far_by_commit) == -1);
  CHECK(never.near_drawn);
  CHECK(never.yielded == 0);
  REQUIRE(at_six > 0);  // the bound fell after the walker stopped, not before
  CHECK(at_eight == at_six + 2);
  CHECK(six.far_drawn);
  CHECK(eight.far_drawn);
  CHECK_FALSE(six.near_drawn);
  CHECK(six.yielded == 1);
  CHECK(eight.yielded == 1);
  CHECK(never.violations + six.violations + eight.violations == 0);
}

namespace {

// What a commit's takings came to with and without the count a commit (R223, the case below).
struct TakeCount {
  u64 taken_first = 0;  // in the commit both near tiles ask
  u64 declined_first = 0;
  u64 taken_second = 0;  // and over it and the next
  u64 declined_second = 0;
  u64 yielded = 0;
  u32 violations = 0;
};

// The four tiles a ring of one tile (32 m) holds around the corner they share, at(0.5, 0.5); no
// other tile is within 44 m of either place below. The room holds two rocks and never three. With
// the room shut and whole updates all four are shelved; the room opens with the walker at x 0.7
// tiles, so column 1 is nearer (18.7 m against 27.5) and its two rocks are built again under
// their reservations, column 0 refused for them and withheld; then the walker steps to x 0.3,
// column 0 is the nearer, and both its tiles ask in one commit for room column 1 reserved.
TakeCount take_count(const renderer::SceneData& scene, const RockSizes& sizes, u32 takes) {
  Recorder told;
  told.room = 2 * sizes.most;
  told.most = 0;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.takes_per_commit = takes;
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.0f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 2; ++tick)
    step(world, placements, at(0.5, 0.5), tick);  // shut, whole: all four shelved, no wait
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(s.shelved == 4);
  told.most = ~0u;
  step(world, placements, at(0.7, 0.5), tick++, 64);
  REQUIRE(s.rebuilds == 2);  // column 1's two, under their reservations
  REQUIRE(s.reservations_taken == 0);
  const u64 yielded = placements.stats().mesh_yielded;
  TakeCount out;
  step(world, placements, at(0.3, 0.5), tick++, 64);
  out.taken_first = s.reservations_taken;
  out.declined_first = s.takes_declined;
  step(world, placements, at(0.3, 0.5), tick++, 64);
  out.taken_second = s.reservations_taken;
  out.declined_second = s.takes_declined;
  out.yielded = placements.stats().mesh_yielded - yielded;
  out.violations = told.violations;
  return out;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): the count a
// commit binds where a commit has more takings than it allows. Both near tiles ask in one commit
// for the room the two farther tiles' builds again reserve. With no count each takes one: as many
// takings as near tiles, in that commit. With one a commit the first takes, the second's taking
// is declined and made up by no yield, the reservation it spared is kept through the commit, and
// the second near tile takes it at the next: the same takings, one commit apart.
TEST_CASE("tile meshes: the count a commit declines takings past it, and keeps what it spares") {
  test::TempDir tmp{"engine_world_tile_meshes_take_count"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(sizes.least > 0);
  REQUIRE(3 * sizes.least > 2 * sizes.most);  // two rocks fit the room, three never
  constexpr u64 k_near = 2;                   // column 0's tiles, and column 1's reservations
  const TakeCount off = take_count(scene, sizes, 0);
  const TakeCount one = take_count(scene, sizes, 1);
  MESSAGE("takings in the commit both near tiles ask: " << off.taken_first << " with no count, "
                                                       << one.taken_first << " with one ("
                                                       << one.declined_first << " declined)");
  CHECK(off.taken_first == k_near);
  CHECK(off.declined_first == 0);
  CHECK(one.taken_first == 1);
  CHECK(one.declined_first == k_near - 1);
  CHECK(one.taken_second == k_near);  // the spared reservation, taken a commit later
  CHECK(one.declined_second == k_near - 1);
  CHECK(off.yielded == 0);
  CHECK(one.yielded == 0);  // no yield in a declined taking's place
  CHECK(off.violations + one.violations == 0);
}

namespace {

// What happened to a mesh refused at its own admission after it was built again (R223, the case
// below): its builds again counted after each commit that followed the refusal, and the
// admissions its wait answered.
struct AfterRefusal {
  Vector<u64> rebuilt;  // builds again since the refusal, after each commit
  u64 waited = 0;
  u64 refused = 0;
  u32 violations = 0;
};

// Tiles (0, 0) and (1, 0) as the pacing case has them, the walker 12.8 m from (0, 0). Both rocks
// are refused with the room shut and shelved by whole updates, where no wait is set (a budgeted
// refusal of a first build would set one, and the build again below would answer it); then the
// room holds one mesh (as a room that has a run for one does) and both are built again, since a
// reservation counts against the clusters and not the run. The next commit admits (0, 0)'s and
// refuses (1, 0)'s at its own admission: a build thrown away, `rebuilds_refused`. Then the room
// holds two (`walk_away` false), or stays at one while the walker moves to (1, 0)'s centre and
// (0, 0) is let go and retired (`walk_away` true).
AfterRefusal after_refusal(const renderer::SceneData& scene, u32 wait, bool walk_away,
                           u32 commits) {
  Recorder told;
  told.most = 0;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.refused_wait = wait;
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.75f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 2; ++tick)
    step(world, placements, at(0.4, 0), tick);  // whole: no wait for a refused first build
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(s.shelved == 2);
  REQUIRE(s.rebuilds_waited == 0);
  told.most = 1;
  step(world, placements, at(0.4, 0), tick++, 64);
  REQUIRE(s.rebuilds == 2);
  step(world, placements, at(0.4, 0), tick++, 64);
  REQUIRE(s.resident == 1);
  REQUIRE(s.rebuilds_refused == 1);
  REQUIRE(s.rebuilds_waited == 0);  // the premise answered no wait: `waited` is the walk's alone
  AfterRefusal out;
  out.refused = s.rebuilds_refused;
  const u64 rebuilds = s.rebuilds;
  if (!walk_away) told.most = 2;
  for (u32 k = 0; k < commits; ++k) {
    step(world, placements, walk_away ? at(1.0, 0) : at(0.4, 0), tick++, 64);
    out.rebuilt.push_back(s.rebuilds - rebuilds);
  }
  out.waited = s.rebuilds_waited;
  out.violations = told.violations;
  return out;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): a mesh built
// again and refused at its own admission is not built again until its wait ends or a mesh is
// retired. With no wait (the rule before R223) the room's next opening builds it in the very next
// commit. With a wait of four commits it is withheld through the four after its refusal — each an
// admission the wait answered, and no room made for it — and built in the fifth. With a wait of a
// thousand it is built the commit after (0, 0)'s mesh is retired: the retirement is a change of the
// room's free total, and any ends a wait early (the next case has a reservation let go), so a mesh
// that fits and is wanted is always built.
TEST_CASE("tile meshes: a mesh refused at admission waits, until its wait ends or a retirement") {
  test::TempDir tmp{"engine_world_tile_meshes_refused_wait"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const AfterRefusal off = after_refusal(scene, 0, false, 6);
  const AfterRefusal on = after_refusal(scene, 4, false, 6);
  const AfterRefusal early = after_refusal(scene, 1000, true, 3);
  const auto text = [](const Vector<u64>& v) {
    std::string out;
    for (const u64 n : v)
      out += " " + std::to_string(n);
    return out;
  };
  MESSAGE("builds again after each commit since the refusal: no wait" << text(off.rebuilt)
                                                                      << "; four commits"
                                                                      << text(on.rebuilt)
                                                                      << "; a thousand, (0, 0) "
                                                                         "retired"
                                                                      << text(early.rebuilt));
  REQUIRE(off.rebuilt.size() == 6);
  REQUIRE(on.rebuilt.size() == 6);
  REQUIRE(early.rebuilt.size() == 3);
  CHECK(off.rebuilt[0] == 1);
  CHECK(off.waited == 0);
  for (u32 k = 0; k < 4; ++k)
    CHECK(on.rebuilt[k] == 0);
  CHECK(on.rebuilt[4] == 1);
  CHECK(on.waited == 4);
  CHECK(early.rebuilt[0] == 0);  // asked before the retirement, at the end of that commit
  CHECK(early.rebuilt[1] == 1);
  CHECK(early.waited == 1);
  CHECK(off.violations + on.violations + early.violations == 0);
}

namespace {

// A rock a tile names, untextured, for a case that drives the table alone (R223, below).
scene_gen::PlacementMesh plain_rock(i32 x, i32 z) {
  scene_gen::PlacementMesh mesh;
  mesh.path = test::tile_rock_path(x, z);
  mesh.name = "rock";
  mesh.recipe = test::tile_rock_recipe(x, z, 12);
  mesh.reach = test::k_tile_rock_reach;
  return mesh;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): a refused
// mesh's wait ends when the room's free total grows for it, whatever grows it — here a reservation
// let go, with no mesh retired. Driven through the table in the order a commit's tiles ask: rocks
// a, b and c refused with the room shut by a whole commit (no wait) and shelved; a room of one mesh
// builds a and b again (a reservation counts against the clusters, not the run), admits a and
// refuses b at its own admission, and b waits a thousand commits. Then the room holds two, and c,
// a nearer tile's rock, is built again under its reservation while b waits; c's tile leaves the
// ring while c is being built, the commit's end lets c go and its reservation with it, and b is
// built again the commit after. Read by retirements alone, b would wait out its thousand.
TEST_CASE("tile meshes: a refused mesh's wait ends when a nearer build again is let go") {
  test::TempDir tmp{"engine_world_tile_meshes_wait_epoch"};
  test::register_tile_rocks();
  renderer::PlacementMeshOptions options;
  options.ddc = tmp.file("ddc");
  options.cache = true;
  Recorder told;
  told.most = 0;
  TileMeshConfig config = room(32, 1u << 20, 0);
  config.refused_wait = 1000;
  TileMeshes meshes;
  meshes.create(options, config, told.sink(), nullptr);
  std::string error;
  const u32 a = meshes.acquire(plain_rock(0, 0), "", &error);
  REQUIRE_MESSAGE(a != TileMeshes::k_none, error);
  const u32 b = meshes.acquire(plain_rock(1, 0), "", &error);
  REQUIRE_MESSAGE(b != TileMeshes::k_none, error);
  const u32 c = meshes.acquire(plain_rock(0, 1), "", &error);
  REQUIRE_MESSAGE(c != TileMeshes::k_none, error);
  const TileMeshStats& s = meshes.stats();
  // Shut, whole: each refused and shelved, and no wait set.
  meshes.begin_commit(true);
  for (const u32 slot : {a, b, c}) {
    CHECK(meshes.admit(slot) == TileMeshes::Admit::no_room);
    meshes.withhold(slot);
  }
  meshes.end_commit();
  REQUIRE(s.shelved == 3);
  // A room of one mesh: a and b built again under their reservations (c is not asked).
  told.most = 1;
  meshes.begin_commit(false);
  CHECK(meshes.admit(a) == TileMeshes::Admit::not_ready);
  CHECK(meshes.admit(b) == TileMeshes::Admit::not_ready);
  meshes.end_commit();
  REQUIRE(s.rebuilds == 2);
  // a in; b refused at its own admission, withheld, and waiting.
  meshes.begin_commit(false);
  CHECK(meshes.admit(a) == TileMeshes::Admit::done);
  CHECK(meshes.admit(b) == TileMeshes::Admit::no_room);
  meshes.withhold(b);
  meshes.end_commit();
  REQUIRE(s.rebuilds_refused == 1);
  REQUIRE(s.rebuilds_waited == 0);
  // Room for two: c built again under its reservation; b's wait answers (a reservation taken
  // moves nothing).
  told.most = 2;
  meshes.begin_commit(false);
  CHECK(meshes.admit(c) == TileMeshes::Admit::not_ready);
  CHECK(meshes.admit(b) == TileMeshes::Admit::waiting);
  meshes.withhold(b);
  meshes.end_commit();
  CHECK(s.rebuilds == 3);
  CHECK(meshes.reserved(c));
  // c's tile leaves the ring while c is being built: collected, then let go unnamed at the
  // commit's end with its reservation. b was asked before that, and still waited.
  meshes.release(c);
  meshes.begin_commit(false);
  CHECK(meshes.admit(b) == TileMeshes::Admit::waiting);
  meshes.withhold(b);
  meshes.end_commit();
  CHECK_FALSE(meshes.reserved(c));
  // The commit after: the room grew for b, which is built again.
  meshes.begin_commit(false);
  CHECK(meshes.admit(b) == TileMeshes::Admit::not_ready);
  meshes.end_commit();
  CHECK(s.rebuilds == 4);
  CHECK(s.rebuilds_waited == 2);
  CHECK(s.resident == 1);
  CHECK(told.violations == 0);
  meshes.release(a);
  meshes.release(b);
  meshes.begin_commit(false);
  meshes.end_commit();
}

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): the farther
// builds again withheld behind a refused mesh in its own commit do not end its wait, since none of
// them can help it. Rocks a, n (the nearer) and f (the farther) shut out by a whole commit; a room
// of one mesh builds all three again (a reservation counts against the clusters, not the run);
// the next commit admits a, refuses n at its own admission, and withholds f behind it unasked,
// which lets f's reservation go in that same commit. At the commit after, n still waits.
TEST_CASE("tile meshes: builds again withheld behind a refused mesh do not end its wait") {
  test::TempDir tmp{"engine_world_tile_meshes_wait_behind"};
  test::register_tile_rocks();
  renderer::PlacementMeshOptions options;
  options.ddc = tmp.file("ddc");
  options.cache = true;
  Recorder told;
  told.most = 0;
  TileMeshConfig config = room(32, 1u << 20, 0);
  config.refused_wait = 1000;
  TileMeshes meshes;
  meshes.create(options, config, told.sink(), nullptr);
  std::string error;
  const u32 a = meshes.acquire(plain_rock(0, 0), "", &error);
  REQUIRE_MESSAGE(a != TileMeshes::k_none, error);
  const u32 n = meshes.acquire(plain_rock(1, 0), "", &error);
  REQUIRE_MESSAGE(n != TileMeshes::k_none, error);
  const u32 f = meshes.acquire(plain_rock(2, 0), "", &error);
  REQUIRE_MESSAGE(f != TileMeshes::k_none, error);
  const TileMeshStats& s = meshes.stats();
  meshes.begin_commit(true);  // shut, whole: each refused and shelved, no wait set
  for (const u32 slot : {a, n, f}) {
    CHECK(meshes.admit(slot) == TileMeshes::Admit::no_room);
    meshes.withhold(slot);
  }
  meshes.end_commit();
  REQUIRE(s.shelved == 3);
  told.most = 1;  // all three built again, each under its reservation
  meshes.begin_commit(false);
  for (const u32 slot : {a, n, f})
    CHECK(meshes.admit(slot) == TileMeshes::Admit::not_ready);
  meshes.end_commit();
  REQUIRE(s.rebuilds == 3);
  // a in; n refused at its own admission and withheld; f withheld behind it, never asked.
  meshes.begin_commit(false);
  CHECK(meshes.admit(a) == TileMeshes::Admit::done);
  CHECK(meshes.admit(n) == TileMeshes::Admit::no_room);
  meshes.withhold(n);
  meshes.withhold(f);
  meshes.end_commit();
  REQUIRE(s.rebuilds_refused == 1);
  CHECK_FALSE(meshes.reserved(f));  // its reservation went in n's commit
  CHECK(s.shelved == 2);
  // The commit after: n still waits, and nothing is built again.
  meshes.begin_commit(false);
  CHECK(meshes.admit(n) == TileMeshes::Admit::waiting);
  meshes.withhold(n);
  meshes.end_commit();
  CHECK(s.rebuilds_waited == 1);
  CHECK(s.rebuilds == 3);
  CHECK(told.violations == 0);
  meshes.release(a);
  meshes.release(n);
  meshes.release(f);
  meshes.begin_commit(false);
  meshes.end_commit();
}

namespace {

// The most host bytes one rock's streams hold: a room that takes every rock, one admission a
// commit, so each commit's admitted bytes are one rock's payload (R223, the case below).
u64 largest_payload(const renderer::SceneData& scene) {
  Recorder told;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.admissions = 1;
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  const TileMeshStats& s = placements.meshes().stats();
  u64 largest = 0;
  u64 before = 0;
  for (u64 tick = 0; tick < 14; ++tick) {
    step(world, placements, at(0, 0), tick, 64);
    largest = std::max(largest, s.admitted_bytes - before);
    before = s.admitted_bytes;
  }
  REQUIRE(told.held.size() == 9);
  return largest;
}

// A room of three rocks filled standing at (0, 0) with whole updates — the six rocks it cannot take
// shelved — then grown to hold all nine, which builds the six again at once: a jump's worth of
// builds again at the allowance's two admissions a commit. The rocks resident after each budgeted
// commit, and the most host bytes built meshes held within any of those commits.
struct JumpWalk {
  Vector<u32> resident;
  u64 peak = 0;
  u64 rebuild_peak = 0;  // the builds again started and not yet admitted: what the cap bounds
  u64 capped = 0;
  u32 violations = 0;
};
JumpWalk jump_walk(const renderer::SceneData& scene, u64 cap) {
  Recorder told;
  told.most = 3;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.waiting_bytes = cap;
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 3; ++tick)
    step(world, placements, at(0, 0), tick);
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(told.held.size() == 3);
  REQUIRE(s.shelved >= 5);  // as the shelving case finds it
  told.most = 9;
  JumpWalk out;
  for (u32 k = 0; k < 8; ++k) {
    step(world, placements, at(0, 0), tick++, 4);
    out.resident.push_back(static_cast<u32>(told.held.size()));
    out.peak = std::max(out.peak, s.commit_host_bytes_peak);
  }
  out.rebuild_peak = s.rebuild_bytes_peak;
  out.capped = s.rebuilds_capped;
  out.violations = told.violations;
  return out;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): the host bytes
// of built meshes waiting for the allowance are capped by a number. With no cap (the rule before
// R223) the six rocks built again at once all wait built, admitted two a commit. With a cap of two
// of the largest rock — what the allowance's two admissions a commit can take — no commit holds
// more than the cap, and the rocks arrive in exactly the commits they arrived in with no cap: the
// nearest are asked first every commit, so the two the allowance admits next are always built.
TEST_CASE("tile meshes: the waiting bytes stay within the cap, and the nearest arrive as before") {
  test::TempDir tmp{"engine_world_tile_meshes_waiting_cap"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  const u64 largest = largest_payload(scene);
  REQUIRE(largest > 0);
  const u64 cap = 2 * largest;
  const JumpWalk uncapped = jump_walk(scene, 0);
  const JumpWalk capped = jump_walk(scene, cap);
  const auto text = [](const Vector<u32>& v) {
    std::string out;
    for (const u32 n : v)
      out += " " + std::to_string(n);
    return out;
  };
  MESSAGE("largest rock " << largest << " bytes, cap " << cap << "; most waiting in a commit: "
                          << uncapped.peak << " with no cap, " << capped.peak << " capped ("
                          << capped.capped << " builds again put off); resident after each "
                          << "commit:" << text(uncapped.resident) << " /" << text(capped.resident));
  // The cap binds: the six built again at once hold more than two of the largest.
  REQUIRE(uncapped.rebuild_peak > cap);
  CHECK(uncapped.peak > cap);
  CHECK(uncapped.capped == 0);
  CHECK(capped.peak <= cap);
  CHECK(capped.rebuild_peak <= cap);
  CHECK(capped.capped > 0);
  REQUIRE(uncapped.resident.size() == capped.resident.size());
  for (u32 k = 0; k < uncapped.resident.size(); ++k)
    CHECK(capped.resident[k] == uncapped.resident[k]);
  CHECK(uncapped.resident.back() == 9);
  CHECK(uncapped.violations + capped.violations == 0);
}

namespace {

// A walk on which first builds arrive every commit (R223, the case below). Nine rocks shut out
// standing at (0, 0) with whole updates and shelved; then the room opens with a budgeted jump to
// (2, 0)'s centre, where columns 2 and 3 enter and columns -1 and 0 leave. A first build is
// collected in the commit it is built in, so that commit holds six first builds waiting when it
// asks: (2, 0)'s, the nearest, is admitted first, and (1, 0) — shelved, 32 m off, first of the
// 32 m tiles since tile keys order by x — is asked next with the other five still waiting. Then
// the walker steps between 1.4 and 2.0 tiles along x: (0, 0) enters at 1.4 and (3, -1) and (3, 1)
// at 2.0 (the ring keeps a tile to 1.15 of its radius, so (3, 0) stays), one first build and then
// two every commit, the ring holding eight tiles and nine, while (1, 0) is the nearest or 32 m
// off. Whether (1, 0) is drawn after the jump and after each step; the in-commit peak of the
// jump's waiting bytes.
struct FirstBuildsWalk {
  Vector<u8> near_drawn;
  u64 jump_peak = 0;     // host bytes waiting within the jump's commit, first builds included
  u64 rebuild_peak = 0;  // the builds again started and not yet admitted
  u32 violations = 0;
};
FirstBuildsWalk first_builds_walk(const renderer::SceneData& scene, u64 cap) {
  Recorder told;
  told.most = 0;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  TileMeshConfig meshes = room(32, 1u << 20, 0);
  meshes.waiting_bytes = cap;
  placements.set_meshes(meshes, told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(1.5f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 2; ++tick)
    step(world, placements, at(0, 0), tick);
  const TileMeshStats& s = placements.meshes().stats();
  REQUIRE(s.resident == 0);
  REQUIRE(s.shelved >= 3);  // column 1's among them: nothing went in
  told.most = ~0u;
  FirstBuildsWalk out;
  step(world, placements, at(2.0, 0), tick++, 64);  // the jump
  out.jump_peak = s.commit_host_bytes_peak;
  out.near_drawn.push_back(placements.tile_instances(TileCoord{1, 0}).empty() ? 0 : 1);
  for (u32 k = 0; k < 8; ++k) {
    step(world, placements, at(k % 2 == 0 ? 1.4 : 2.0, 0), tick++, 64);
    out.near_drawn.push_back(placements.tile_instances(TileCoord{1, 0}).empty() ? 0 : 1);
  }
  out.rebuild_peak = s.rebuild_bytes_peak;
  out.violations = told.violations;
  return out;
}

}  // namespace

// R223 (world.md, "A withheld mesh is let go and built again", the taking bounded): the cap counts
// builds again alone, so first builds waiting for the allowance never keep the nearest tile's
// shelved rock from being built again. With a cap of one rock — the tightest there is — (1, 0)'s
// build again starts in the jump's commit, it is admitted in the next, the first step's, as with
// no cap, and it is drawn after exactly the commits it is drawn after with no cap. The premise is
// read at the commit (1, 0) is asked: the jump's waiting bytes pass two rocks, so with (2, 0)'s
// admitted ahead of it more than the cap still waits. Counted against the cap, those first builds
// would put (1, 0)'s build again off at the jump, and it could be drawn after the second step at
// the soonest.
TEST_CASE("tile meshes: first builds arriving every commit never hold the nearest build again") {
  test::TempDir tmp{"engine_world_tile_meshes_first_builds"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":6,"n":10})");
  const u64 largest = largest_payload(scene);
  REQUIRE(largest > 0);
  const FirstBuildsWalk uncapped = first_builds_walk(scene, 0);
  const FirstBuildsWalk capped = first_builds_walk(scene, largest);
  REQUIRE(uncapped.jump_peak > 2 * largest);  // past the cap with any one rock admitted
  REQUIRE(capped.jump_peak > 2 * largest);
  REQUIRE(uncapped.near_drawn.size() == capped.near_drawn.size());
  CHECK(capped.near_drawn[0] == 0);  // built again in the jump's commit, not yet in
  CHECK(capped.near_drawn[1] == 1);  // admitted at the first step, the nearest tile
  for (u32 k = 0; k < uncapped.near_drawn.size(); ++k)
    CHECK(capped.near_drawn[k] == uncapped.near_drawn[k]);
  CHECK(capped.rebuild_peak <= largest);  // one build again at a time, or alone
  CHECK(uncapped.violations + capped.violations == 0);
}

// R223 (world.md, "A withheld mesh is let go and built again"): the mesh room's counts reach the
// run's summary (`TileWorldSummary` version 6, the `world` of a flight's summary line) as the stats
// hold them, on a walk where the two the row names are neither zero nor equal, so a count left
// out or two swapped fails: the pacing case's two tiles with no band, three swaps (three
// reservations taken), then the room shut while the nearer tile's rock is being built again, so
// its own admission refuses it (one build again refused).
TEST_CASE("tile meshes: the run's summary carries the mesh room's counts as the stats hold them") {
  test::TempDir tmp{"engine_world_tile_meshes_summary"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(2 * sizes.least > sizes.most + sizes.most / 2);  // one rock at a time
  Recorder told;
  told.room = sizes.most + sizes.most / 2;
  told.most = 0;
  PlacementTiles placements;
  PlacementTilesConfig config;
  config.ring_count = 1;
  std::string error;
  REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
  placements.set_meshes(room(32, 1u << 20, 0), told.sink());
  placements.set_run_sink(&Recorder::runs, &told);
  World world(ring(0.75f));
  add_scene_consumers(world, nullptr, &placements);
  u64 tick = 0;
  for (; tick < 2; ++tick)
    step(world, placements, at(0.4, 0), tick);  // shut, whole: both shelved
  told.most = ~0u;
  step(world, placements, at(0.4, 0), tick++, 64);  // (0, 0)'s rock built again
  constexpr u32 k_swaps = 3;
  for (u32 k = 0; k < k_swaps; ++k)
    step(world, placements, at(k % 2 == 0 ? 0.6 : 0.4, 0), tick++, 64);
  told.most = 0;  // (1, 0)'s rock, built again at the last swap, is refused at its admission
  step(world, placements, at(0.6, 0), tick++, 64);
  const TileMeshStats& s = placements.meshes().stats();
  const PlacementTilesStats& p = placements.stats();
  REQUIRE(s.reservations_taken == k_swaps);
  REQUIRE(s.rebuilds_refused == 1);
  TileWorldSummary summary;
  add_mesh_room_counts(summary, p, s);
  MESSAGE("reservations taken " << summary.mesh_reservations_taken << ", builds again refused "
                                << summary.mesh_rebuilds_refused << ", waiting peak "
                                << summary.mesh_waiting_peak_bytes << " bytes");
  CHECK(summary.mesh_reservations_taken == s.reservations_taken);
  CHECK(summary.mesh_rebuilds_refused == s.rebuilds_refused);
  CHECK(summary.mesh_reservations_taken != 0);
  CHECK(summary.mesh_rebuilds_refused != 0);
  CHECK(summary.mesh_reservations_taken != summary.mesh_rebuilds_refused);
  CHECK(summary.mesh_waiting_peak_bytes == s.host_bytes_peak_budgeted);
  CHECK(summary.mesh_waiting_peak_all_bytes == s.host_bytes_peak);
  CHECK(summary.mesh_waiting_settled_peak_bytes == s.host_bytes_settled_peak);
  CHECK(summary.mesh_rebuild_peak_bytes == s.rebuild_bytes_peak);
  CHECK(summary.mesh_waiting_peak_bytes != 0);
  CHECK(summary.mesh_withheld_peak == p.mesh_starved_peak);
  CHECK(summary.mesh_withheld_peak != 0);
  CHECK(summary.mesh_takes_declined == s.takes_declined);
  CHECK(summary.mesh_rebuilds_waited == s.rebuilds_waited);
  CHECK(summary.mesh_rebuilds_capped == s.rebuilds_capped);
  CHECK(told.violations == 0);
}

namespace {

// ---- a build held open (T228; world.md, "Testing") ---------------------------------------------
//
// The rocks whose builds are held, for the hook the rocks' generator calls on the thread that
// loads one (`test::tile_rock_hold`). Static, so a worker on its way out of the hook never touches
// a case's stack; `HeldBuilds` arms it for one case and lets everything go at the case's end.
struct HeldRocks {
  struct Rock {
    i32 x = 0;
    i32 z = 0;
    bool shut = false;     // its next load blocks
    bool reached = false;  // a load of it is blocked, or was
  };
  std::mutex mutex;
  std::condition_variable changed;
  Vector<Rock> rocks;  // only grown while a case runs: a blocked load keeps its index
  u32 marks = 0;       // marker jobs run, over the process (`HeldBuilds::land`)
  bool gave_up = false;
};
HeldRocks& held_rocks() {
  static HeldRocks state;
  return state;
}

// The longest anything here waits, a held load for its case or a case for a load. No outcome is
// read from it: a wait that reaches it fails the case, where a wait without it would hang the run.
constexpr std::chrono::seconds k_held_limit{60};

// On the thread that loads the rock. Only a job system's worker is ever held: a load on the
// committing thread is the case's own, and nobody would be left to open it.
void hold_rock_load(i32 x, i32 z) {
  if (jobs::JobSystem::current_worker() == nullptr) return;
  HeldRocks& h = held_rocks();
  std::unique_lock<std::mutex> lock(h.mutex);
  for (u32 k = 0; k < h.rocks.size(); ++k) {
    if (h.rocks[k].x != x || h.rocks[k].z != z || !h.rocks[k].shut) continue;
    h.rocks[k].reached = true;
    h.changed.notify_all();
    if (!h.changed.wait_for(lock, k_held_limit, [&h, k] { return !h.rocks[k].shut; }))
      h.gave_up = true;
    return;
  }
}

// Holds the builds of the rocks a case names, on a job system with **one** efficiency worker, the
// pool a tile's mesh is built on. One worker is what makes the order of things a fact rather than a
// race: a second held build that has reached its hold says the first one's job is over, and so does
// a marker job queued behind a build in flight. Declared after whatever waits for the builds (the
// table's destructor does), so a `REQUIRE` that fails lets them go first.
class HeldBuilds {
 public:
  explicit HeldBuilds(jobs::JobSystem& pool) : pool_(pool) {
    HeldRocks& h = held_rocks();
    {
      const std::lock_guard<std::mutex> lock(h.mutex);
      h.rocks.clear();
      h.gave_up = false;
    }
    test::tile_rock_hold().store(&hold_rock_load, std::memory_order_release);
  }
  ~HeldBuilds() {
    test::tile_rock_hold().store(nullptr, std::memory_order_release);
    HeldRocks& h = held_rocks();
    const std::lock_guard<std::mutex> lock(h.mutex);
    for (HeldRocks::Rock& rock : h.rocks)
      rock.shut = false;
    h.changed.notify_all();
  }
  ENGINE_NON_COPYABLE(HeldBuilds);

  // The rock's next load blocks, from now until `open` or `land`.
  void hold(i32 x, i32 z) {
    HeldRocks& h = held_rocks();
    const std::lock_guard<std::mutex> lock(h.mutex);
    for (HeldRocks::Rock& rock : h.rocks) {
      if (rock.x != x || rock.z != z) continue;
      rock.shut = true;
      rock.reached = false;
      return;
    }
    h.rocks.push_back(HeldRocks::Rock{x, z, true, false});
  }
  // Waits until the held rock's build is running: said from inside the build. False: it never was.
  bool in_flight(i32 x, i32 z) {
    HeldRocks& h = held_rocks();
    std::unique_lock<std::mutex> lock(h.mutex);
    return h.changed.wait_for(lock, k_held_limit, [&h, x, z] {
      for (const HeldRocks::Rock& rock : h.rocks)
        if (rock.x == x && rock.z == z && rock.reached) return true;
      return false;
    });
  }
  void open(i32 x, i32 z) {
    HeldRocks& h = held_rocks();
    const std::lock_guard<std::mutex> lock(h.mutex);
    for (HeldRocks::Rock& rock : h.rocks)
      if (rock.x == x && rock.z == z) rock.shut = false;
    h.changed.notify_all();
  }
  // Opens a build in flight and waits until its job is over, so the next commit collects it: the
  // one worker runs the marker only after it, whatever the rock's build takes.
  bool land(i32 x, i32 z) {
    open(x, z);
    HeldRocks& h = held_rocks();
    u32 before = 0;
    {
      const std::lock_guard<std::mutex> lock(h.mutex);
      before = h.marks;
    }
    pool_.schedule(jobs::Pool::Efficiency, jobs::Job{&HeldBuilds::mark, nullptr, nullptr});
    std::unique_lock<std::mutex> lock(h.mutex);
    return h.changed.wait_for(lock, k_held_limit, [&h, before] { return h.marks != before; });
  }
  bool gave_up() const {
    HeldRocks& h = held_rocks();
    const std::lock_guard<std::mutex> lock(h.mutex);
    return h.gave_up;
  }

 private:
  static void mark(void*) {
    HeldRocks& h = held_rocks();
    const std::lock_guard<std::mutex> lock(h.mutex);
    ++h.marks;
    h.changed.notify_all();
  }
  jobs::JobSystem& pool_;
};

// A room that keeps records, and **trusts the table**: an admitted mesh's cluster records are
// written after what the room holds, and one the room has no space for over what is there, where
// the renderer's own room refuses it (`GpuScene::admit_mesh`). So a mesh the table hands over into
// room it had given to another changes that other's bytes here, instead of being caught below the
// table. Enough for meshes that come in and stay; nothing is packed after a retirement.
//
// It also counts how often it is asked for room. A taking that leaves the reservation where it was
// is offered again at once, for ever, on the committing thread; past `k_most_asks` the room says
// no, which ends that loop, and the case reads it (`asked_out`). A case here makes eight commits at
// most, over two tiles that ask a few times each: some tens of asks.
struct RecordRoom : Recorder {
  static constexpr u32 k_most_asks = 4096;
  struct Run {
    u32 mesh = 0;
    u32 first = 0;  // its first byte
    Vector<u8> as_admitted;
  };
  Vector<u8> records;
  Vector<Run> runs_in;
  u32 asks = 0;

  bool asked_out() const { return asks > k_most_asks; }
  static bool fits_counted(void* context, u32 mesh_clusters, u32 mesh_materials,
                           u64 reserved_clusters, u64 reserved_materials) {
    auto* self = static_cast<RecordRoom*>(static_cast<Recorder*>(context));
    ++self->asks;
    if (self->asked_out()) return false;
    return Recorder::fits(context, mesh_clusters, mesh_materials, reserved_clusters,
                          reserved_materials);
  }

  static bool admit_records(void* context, u32 mesh, const renderer::PlacementMeshData& data,
                            std::string* error) {
    auto* self = static_cast<RecordRoom*>(static_cast<Recorder*>(context));
    const Vector<geometry::ClusterDesc>& source = data.lod.mesh.clusters;
    const u32 stride = static_cast<u32>(sizeof(geometry::ClusterDesc));
    const u32 bytes = source.size() * stride;
    const bool fits_after = self->clusters + source.size() <= self->room;
    Run run;
    run.mesh = mesh;
    run.first = fits_after ? self->clusters * stride : 0u;
    if (!Recorder::admit(context, mesh, data, error)) return false;
    if (self->records.size() < run.first + bytes) self->records.resize(run.first + bytes, u8{0});
    std::memcpy(self->records.data() + run.first, source.data(), bytes);
    run.as_admitted.resize(bytes, u8{0});
    std::memcpy(run.as_admitted.data(), source.data(), bytes);
    self->runs_in.push_back(std::move(run));
    return true;
  }
  // Every mesh admitted holds, byte for byte, the records it was admitted with.
  bool intact() const {
    for (const Run& run : runs_in) {
      const u8* held_now = records.data() + run.first;
      if (std::memcmp(held_now, run.as_admitted.data(), run.as_admitted.size()) != 0) return false;
    }
    return true;
  }
  TileMeshSink record_sink() {
    TileMeshSink with = sink();
    with.fits = &RecordRoom::fits_counted;
    with.admit = &RecordRoom::admit_records;
    return with;
  }
};

// Tiles (0, 0) and (1, 0) as the pacing case has them (24 m of ring, the walker nearer one or the
// other), in a room of one rock and a half, never two, shut until the case opens it; their rocks
// built on one efficiency worker, whose builds the case holds. Members go in the reverse of this
// order: the held builds are let go first, then the table waits for them, then the worker ends.
struct HeldWorld {
  RecordRoom told;
  jobs::JobSystem pool{jobs::JobSystemConfig{
      .performance_workers = 1, .efficiency_workers = 1, .pin_threads = false}};
  PlacementTiles placements;
  World world{ring(0.75f)};
  HeldBuilds builds{pool};
  u64 tick = 0;

  HeldWorld(const renderer::SceneData& scene, const RockSizes& sizes) {
    REQUIRE(pool.worker_count(jobs::Pool::Efficiency) == 1);  // what `HeldBuilds` rests on
    told.room = sizes.most + sizes.most / 2;
    told.most = 0;
    PlacementTilesConfig config;
    config.ring_count = 1;
    std::string error;
    REQUIRE_MESSAGE(placements.create(scene, config, &error), error);
    placements.set_meshes(room(32, 1u << 20, 0), told.record_sink(), &pool);
    placements.set_run_sink(&Recorder::runs, static_cast<Recorder*>(&told));
    add_scene_consumers(world, nullptr, &placements);
  }
  void commit(f64 x, u32 budget = 64) { step(world, placements, at(x, 0), tick++, budget); }
  const TileMeshStats& stats() { return placements.meshes().stats(); }
  bool draws(i32 x) { return placements.tile_instances(TileCoord{x, 0}).size() == 2; }
  // What the stand-ins caught, whatever the table's counts say. Read before anything a wrong
  // admission or a loop would make the case stop at.
  void check_room() {
    CHECK_MESSAGE(told.intact(), "a mesh was written into room another mesh holds");
    CHECK_MESSAGE(!told.asked_out(), "the room was asked more than "
                                         << RecordRoom::k_most_asks
                                         << " times: a taking that gives no room is repeated");
    CHECK_MESSAGE(!builds.gave_up(), "a held build was never let go by its case");
    CHECK(told.violations == 0);
  }
};

// The accounts once the nearer rock, (1, 0)'s, is in the room and the farther one's result, whose
// reservation it took, has landed: one resident, one shelved, one tile withheld, no host byte
// waiting and no room reserved, in whichever order the two happened. Then the room grows to two and
// the farther rock comes in after all, beside the nearer one's records: shelved is not lost.
void check_landed_and_shelved(HeldWorld& w, const RockSizes& sizes) {
  const TileMeshStats& s = w.stats();
  w.check_room();
  CHECK(w.told.admissions == 1);
  CHECK(s.known == 2);
  CHECK(s.resident == 1);
  CHECK(s.failures == 0);
  CHECK(s.shelved == 1);
  CHECK(s.building == 0);
  CHECK(s.waiting == 0);
  CHECK(s.host_bytes == 0);
  CHECK(s.reserved_clusters == 0);
  CHECK(s.reservations_taken == 1);
  CHECK(s.rebuilds_refused == 0);  // it was refused with no reservation of its own left
  CHECK(s.evicted == 0);
  CHECK(w.placements.stats().mesh_starved == 1);
  CHECK(w.placements.stats().mesh_waiting == 1);
  CHECK(w.placements.stats().mesh_yielded == 0);
  CHECK(w.draws(1));
  CHECK_FALSE(w.draws(0));
  REQUIRE(w.told.held.size() == 1);  // last: every account above is read whatever the room holds
  CHECK(w.told.held[0].path.find("rock_1_0") != std::string::npos);
  CHECK(s.clusters == w.told.held[0].clusters);

  w.told.room = 2 * sizes.most;
  w.builds.hold(0, 0);
  w.commit(0.6);
  REQUIRE(w.builds.in_flight(0, 0));
  REQUIRE(w.builds.land(0, 0));
  w.commit(0.6);
  w.check_room();
  CHECK(w.told.held.size() == 2);
  CHECK(s.resident == 2);
  CHECK(s.shelved == 0);
  CHECK(s.waiting == 0);
  CHECK(s.host_bytes == 0);
  CHECK(w.draws(0));
  CHECK(w.draws(1));
  CHECK(s.failures == 0);
}

}  // namespace

// T228 (world.md, "A withheld mesh is let go and built again", R218's rule): a reservation taken
// from a build really in flight, **the build landing after its room was given away and filled**.
// The farther rock, (0, 0)'s, is shelved with the room shut; the room opens for one rock as the
// walker reaches (1, 0)'s side, whose rock is on its first build, so the farther rock is built
// again under a reservation. The nearer one lands, is refused for that reservation, takes it while
// the farther build is held open, and goes in. Then the farther build lands.
//
// What makes it fail: without the taking (`release_farther_reservation` out of the loop in
// `PlacementTiles::admit_meshes`) the nearer rock never goes in; if the taking shelved a mesh
// still building (its test for a collected, built mesh gone) the counts read one shelved, with
// its build in flight; if a budgeted commit sent a built mesh to the sink without asking the room
// (`room_for` before the admission in `TileMeshes::admit`; asked in no commit at all, the shut room
// already lets the rock in and the case stops at its set-up) the nearer rock goes in with nothing
// taken, and the landed one's records are then written over its own; and if a refused one were not
// withheld the case stops at its set-up, with nothing shelved.
TEST_CASE("tile meshes: a build whose room was taken and filled lands, and is shelved") {
  test::TempDir tmp{"engine_world_tile_meshes_held_after"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(sizes.least > 0);
  REQUIRE(2 * sizes.least > sizes.most + sizes.most / 2);  // one rock at a time
  HeldWorld w(scene, sizes);
  const TileMeshStats& s = w.stats();
  w.commit(0.0, 0);  // whole, shut, at (0, 0)'s centre: its rock alone is known, and shelved
  w.commit(0.0, 0);
  REQUIRE(s.known == 1);
  REQUIRE(s.shelved == 1);

  w.told.most = ~0u;
  w.builds.hold(1, 0);
  w.builds.hold(0, 0);
  w.commit(0.6);  // (1, 0)'s first build is running; (0, 0)'s rock is built again behind it
  REQUIRE(w.builds.in_flight(1, 0));
  REQUIRE(s.rebuilds == 1);
  REQUIRE(s.building == 2);
  REQUIRE(s.reserved_clusters != 0);
  w.builds.open(1, 0);
  REQUIRE(w.builds.in_flight(0, 0));  // on the one worker: the nearer rock's build is over

  w.commit(0.6);  // the nearer rock takes the reservation and the room, the farther one in flight
  w.check_room();
  CHECK(s.reservations_taken == 1);
  CHECK(s.reserved_clusters == 0);
  CHECK(s.building == 1);  // it keeps its build, and loses only the room
  CHECK(s.shelved == 0);
  CHECK(s.waiting == 0);
  CHECK(s.resident == 1);
  CHECK(w.told.admissions == 1);
  CHECK(w.draws(1));

  REQUIRE(w.builds.land(0, 0));
  w.commit(0.6);  // collected, refused and shelved, in one commit
  CHECK(s.builds == 3);
  check_landed_and_shelved(w, sizes);
}

// T228: the other order, **the build landing before the room it lost is filled**. Both rocks are
// shelved with the room shut, and the room opens with the walker on (0, 0)'s side, so that rock is
// built again; the walker steps to (1, 0)'s side, whose rock takes the reservation from the build
// in flight and is itself built again, behind it. The farther build lands with nothing in the room
// at all: the room is the nearer rock's, which is still being built, and the landed one stays out
// of it.
//
// What makes it fail: the same taking out of the loop; and a budgeted commit that sends a built
// mesh to the sink without asking the room (`room_for` before the admission in
// `TileMeshes::admit`), which lets the landed rock into the empty room, and the nearer one's
// records then over its own.
TEST_CASE("tile meshes: a build whose room was taken lands before it is filled, and is shelved") {
  test::TempDir tmp{"engine_world_tile_meshes_held_before"};
  const renderer::SceneData scene = scene_of(tmp, R"({"reach":4,"n":10})");
  const RockSizes sizes = rock_sizes(scene);
  REQUIRE(sizes.least > 0);
  REQUIRE(2 * sizes.least > sizes.most + sizes.most / 2);  // one rock at a time
  HeldWorld w(scene, sizes);
  const TileMeshStats& s = w.stats();
  w.commit(0.4, 0);  // whole and shut: both shelved
  w.commit(0.4, 0);
  REQUIRE(s.known == 2);
  REQUIRE(s.shelved == 2);

  w.told.most = ~0u;
  w.builds.hold(0, 0);
  w.builds.hold(1, 0);
  w.commit(0.4);
  REQUIRE(s.rebuilds == 1);
  REQUIRE(w.builds.in_flight(0, 0));

  w.commit(0.6);  // the nearer rock takes the reservation, and is built again under its own
  w.check_room();
  CHECK(s.reservations_taken == 1);
  CHECK(s.building == 2);
  CHECK(s.shelved == 0);
  const u64 reserved = s.reserved_clusters;
  CHECK(reserved != 0);
  REQUIRE(s.rebuilds == 2);  // else the wait below is for a build nobody started

  w.builds.open(0, 0);
  REQUIRE(w.builds.in_flight(1, 0));  // on the one worker: the farther rock's build is over
  w.commit(0.6);
  CHECK(w.told.admissions == 0);  // an empty room, and not the landed rock's
  CHECK(s.resident == 0);
  CHECK(s.building == 1);
  CHECK(s.shelved == 1);
  CHECK(s.waiting == 0);
  CHECK(s.host_bytes == 0);
  CHECK(s.reserved_clusters == reserved);  // and it took nothing back from the nearer one
  CHECK(s.reservations_taken == 1);
  CHECK(w.placements.stats().mesh_waiting == 2);
  CHECK(w.placements.stats().mesh_starved == 1);

  REQUIRE(w.builds.land(1, 0));
  w.commit(0.6);
  CHECK(s.builds == 4);
  CHECK(s.clusters == reserved);  // the room the nearer rock had been given, and no more
  check_landed_and_shelved(w, sizes);
}
