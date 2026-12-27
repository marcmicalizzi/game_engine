// How many threads a load takes (F64; renderer.md, "How many threads a load takes"): the host's
// `renderer.load.workers` sizes both pools of a scene that is read and then loaded — the one a
// placement generator is handed while the file is read, asked here as it plans for the ground and
// again as it expands, and the one the meshes load on — a count the caller names wins over it, its
// default is the pool there was before the setting, and the scene is the same bytes at any count.
// A generator and containers of the test's own, so it runs in every configuration with no device.
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_mesh_count = 6;
constexpr u32 k_placed = 200;

// The performance workers of the pool the generator was handed at each of its two asks.
u32 g_planned = 0;
u32 g_expanded = 0;

u32 handed_workers(const scene_gen::Context& context) {
  jobs::JobSystem* const pool = context.jobs();
  return pool != nullptr ? pool->worker_count(jobs::Pool::Performance) : 0;
}

// Six containers under `dir`, placed in turn along x, each placement made by a job of its own.
struct Spread {
  std::string dir;
};
bool spread_open(const JsonValue& params, const scene_gen::Context&, void** state,
                 std::string* error) {
  const JsonValue* dir = params.find("dir");
  std::string_view text;
  if (dir == nullptr || !dir->get_string(text)) {
    if (error != nullptr) *error = "load-workers-spread needs a dir";
    return false;
  }
  *state = new Spread{std::string(text)};
  return true;
}
void spread_close(void* state) noexcept { delete static_cast<Spread*>(state); }
bool spread_plan(void*, const scene_gen::Context& context, scene_gen::GroundPlan&, std::string*) {
  g_planned = handed_workers(context);
  return true;
}
bool spread_expand(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
                   std::string* error) {
  g_expanded = handed_workers(context);
  jobs::JobSystem* const pool = context.jobs();
  if (pool == nullptr) {
    if (error != nullptr) *error = "load-workers-spread was handed no pool";
    return false;
  }
  const Spread& spread = *static_cast<const Spread*>(state);
  for (u32 m = 0; m < k_mesh_count; ++m) {
    const std::string name = "m" + std::to_string(m);
    out.meshes.push_back(scene_gen::PlacementMesh{spread.dir + "/" + name + ".clusters", name});
  }
  out.instances.resize(k_placed);
  pool->parallel_for(jobs::Pool::Performance, k_placed, 1, [&out](u32 begin, u32 end) {
    for (u32 i = begin; i < end; ++i) {
      out.instances[i].mesh = i % k_mesh_count;
      out.instances[i].position = WorldPos{0.25 * static_cast<f64>(i), 0.0, 1.0};
    }
  });
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_spread{.name = "load-workers-spread",
                                                     .open = &spread_open,
                                                     .close = &spread_close,
                                                     .expand = &spread_expand,
                                                     .plan_ground = &spread_plan};
const scene_gen::Registrar k_spread_registrar{k_spread};

// `renderer.load.workers` set for a scope, and back to its default after.
struct HostSetting {
  explicit HostSetting(const char* value) {
    tunables::Tunable* t = tunables::find("renderer.load.workers");
    REQUIRE(t != nullptr);
    std::string error;
    REQUIRE_MESSAGE(t->set_from_text(value, &error), error);
  }
  ~HostSetting() {
    if (tunables::Tunable* t = tunables::find("renderer.load.workers")) t->reset();
  }
  HostSetting(const HostSetting&) = delete;
  HostSetting& operator=(const HostSetting&) = delete;
};

std::string json_path(std::string path) {
  for (char& c : path)
    if (c == '\\') c = '/';
  return path;
}

// The six containers, grids of 9 to 49 vertices a side so their loads end out of order, and the
// scene that places them.
void write_scene(const test::TempDir& tmp) {
  std::string error;
  for (u32 m = 0; m < k_mesh_count; ++m) {
    SceneDesc grid;
    grid.meshes.push_back("");
    grid.heightfield_grid = 9 + 8 * m;
    grid.cache = false;
    SceneData built;
    REQUIRE_MESSAGE(load_scene(grid, built, error), error);
    geometry::ClusterFileData file;
    file.mesh = std::move(built.lod);
    const std::string path = tmp.file("m" + std::to_string(m) + ".clusters");
    REQUIRE_MESSAGE(geometry::write_cluster_file(path, file, &error), error);
  }
  std::string dir = json_path(tmp.file("m0.clusters"));
  dir.resize(dir.rfind('/'));
  std::ofstream f(tmp.file("scene.json"), std::ios::binary);
  f << R"({"format":"engine.scene.v1","name":"load-workers","placements":[)"
    << R"({"generator":"load-workers-spread","params":{"dir":")" << dir << R"("}}],)"
    << R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0}})";
  f.close();
  REQUIRE(f.good());
}

