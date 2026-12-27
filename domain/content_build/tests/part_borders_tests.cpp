// An import holds the borders its parts share (geometry.md, "Part borders: locked where two parts
// meet"; roadmap G346), from the glTF to the container: the wall geometry's own tests build part
// by part goes through the content build here, on one thread and on many. CPU only.
#include <core/jobs/job_system.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <part_border_wall.h>
#include <string>

using namespace engine;

namespace {

struct Import {
  content_build::BuildResult result;
  geometry::ClusterFileData data;
};

void import_wall(const std::string& input, const std::string& output, bool part_borders,
                 u32 workers, Import& out, bool bound_closed_parts = false) {
  content_build::MeshOptions options;
  options.part_borders = part_borders;
  options.bound_closed_parts = bound_closed_parts;
  std::string message;
  u64 source_hash = 0;
  REQUIRE_MESSAGE(content_build::source_hash_of(input, source_hash, &message), message);
  const u64 key = content_build::mesh_build_key(input, source_hash, options);
  jobs::JobSystem pool(content_build::job_config(workers));
  content_build::Diagnostic error;
  const bool ok = content_build::build_one(input, output, options, false, &pool, source_hash, key,
                                           out.result, error);
  REQUIRE_MESSAGE(ok, error.message);
  REQUIRE_MESSAGE(geometry::read_cluster_file(output, out.data, &message), message);
}

// Whether two containers differ in nothing but the build key section 15 records.
bool same_but_for_the_key(const geometry::ClusterFileData& a, geometry::ClusterFileData& b) {
  b.build_key = a.build_key;
  return geometry::cluster_file_hash(a) == geometry::cluster_file_hash(b);
}

}  // namespace

TEST_CASE("content_build: an import's parts meet at every pair of levels, on any thread count") {
  const test::TempDir tmp("part_borders_import");
  REQUIRE(tmp.ok());
  test::PartBorderWallOptions options;
  options.materials = 3;
  options.stepped = true;
  options.split = true;
  options.boxes = true;
  const test::PartBorderWall wall = test::make_part_border_wall(options);
  const u32 parts = wall.parts.size();
  const std::string path = test::write_part_border_gltf(wall, tmp.path(), "wall");
  REQUIRE(!path.empty());

  Import held;
  import_wall(path, tmp.file("one.clusters"), true, 1, held);
  CHECK(held.result.part_borders.positions > 0);
  // The parts have UVs of their own, so every shared point is two vertices or three.
  CHECK(held.result.part_borders.vertices >= 2 * held.result.part_borders.positions);
  CHECK(held.result.coarsest_triangles > 0);
  CHECK(held.result.coarsest_triangles < held.result.triangles);
  for (const u32 workers : {2u, 8u}) {
    CAPTURE(workers);
    Import other;
    import_wall(path, tmp.file("many.clusters"), true, workers, other);
    CHECK(other.result.hash == held.result.hash);
    CHECK(other.result.loose_islands.emptied == held.result.loose_islands.emptied);
  }

  // One material a part, so the container's own map says which part a cluster is.
  const test::PartBorderReport report =
      test::check_part_borders(held.data.mesh, held.data.cluster_material, parts);
  REQUIRE(report.edges > 0);
  CHECK(report.cuts_short == 0);
  CHECK(report.groups_short == 0);

  Import before;
  import_wall(path, tmp.file("before.clusters"), false, 1, before);
  CHECK(before.result.part_borders.positions == 0);
  CHECK(before.data.build_key != held.data.build_key);
  CHECK(test::check_part_borders(before.data.mesh, before.data.cluster_material, parts).cuts_short >
        0);
}

// The import says that its locks are an import's, and the builder then holds a part's neighbours to
// what its finished groups draw as well. Without that word this container is open at a few cuts.
TEST_CASE("content_build: a closed solid of three materials is imported closed at every cut") {
  const test::TempDir tmp("part_borders_closed");
  REQUIRE(tmp.ok());
  const test::PartBorderWall slab = test::make_closed_slab(3, 1);
  const std::string path = test::write_part_border_gltf(slab, tmp.path(), "slab");
  REQUIRE(!path.empty());
  Import held;
  import_wall(path, tmp.file("held.clusters"), true, 2, held);
  const test::ClosedReport report =
      test::check_closed(held.data.mesh, held.data.cluster_material, slab.parts.size());
  REQUIRE(report.fewest_leaves > 16);
  REQUIRE(report.terminal_below > 0);
  CHECK(report.cuts_open == 0);
  // The bytes, so that every toolchain is held to what the finished groups hold: the container
  // without its source's path, which is this case's scratch, and without the build key.
  held.data.source_path.clear();
  held.data.build_key = 0;
  const u64 hash = geometry::cluster_file_hash(held.data);
  const u32 clusters = held.data.mesh.mesh.clusters.size();
  MESSAGE("the imported slab: " << clusters << " clusters, "
                                << held.result.loose_islands.emptied
                                << " groups simplified to nothing, hash " << hash);
  CHECK(clusters == 469);
  CHECK(hash == 12945556119604217550ull);  // taken on MSVC, 2026-12-27
}

