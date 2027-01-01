// A glTF in parts loads into the container the content build writes for it (geometry.md, "Part
// borders: locked where two parts meet"; roadmap G346). The renderer's load and `engine-content
// build` share one cache entry under one key, so a rule only one of them applied would be served
// to the other: the load fills an empty cache here, and its entry is compared with the content
// build's own. CPU only, no device.
#include <core/jobs/job_system.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <open_border_module.h>
#include <part_border_wall.h>
#include <string>

using namespace engine;
using namespace engine::renderer;

TEST_CASE("part borders at load: a miss writes the container the content build writes") {
  const test::TempDir tmp("renderer_part_borders");
  REQUIRE(tmp.ok());
  test::PartBorderWallOptions options;
  options.materials = 3;
  options.stepped = true;
  options.split = true;
  test::PartBorderWall wall = test::make_part_border_wall(options);
  test::add_closed_boards(wall);
  const std::string path = test::write_part_border_gltf(wall, tmp.path(), "wall", 2);
  REQUIRE(!path.empty());

  // As both hosts build it when nobody says, with the borders held in both, with the closed parts
  // bounded in both (G351), and with the two together. One cache for them all: each load misses
  // because its key is another.
  for (const u32 asked : {0u, 1u, 2u, 3u}) {
    const bool held = (asked & 1u) != 0;
    const bool bounded = (asked & 2u) != 0;
    CAPTURE(held);
    CAPTURE(bounded);
    SceneDesc desc;
    desc.ddc = tmp.file("ddc");
    desc.cache = true;
    if (held) desc.lod.part_borders = true;
    if (bounded) desc.lod.bound_closed_parts = true;
    desc.meshes.push_back(path);
    desc.instances.push_back(SceneInstance{0, Transform3::identity()});
    SceneData scene;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, scene, error), error);
    REQUIRE(scene.sources.size() == 1);
    REQUIRE(std::string(scene.sources[0].cache) == "miss");
    geometry::ClusterFileData loaded;
    REQUIRE_MESSAGE(geometry::read_cluster_file(scene.sources[0].container, loaded, &error), error);

    content_build::MeshOptions mesh_options;
    if (held) mesh_options.part_borders = true;
    if (bounded) mesh_options.bound_closed_parts = true;
    u64 source_hash = 0;
    REQUIRE_MESSAGE(content_build::source_hash_of(path, mesh_options, source_hash, &error), error);
    const u64 key = content_build::mesh_build_key(path, source_hash, mesh_options);
    const std::string output = tmp.file("built.clusters");
    jobs::JobSystem pool(content_build::job_config(1));
    content_build::BuildResult result;
    content_build::Diagnostic diagnostic;
    const bool ok = content_build::build_one(path, output, mesh_options, false, &pool, source_hash,
                                             key, result, diagnostic);
    REQUIRE_MESSAGE(ok, diagnostic.message);
    // The two opaque parts', the third being masked, and none that was not asked for.
    CHECK((result.part_borders.positions > 0) == held);
    CHECK(result.loose_islands.closed_parts == (bounded ? test::k_wall_boards : 0u));
    geometry::ClusterFileData built;
    REQUIRE_MESSAGE(geometry::read_cluster_file(output, built, &error), error);

    CHECK(loaded.build_key == built.build_key);
    loaded.source_path = built.source_path;
    CHECK(geometry::cluster_file_hash(loaded) == geometry::cluster_file_hash(built));
  }
}

// A terrain is built from its own grid and never as an import, so the question an import is asked
// does not move its key (`load_terrain`), as it does not move a generated mesh's (domain/assets'
// "a generated mesh's key does not move for the borders an import holds"): the second load reads
// the first one's entry.
TEST_CASE("part borders at load: a terrain's entry does not move for the borders an import holds") {
  const test::TempDir tmp("renderer_part_borders_terrain");
  REQUIRE(tmp.ok());
  geometry::ClusterLodOptions held;
  held.part_borders = true;
  // The cache's key itself moves for it: what the load has to leave out.
  REQUIRE(geometry::cluster_cache_key(1, held, false, 0) !=
          geometry::cluster_cache_key(1, geometry::ClusterLodOptions{}, false, 0));
  std::string entry;
  for (const bool asked : {false, true}) {
    CAPTURE(asked);
    SceneDesc desc;
    desc.terrain.enabled = true;
    desc.terrain.size = 17;
    desc.terrain.extent = 16.0f;
    desc.terrain.dune_height = 0.0f;
    desc.ddc = tmp.file("ddc");
    desc.cache = true;
    desc.lod.part_borders = asked;
    desc.meshes.push_back("");
    SceneData scene;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, scene, error), error);
    REQUIRE(scene.sources.size() == 1);
    CHECK(std::string(scene.sources[0].cache) == (asked ? "hit" : "miss"));
    if (!asked) entry = scene.sources[0].container;
    CHECK(scene.sources[0].container == entry);
  }
}

// The same for the open borders a glTF asks to have held (geometry.md, "A module's open borders,
// held when its file asks"; roadmap G348): the load reads the node's word as the build does.
TEST_CASE("open borders at load: a miss writes the container the content build writes") {
  const test::TempDir tmp("renderer_open_borders");
  REQUIRE(tmp.ok());
  test::OpenBorderModuleOptions options;
  options.split = true;
  const std::string path = test::write_part_border_gltf(
      test::make_open_border_module(options), tmp.path(), "module", ~0u, "{\"hold_borders\":true}");
  REQUIRE(!path.empty());

  SceneDesc desc;
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.meshes.push_back(path);
  desc.instances.push_back(SceneInstance{0, Transform3::identity()});
  SceneData scene;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, scene, error), error);
  REQUIRE(scene.sources.size() == 1);
  REQUIRE(std::string(scene.sources[0].cache) == "miss");
  geometry::ClusterFileData loaded;
  REQUIRE_MESSAGE(geometry::read_cluster_file(scene.sources[0].container, loaded, &error), error);
  const test::OpenBorderReport report = test::check_open_borders(loaded.mesh);
  REQUIRE(report.edges == test::module_outline_edges(options));
  CHECK(report.cuts_short == 0);

  const content_build::MeshOptions mesh_options;
  u64 source_hash = 0;
  REQUIRE_MESSAGE(content_build::source_hash_of(path, mesh_options, source_hash, &error), error);
  const u64 key = content_build::mesh_build_key(path, source_hash, mesh_options);
  const std::string output = tmp.file("built.clusters");
  jobs::JobSystem pool(content_build::job_config(1));
  content_build::BuildResult result;
  content_build::Diagnostic diagnostic;
  const bool ok = content_build::build_one(path, output, mesh_options, false, &pool, source_hash,
                                           key, result, diagnostic);
  REQUIRE_MESSAGE(ok, diagnostic.message);
  REQUIRE(result.held_borders.edges > 0);
  geometry::ClusterFileData built;
  REQUIRE_MESSAGE(geometry::read_cluster_file(output, built, &error), error);

  CHECK(loaded.build_key == built.build_key);
  loaded.source_path = built.source_path;
  CHECK(geometry::cluster_file_hash(loaded) == geometry::cluster_file_hash(built));
}