// The scene read and loaded, the caller naming `named` workers (0: it names none).
void read_and_load(const test::TempDir& tmp, u32 named, SceneDesc& desc, SceneData& data) {
  g_planned = 0;
  g_expanded = 0;
  desc.load_jobs = named;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  desc.cache = false;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
}

// `SceneLoadReport::threads` for a pool of `workers`: they, the job system's one efficiency worker,
// which a load gives nothing to do, and the calling thread.
constexpr u32 reported(u32 workers) { return workers + 2; }

// What the upload reads of the loaded scene, hashed.
u64 scene_hash(const SceneData& data) {
  const auto bytes = [](const auto& v) {
    return hash_bytes(v.data(), v.size() * sizeof(*v.data()));
  };
  u64 h = bytes(data.lod.mesh.clusters);
  h = hash_combine(h, bytes(data.lod.mesh.vertices));
  h = hash_combine(h, bytes(data.lod.mesh.triangles));
  h = hash_combine(h, bytes(data.lod.lod));
  return hash_combine(h, bytes(data.instances));
}

}  // namespace

TEST_CASE("load workers: the host's setting sizes the read's pool and the load's") {
  const test::TempDir tmp("renderer_load_workers");
  REQUIRE(tmp.ok());
  write_scene(tmp);
  {
    // The default is the pool there was before the setting: one a performance CPU but the caller's.
    const tunables::Tunable* t = tunables::find("renderer.load.workers");
    REQUIRE(t != nullptr);
    REQUIRE(t->is_default());
    u32 every = 0;
    {
      const jobs::JobSystem pool(content_build::job_config(0));
      every = pool.worker_count(jobs::Pool::Performance);
    }
    SceneDesc desc;
    SceneData data;
    read_and_load(tmp, 0, desc, data);
    CHECK(g_planned == every);
    CHECK(g_expanded == every);
    CHECK(data.load.threads == reported(every));
  }
  for (const u32 workers : {1u, 3u}) {
    CAPTURE(workers);
    const HostSetting setting(std::to_string(workers).c_str());
    SceneDesc desc;
    SceneData data;
    read_and_load(tmp, 0, desc, data);
    CHECK(g_planned == workers);
    CHECK(g_expanded == workers);
    CHECK(data.load.threads == reported(workers));
  }
  {
    // A caller that names a count has it, in both.
    const HostSetting setting("1");
    SceneDesc desc;
    SceneData data;
    read_and_load(tmp, 2, desc, data);
    CHECK(g_planned == 2);
    CHECK(g_expanded == 2);
    CHECK(data.load.threads == reported(2));
  }
}

TEST_CASE("load workers: the scene is the same bytes at every setting") {
  const test::TempDir tmp("renderer_load_workers_bytes");
  REQUIRE(tmp.ok());
  write_scene(tmp);
  SceneDesc first;
  SceneData first_data;
  read_and_load(tmp, 0, first, first_data);
  // The placements and the terrain; the placements' meshes and the terrain's.
  REQUIRE(first.instances.size() == k_placed + 1);
  REQUIRE(first.meshes.size() == k_mesh_count + 1);
  REQUIRE(first_data.instances.size() == k_placed + 1);
  for (const char* value : {"1", "2", "5"}) {
    CAPTURE(value);
    const HostSetting setting(value);
    SceneDesc desc;
    SceneData data;
    read_and_load(tmp, 0, desc, data);
    REQUIRE(desc.instances.size() == first.instances.size());
    bool same = true;
    for (u32 i = 0; i < desc.instances.size(); ++i)
      same = same && desc.instances[i].mesh == first.instances[i].mesh &&
             desc.instances[i].origin == first.instances[i].origin;
    CHECK(same);
    CHECK(scene_hash(data) == scene_hash(first_data));
  }
}
