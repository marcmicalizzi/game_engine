// Counts a file states that size an allocation (T187, from T13's reading,
// docs/experiments/fuzzing-design.md): a client names a scene to `render.load` and a camera path to
// `render.benchmark`, and each count is now refused past a stated bound, with the bound in the
// message. Each file is built as text by a function the fuzz harness can lift as a seed. And a
// description built by hand whose mesh list the GPU scene could not read (R592). CPU only.

#include <domain/geometry/cluster_file.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <fstream>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace hostile_scene {

// A scene of one scatter of `count` instances of a mesh, standing at its own height (no terrain).
std::string scatter_scene(u64 count) {
  return R"({"format":"engine.scene.v1","name":"hostile",)"
         R"("meshes":[{"name":"m","path":"m.clusters"}],)"
         R"("scatters":[{"mesh":0,"name":"many","center":[0,0,0],"radius_max":10,"count":)" +
         std::to_string(count) + R"(,"seed":1,"ground":false}]})";
}

// One more instance than a scene can ever draw: the visibility id holds 2^24 (instance, cluster)
// pairs (`k_max_pairs`), and every instance is at least one. Before the bound the read pushed
// each one (about 2.5 GB in a debug build) and the GPU scene refused the scene later.
std::string scatter_count_past_bound() { return scatter_scene(u64{k_max_pairs} + 1); }

// A path of two keys ten million seconds apart at 1,000 frames a second: 10^10 + 1 frames, which
// `frame_count` wrapped in `u32` and a flight reserved by.
std::string camera_path_frames_past_bound() {
  return R"({"format":"engine.camera-path.v1","fps":1000,"keys":[)"
         R"({"time":0,"position":[0,1,0],"target":[0,1,-1],"fov_deg":60},)"
         R"({"time":10000000,"position":[1,1,0],"target":[1,1,-1],"fov_deg":60}]})";
}

}  // namespace hostile_scene

namespace {

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  return static_cast<bool>(out);
}

}  // namespace

TEST_CASE(
    "hostile scene: a scatter that would place more instances than a scene draws is refused") {
  const test::TempDir tmp("renderer_hostile_scatter");
  REQUIRE(tmp.ok());
  const std::string path = tmp.file("scene.json");
  REQUIRE(write_text(path, hostile_scene::scatter_count_past_bound()));
  SceneDesc desc;
  std::string error;
  CHECK_FALSE(read_scene_file(path, desc, error));
  CHECK(error.find(std::to_string(k_max_pairs)) != std::string::npos);
  CHECK(desc.instances.size() < 2u);
}

TEST_CASE("hostile scene: a camera path whose frame count passes the bound is refused") {
  CameraPath path;
  std::string error;
  CHECK_FALSE(
      parse_camera_path(hostile_scene::camera_path_frames_past_bound(), nullptr, path, error));
  CHECK(error.find(std::to_string(k_max_camera_path_frames)) != std::string::npos);

  // The bound itself is a path: 100 s at 1,000 frames a second is 100,001 frames, one past it;
  // 99.999 s is 100,000.
  const std::string at_bound =
      R"({"format":"engine.camera-path.v1","fps":1000,"keys":[)"
      R"({"time":0,"position":[0,1,0],"target":[0,1,-1],"fov_deg":60},)"
      R"({"time":99.999,"position":[1,1,0],"target":[1,1,-1],"fov_deg":60}]})";
  REQUIRE_MESSAGE(parse_camera_path(at_bound, nullptr, path, error), error);
  CHECK(path.frame_count() == k_max_camera_path_frames);
}

// **The procedural heightfield beside another mesh is refused** (R592; renderer.md, "What the load
// reads"): it has no part and no material, so the scene's material upload, which asks the part of
// every cluster of every mesh, read past the end of an empty array. The premise is that lack, held
// first. The same list loads with a terrain, whose mesh brings its part.
TEST_CASE("hostile scene: the procedural heightfield beside another mesh is refused by name") {
  const test::TempDir tmp("renderer_hostile_heightfield_pair");
  REQUIRE(tmp.ok());
  std::string error;
  SceneDesc one;
  one.meshes.push_back("");
  one.instances.push_back(SceneInstance{0, Transform3::identity()});
  one.heightfield_grid = 9;
  one.cache = false;
  SceneData alone;
  REQUIRE_MESSAGE(load_scene(one, alone, error), error);
  REQUIRE_MESSAGE(alone.heightfield, "alone, it is the scene the upload makes its palette for");
  REQUIRE(alone.parts.size() == 1u);
  REQUIRE(alone.parts[0].cluster_count > 0u);
  REQUIRE_MESSAGE(alone.sources[0].part_of_cluster.empty(), "the heightfield names no part");
  REQUIRE_MESSAGE(alone.sources[0].part_material.empty(), "the heightfield names no material");

  geometry::ClusterFileData file;
  file.mesh = std::move(alone.lod);
  const std::string container = tmp.file("tile.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(container, file, &error), error);

  SceneDesc pair = one;
  pair.meshes.push_back(container);
  pair.instances.push_back(SceneInstance{1, Transform3::identity()});
  SceneData refused;
  error.clear();
  CHECK_FALSE(load_scene(pair, refused, error));
  CHECK(error ==
        "SceneDesc::meshes[0] has an empty path in a scene of 2 meshes with no terrain: that is "
        "the procedural heightfield, which has no material of its own and is drawn only as a "
        "scene's one mesh; name a file or enable the terrain");

  // The entry named is the empty one, wherever it stands in the list.
  SceneDesc last = pair;
  last.meshes[0] = container;
  last.meshes[1].clear();
  SceneData refused_last;
  error.clear();
  CHECK_FALSE(load_scene(last, refused_last, error));
  CHECK(error.find("SceneDesc::meshes[1] ") == 0u);

  // The same list with a terrain: every cluster of both meshes has a part and a part's material.
  SceneDesc ground = pair;
  ground.terrain.enabled = true;
  ground.terrain.size = 17;
  ground.terrain.extent = 16.0f;
  SceneData both;
  REQUIRE_MESSAGE(load_scene(ground, both, error), error);
  REQUIRE(both.parts.size() == 2u);
  REQUIRE(both.sources.size() == 2u);
  for (u32 m = 0; m < 2; ++m) {
    CAPTURE(m);
    const SourceMesh& source = both.sources[m];
    REQUIRE(source.part_of_cluster.size() == both.parts[m].cluster_count);
    u32 outside = 0;
    for (const u32 part : source.part_of_cluster)
      outside += part < source.part_material.size() ? 0u : 1u;
    CHECK(outside == 0u);
  }
}
