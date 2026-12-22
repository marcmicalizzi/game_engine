// A water body over a scene's marked meshes (T410; water.md, "The depth map"; renderer.md, "A mesh
// that is ground"): the bottom under a pool is the modelled basin and not the terrain beneath it or
// the deck above it, its bank is the basin's own, and the step a body asks with is the height it
// reads banks to. Scene files and glTF meshes written at test time over a flat terrain of this
// test's own; no device.
#include <core/math/world.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>
#include <systems/water/water.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A flat terrain at the entry's dune height.
struct Flat {
  f32 level = 0.0f;
};
f32 flat_height(const void* state, f32, f32) noexcept {
  return static_cast<const Flat*>(state)->level;
}
void flat_destroy(void* state) noexcept { delete static_cast<Flat*>(state); }
constexpr scene_gen::GroundOps k_flat_ops{.destroy = &flat_destroy, .height = &flat_height};
bool flat_make(const scene::Terrain& entry, const scene_gen::Context&,
               scene_gen::GroundProvider& out, std::string*) {
  out = scene_gen::GroundProvider(&k_flat_ops, new Flat{entry.dune_height});
  return true;
}
constexpr scene_gen::GroundProviderDesc k_flat{.name = "water-mesh-ground-flat",
                                               .make = &flat_make};
const scene_gen::Registrar k_flat_registrar{k_flat};

// A rectangle from (x0, -50) to (x1, 50) at height 0, facing up, as `name`.gltf.
void write_rectangle(const test::TempDir& tmp, const std::string& name, f32 x0, f32 x1) {
  const f32 values[24] = {x0, 0, -50, x0, 0, 50, x1, 0, 50, x1, 0, -50,
                          0,  1, 0,   0,  1, 0,  0,  1, 0,  0,  1, 0};
  const u32 indices[6] = {0, 1, 2, 0, 2, 3};
  std::string bin(reinterpret_cast<const char*>(values), sizeof(values));
  bin.append(reinterpret_cast<const char*>(indices), sizeof(indices));
  const std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2}]}],)"
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[)" +
      std::to_string(x0) + ",0,-50],\"max\":[" + std::to_string(x1) +
      R"(,0,50]},{"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5125,"count":6,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":96,"byteLength":24}],"buffers":[{"uri":")" +
      name + R"(.bin","byteLength":120}]})";
  REQUIRE(write_text(tmp.file(name + ".bin"), bin));
  REQUIRE(write_text(tmp.file(name + ".gltf"), json));
}

// A pool of 6 m radius at 4 m over a terrain at 0, in a basin whose floor is at 2 m and whose bank,
// from x 3, is at 5.5 m, under a deck at 20 m.
std::string scene_text(bool marked) {
  const std::string mark = marked ? R"(,"ground":true)" : "";
  return R"({"format":"engine.scene.v1","name":"basin","meshes":[)"
         R"({"name":"floor","path":"floor.gltf")" +
         mark + R"(},{"name":"bank","path":"bank.gltf")" + mark +
         R"(},{"name":"deck","path":"deck.gltf")" + mark +
         R"(}],"instances":[{"mesh":0,"translation":[0,2,0]},)"
         R"({"mesh":1,"translation":[0,5.5,0]},{"mesh":2,"translation":[0,20,0]}],)"
         R"("terrain":{"size":17,"extent":40,"dune_height":0,"provider":"water-mesh-ground-flat"},)"
         R"("water":[{"name":"pool","level_m":4,"wind_follow":false,)"
         R"("shape":{"circle":{"center":[0,0,0],"radius_m":6}}}]})";
}

const SceneWaterDepth* pool_depth(const SceneDesc& desc) {
  for (const SceneMeshInfo& info : desc.mesh_info) {
    if (info.water.has_value()) return &info.water->depth;
  }
  return nullptr;
}

}  // namespace

TEST_CASE("water: the bottom of a pool in a marked basin is the basin") {
  const test::TempDir tmp("water_mesh_ground");
  REQUIRE(tmp.ok());
  write_rectangle(tmp, "floor", -50.0f, 3.0f);
  write_rectangle(tmp, "bank", 3.0f, 50.0f);
  write_rectangle(tmp, "deck", -50.0f, 50.0f);
  const std::string path = tmp.file("scene.json");
  std::string error;
  REQUIRE(write_text(path, scene_text(true)));
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  const TerrainSampler sampler(desc.terrain);
  REQUIRE(sampler.ok());
  REQUIRE(sampler.height(0.0f, 0.0f) == 0.0f);
  const SceneWaterDepth* depth = pool_depth(desc);
  REQUIRE(depth != nullptr);
  REQUIRE(depth->size > 0u);
  CHECK(depth->depth_max == doctest::Approx(2.0f));  // 4 with the terrain; 0 under the deck
  CHECK(depth->bank_max == doctest::Approx(1.5f));
  // Unmarked, the pool is over the terrain alone and has no bank.
  REQUIRE(write_text(path, scene_text(false)));
  SceneDesc plain;
  REQUIRE_MESSAGE(read_scene_file(path, plain, error), error);
  const SceneWaterDepth* over = pool_depth(plain);
  REQUIRE(over != nullptr);
  CHECK(over->depth_max == doctest::Approx(4.0f));
  CHECK(over->bank_max == 0.0f);
}

TEST_CASE("water: the step a body asks its ground with is the height it reads banks to") {
  water::Body pool;
  pool.level_m = 4.0;
  pool.radius_m = 20.0f;
  CHECK(water::ground_step_m(pool) == doctest::Approx(2.0));
  // A tide: the depth map keeps the bank to twice it and a metre.
  water::Body tidal = pool;
  tidal.open = true;
  tidal.tide_m = 3.0f;
  CHECK(water::ground_step_m(tidal) == doctest::Approx(7.0));
  // A swell: the rim is laid up to twice its height and a quarter of a metre.
  water::Body swell = pool;
  swell.open = true;
  swell.swell_height_m = 4.0f;
  swell.swell_period_s = 12.0f;
  CHECK(water::ground_step_m(swell) == doctest::Approx(8.25));
  // A grid is meshed with no rim.
  water::Body grid = pool;
  grid.grid = true;
  CHECK(water::ground_step_m(grid) == doctest::Approx(2.0));
}