TEST_CASE("content_build: a mesh of one part is the container it was but for its key") {
  const test::TempDir tmp("part_borders_one");
  REQUIRE(tmp.ok());
  test::PartBorderWallOptions options;
  options.materials = 1;
  const std::string path =
      test::write_part_border_gltf(test::make_part_border_wall(options), tmp.path(), "wall");
  REQUIRE(!path.empty());
  Import held;
  Import before;
  import_wall(path, tmp.file("held.clusters"), true, 1, held);
  import_wall(path, tmp.file("before.clusters"), false, 1, before);
  CHECK(held.result.part_borders.positions == 0);
  CHECK(held.data.build_key != before.data.build_key);
  CHECK(same_but_for_the_key(held.data, before.data));
}

TEST_CASE("content_build: an alpha-tested part gives no border and takes no lock") {
  const test::TempDir tmp("part_borders_masked");
  REQUIRE(tmp.ok());
  const test::PartBorderWall wall = test::make_part_border_wall(test::PartBorderWallOptions{});
  const std::string path = test::write_part_border_gltf(wall, tmp.path(), "wall", 1);
  REQUIRE(!path.empty());
  Import held;
  Import before;
  import_wall(path, tmp.file("held.clusters"), true, 1, held);
  import_wall(path, tmp.file("before.clusters"), false, 1, before);
  CHECK(held.result.part_borders.positions == 0);
  CHECK(same_but_for_the_key(held.data, before.data));
}

// The two things an import can be asked for, alone and together (G346 and G351; geometry.md, "A
// closed part stays inside its group's box"): neither takes anything from the other.
TEST_CASE(
    "content_build: an import holds its borders and bounds its closed parts, as it is asked") {
  const test::TempDir tmp("part_borders_and_boards");
  REQUIRE(tmp.ok());
  test::PartBorderWallOptions options;
  options.split = true;
  test::PartBorderWall wall = test::make_part_border_wall(options);
  test::add_closed_boards(wall);
  const u32 parts = wall.parts.size();
  const u32 boards = parts - 1;
  const std::string path = test::write_part_border_gltf(wall, tmp.path(), "wall");
  REQUIRE(!path.empty());

  Vector<u64> keys;
  for (const u32 asked : {0u, 1u, 2u, 3u}) {
    const bool borders = (asked & 1u) != 0;
    const bool bounded = (asked & 2u) != 0;
    CAPTURE(borders);
    CAPTURE(bounded);
    Import built;
    import_wall(path, tmp.file("wall.clusters"), borders, 1, built, bounded);
    const f64 outside =
        test::outside_its_box(wall, boards, built.data.mesh.mesh, built.data.cluster_material);
    const test::PartBorderReport report =
        test::check_part_borders(built.data.mesh, built.data.cluster_material, parts);
    MESSAGE("borders " << borders << ", bounded " << bounded << ": " << report.cuts_short << " of "
                       << report.cuts << " cuts short, the boards " << outside
                       << " outside their box");
    REQUIRE(report.edges > 0);
    REQUIRE(built.result.loose_islands.by_islands > 0);
    CHECK((built.result.part_borders.positions > 0) == borders);
    CHECK((report.cuts_short == 0) == borders);
    CHECK(built.result.loose_islands.closed_parts == (bounded ? test::k_wall_boards : 0u));
    CHECK((built.result.loose_islands.closed_grown > 0) == bounded);
    // Asked or not: every part is held to its primitive's box (G355), a closed one to its group's.
    CHECK(outside == 0.0);
    for (const u64 key : keys)
      CHECK(key != built.data.build_key);
    keys.push_back(built.data.build_key);
    if (asked != 3) continue;
    Import again;
    import_wall(path, tmp.file("again.clusters"), borders, 8, again, bounded);
    CHECK(again.result.hash == built.result.hash);
  }
}
