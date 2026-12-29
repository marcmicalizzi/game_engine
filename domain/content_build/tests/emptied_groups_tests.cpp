// An import says when a group of it came back from the simplifier with no triangle and is drawn at
// every distance (geometry.md, "A group simplified to nothing"; roadmap G353): one line that names
// the mesh and counts those groups alone, and none for a mesh without one. CPU only.
#include <core/jobs/job_system.h>
#include <core/log/log.h>
#include <domain/content_build/content_build.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <part_border_wall.h>
#include <string>
#include <string_view>

using namespace engine;

namespace {

// The studs of domain/geometry's emptied_groups_tests.cpp, which says why the sloppy simplifier
// returns nothing for them: 40 in a row 10 m apart, about 6 cm wide, each every other face of an
// octahedron. The whole row is one group.
test::PartBorderWall make_studs() {
  constexpr f32 half = 2.0f / 64.0f;
  constexpr u32 faces[4][3] = {{0, 2, 4}, {0, 3, 5}, {1, 2, 5}, {1, 3, 4}};
  test::PartBorderWall out;
  for (u32 s = 0; s < 40; ++s) {
    const u32 base = out.positions.size();
    const f32 x = 10.0f * static_cast<f32>(s);
    for (const Vec3& p : {Vec3{x + half, 0, 0}, Vec3{x - half, 0, 0}, Vec3{x, half, 0},
                          Vec3{x, -half, 0}, Vec3{x, 0, half}, Vec3{x, 0, -half}}) {
      out.positions.push_back(p);
      out.uvs.push_back(Vec2{p.x, p.y + p.z});
    }
    for (const auto& face : faces) {
      for (const u32 corner : face)
        out.indices.push_back(base + corner);
    }
  }
  out.parts.push_back(test::PartBorderWallPart{0, out.indices.size()});
  return out;
}

struct EmptiedLines final : log::Sink {
  u32 lines = 0;
  u64 groups = 0;
  std::string path;
  void write(const log::Record& record) override {
    if (record.message.find("came back empty") == std::string_view::npos) return;
    ++lines;
    for (const log::Field& field : record.fields) {
      if (field.key == "path") path = std::string(field.string());
      if (field.key == "groups") groups = field.value.u;
    }
  }
};

}  // namespace

TEST_CASE("content_build: an import names the mesh whose groups came back empty") {
  const test::TempDir tmp("emptied_import");
  REQUIRE(tmp.ok());
  const std::string studs = test::write_part_border_gltf(make_studs(), tmp.path(), "studs");
  const std::string wall = test::write_part_border_gltf(
      test::make_part_border_wall(test::PartBorderWallOptions{}), tmp.path(), "wall");
  REQUIRE(!studs.empty());
  REQUIRE(!wall.empty());
  jobs::JobSystem pool(content_build::job_config(1));
  for (const std::string& input : {studs, wall}) {
    CAPTURE(input);
    // With the island rule on, the studs would be thinned as islands and never come back empty.
    content_build::MeshOptions options;
    options.loose_islands = false;
    std::string message;
    u64 source_hash = 0;
    REQUIRE_MESSAGE(content_build::source_hash_of(input, options, source_hash, &message), message);
    const u64 key = content_build::mesh_build_key(input, source_hash, options);
    content_build::BuildResult result;
    content_build::Diagnostic error;
    EmptiedLines seen;
    log::add_sink(&seen);
    const bool ok = content_build::build_one(input, tmp.file("out.clusters"), options, false, &pool,
                                             source_hash, key, result, error);
    log::flush();
    log::remove_sink(&seen);
    REQUIRE_MESSAGE(ok, error.message);
    const bool emptied = input == studs;
    REQUIRE((result.loose_islands.emptied > 0) == emptied);
    CHECK(seen.lines == (emptied ? 1u : 0u));
    CHECK(seen.groups == result.loose_islands.emptied);
    CHECK(seen.path == (emptied ? input : std::string()));
  }
}
