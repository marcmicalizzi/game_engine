// An import holds the open borders its file asks for (geometry.md, "A module's open borders, held
// when its file asks"; roadmap G348), from the glTF's `extras` to the container: the module
// geometry's own tests build part by part goes through the content build here. CPU only.
#include <core/jobs/job_system.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <open_border_module.h>
#include <string>

using namespace engine;

namespace {

struct Import {
  content_build::BuildResult result;
  geometry::ClusterFileData data;
  u64 source_hash = 0;
};

void import_module(const std::string& input, const std::string& output, bool hold_borders,
                   u32 workers, Import& out) {
  content_build::MeshOptions options;
  options.hold_borders = hold_borders;
  std::string message;
  REQUIRE_MESSAGE(content_build::source_hash_of(input, options, out.source_hash, &message),
                  message);
  const u64 key = content_build::mesh_build_key(input, out.source_hash, options);
  jobs::JobSystem pool(content_build::job_config(workers));
  content_build::Diagnostic error;
  const bool ok = content_build::build_one(input, output, options, false, &pool, out.source_hash,
                                           key, out.result, error);
  REQUIRE_MESSAGE(ok, error.message);
  REQUIRE_MESSAGE(geometry::read_cluster_file(output, out.data, &message), message);
}

// Whether two containers differ in nothing but what section 15 records of their source: its path,
// its hash and the build key. Two glTFs whose only difference is a node's `extras` are two sources.
bool same_but_for_the_source(const geometry::ClusterFileData& a, geometry::ClusterFileData b) {
  b.source_path = a.source_path;
  b.source_hash = a.source_hash;
  b.build_key = a.build_key;
  return geometry::cluster_file_hash(a) == geometry::cluster_file_hash(b);
}

const char* const k_asks = "{\"hold_borders\":true}";

}  // namespace

TEST_CASE("content_build: the build key moves with --no-hold-borders and with nothing else") {
  const content_build::MeshOptions plain;
  const u64 source = 0x1234'5678'9abc'def0ull;
  CHECK(plain.hold_borders);
  content_build::MeshOptions off = plain;
  off.hold_borders = false;
  CHECK(content_build::build_key_of(source, off) != content_build::build_key_of(source, plain));
  content_build::MeshOptions no_morph = plain;
  no_morph.morph = false;
  content_build::MeshOptions neither = no_morph;
  neither.hold_borders = false;
  CHECK(content_build::build_key_of(source, off) != content_build::build_key_of(source, no_morph));
  CHECK(content_build::build_key_of(source, neither) !=
        content_build::build_key_of(source, no_morph));
  CHECK(content_build::build_key_of(source, neither) != content_build::build_key_of(source, off));
}

TEST_CASE("content_build: a glTF that asks has its open borders at every cut, on any threads") {
  const test::TempDir tmp("open_borders_import");
  REQUIRE(tmp.ok());
  test::OpenBorderModuleOptions options;
  options.split = true;
  const test::PartBorderWall strip = test::make_open_border_module(options);
  const u32 outline = test::module_outline_edges(options);
  const std::string asks =
      test::write_part_border_gltf(strip, tmp.path(), "asks", ~0u, k_asks);
  const std::string plain = test::write_part_border_gltf(strip, tmp.path(), "plain");
  REQUIRE(!asks.empty());
  REQUIRE(!plain.empty());

  Import held;
  import_module(asks, tmp.file("one.clusters"), true, 1, held);
  CHECK(held.result.held_borders.parts == 2);  // the one node's two primitives
  CHECK(held.result.held_borders.edges == outline);
  CHECK(held.result.held_borders.positions == outline);
  // The two materials have UVs of their own, so the weld leaves two vertices at the middle of each
  // end.
  CHECK(held.result.held_borders.vertices == outline + 2);
  CHECK(held.result.hold_borders_ignored == 0);
  const test::OpenBorderReport report = test::check_open_borders(held.data.mesh);
  REQUIRE(report.edges == outline);
  CHECK(report.cuts_short == 0);
  for (const u32 workers : {2u, 8u}) {
    CAPTURE(workers);
    Import other;
    import_module(asks, tmp.file("many.clusters"), true, workers, other);
    CHECK(other.result.hash == held.result.hash);
  }

  // The same mesh not asked: its borders move, and `--no-hold-borders` is that build.
  Import loose;
  import_module(plain, tmp.file("plain.clusters"), true, 1, loose);
  CHECK(loose.result.held_borders.parts == 0);
  CHECK(loose.result.held_borders.edges == 0);
  CHECK(test::check_open_borders(loose.data.mesh).cuts_short > 0);
  Import refused;
  import_module(asks, tmp.file("refused.clusters"), false, 1, refused);
  CHECK(refused.result.held_borders.parts == 0);
  CHECK(refused.data.build_key != held.data.build_key);
  CHECK(same_but_for_the_source(loose.data, refused.data));

  // What holding the outline costs this module at its coarsest (geometry.md, "The price": 290
  // vertices held in two pieces, so never under 286). Taken on MSVC, 2026-12-27.
  CHECK(held.result.triangles == 9216);
  CHECK(held.result.coarsest_triangles == 287);
  CHECK(loose.result.coarsest_triangles == 141);
}

TEST_CASE("content_build: a closed mesh that asks is the container it is without") {
  const test::TempDir tmp("open_borders_closed");
  REQUIRE(tmp.ok());
  test::OpenBorderModuleOptions options;
  options.materials = 1;
  options.closed = true;
  const test::PartBorderWall solid = test::make_open_border_module(options);
  const std::string asks = test::write_part_border_gltf(solid, tmp.path(), "asks", ~0u, k_asks);
  const std::string plain = test::write_part_border_gltf(solid, tmp.path(), "plain");
  REQUIRE(!asks.empty());
  REQUIRE(!plain.empty());
  Import held;
  Import loose;
  import_module(asks, tmp.file("held.clusters"), true, 1, held);
  import_module(plain, tmp.file("plain.clusters"), true, 1, loose);
  CHECK(held.result.held_borders.parts == 1);
  CHECK(held.result.held_borders.edges == 0);
  CHECK(same_but_for_the_source(loose.data, held.data));
}

TEST_CASE("content_build: a hold_borders of another kind is counted and builds what none builds") {
  const test::TempDir tmp("open_borders_kind");
  REQUIRE(tmp.ok());
  const test::PartBorderWall strip =
      test::make_open_border_module(test::OpenBorderModuleOptions{});
  const std::string wrong =
      test::write_part_border_gltf(strip, tmp.path(), "wrong", ~0u, "{\"hold_borders\":\"yes\"}");
  const std::string plain = test::write_part_border_gltf(strip, tmp.path(), "plain");
  REQUIRE(!wrong.empty());
  REQUIRE(!plain.empty());
  Import ignored;
  Import loose;
  import_module(wrong, tmp.file("wrong.clusters"), true, 1, ignored);
  import_module(plain, tmp.file("plain.clusters"), true, 1, loose);
  CHECK(ignored.result.hold_borders_ignored == 1);
  CHECK(ignored.result.held_borders.parts == 0);
  CHECK(loose.result.hold_borders_ignored == 0);
  CHECK(same_but_for_the_source(loose.data, ignored.data));
}
