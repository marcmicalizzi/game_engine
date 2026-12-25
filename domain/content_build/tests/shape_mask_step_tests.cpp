// The shape mask step (shape_mask_step.h; geometry.md, "Shape masks") on an imported mesh: the
// committed L-shaped building of content/test-scenes/turned-boxes, two boxes that stand against
// each other, built as it is and built with its material asking for the masks.
#include <core/jobs/job_system.h>
#include <core/json/json_value.h>
#include <domain/content_build/content_build.h>
#include <domain/content_build/shape_mask_step.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/shape_masks.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <string>

using namespace engine;

namespace {

// Written into the material, right after its opening name.
constexpr const char* k_asks = "\"extras\": {\"shape_masks\": {\"curvature_radius_m\": 0.5, "
                               "\"openness_radius_m\": 1.0}}, ";

// The building as committed, with `insert` put into its material; empty when the source tree's
// content is not here (a test bundle that does not carry it).
std::string building(const std::string& insert) {
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/turned-boxes/l-building.gltf",
                      "content/test-scenes/turned-boxes/l-building.gltf");
  std::string text;
  if (!test::path_exists(path) || io::read_file(path, text) != io::Status::Ok) return {};
  const std::string at = "\"pbrMetallicRoughness\"";
  const std::string::size_type found = text.find(at);
  REQUIRE(found != std::string::npos);
  text.insert(found, insert);
  return text;
}

content_build::MeshTask build_into(const std::string& source, const std::string& output,
                                   const std::string& ddc) {
  content_build::ManifestEntry entry;
  entry.source = source;
  entry.output = output;
  content_build::MeshTask task;
  task.entry = &entry;
  task.ddc = &ddc;
  content_build::run_mesh_task(&task);
  task.entry = nullptr;  // it was this function's own
  return task;
}

}  // namespace

TEST_CASE("content_build G335: an imported building gets its shape masks only when it asks") {
  const std::string plain_text = building("");
  if (plain_text.empty()) {
    MESSAGE("no content/test-scenes here; skipped");
    return;
  }
  const test::TempDir tmp("content_build_shape");
  REQUIRE(tmp.ok());
  const std::string ddc = tmp.file("ddc");
  jobs::JobSystem one(content_build::job_config(1));
  jobs::JobSystem many(content_build::job_config(4));

  // As committed: no section, no file, nothing on the line.
  REQUIRE(io::write_file(tmp.file("plain.gltf"), plain_text) == io::Status::Ok);
  const content_build::MeshTask plain =
      build_into(tmp.file("plain.gltf"), tmp.file("plain.clusters"), ddc);
  REQUIRE_MESSAGE(plain.state == content_build::TaskState::Built, plain.error.message);
  content_build::ShapeMaskResult result;
  content_build::run_shape_mask_step(tmp.file("plain.clusters"), ddc, one, result);
  CHECK(result.state == content_build::ShapeMaskState::NotAsked);
  CHECK(result.path.empty());
  CHECK(content_build::shape_masks_json(result).is_null());
  CHECK_FALSE(io::exists(io::join_path(ddc, "shape")));

  // The same building asking.
  REQUIRE(io::write_file(tmp.file("asked.gltf"), building(k_asks)) == io::Status::Ok);
  const std::string container = tmp.file("asked.clusters");
  const content_build::MeshTask asked = build_into(tmp.file("asked.gltf"), container, ddc);
  REQUIRE_MESSAGE(asked.state == content_build::TaskState::Built, asked.error.message);
  content_build::run_shape_mask_step(container, ddc, one, result);
  REQUIRE_MESSAGE(result.state == content_build::ShapeMaskState::Built, result.error);
  CHECK(result.triangles == 24);
  // The boxes share one edge between four triangles, which has no one outside to turn about.
  CHECK(result.not_turning == 1);
  std::string first;
  REQUIRE(io::read_file(result.path, first) == io::Status::Ok);
  CHECK(result.bytes == first.size());
  CHECK(first.size() == sizeof(geometry::ShapeMaskFileHeader) + 4u * result.vertices);
  const JsonValue line = content_build::shape_masks_json(result);
  REQUIRE(line.find("status") != nullptr);
  CHECK(line.find("status")->as_string() == "built");

  // Again: found, not solved. In another root by four workers: the same bytes under one name.
  content_build::run_shape_mask_step(container, ddc, one, result);
  CHECK(result.state == content_build::ShapeMaskState::Skipped);
  const std::string other = tmp.file("other");
  content_build::ShapeMaskResult parallel;
  content_build::run_shape_mask_step(container, other, many, parallel);
  REQUIRE_MESSAGE(parallel.state == content_build::ShapeMaskState::Built, parallel.error);
  CHECK(parallel.key == result.key);
  std::string second;
  REQUIRE(io::read_file(parallel.path, second) == io::Status::Ok);
  CHECK(first == second);

  // (20, 12, 0) is a corner of the long box alone, with the other box metres away: three edges of a
  // quarter turn, each half in the ball, and nothing over it.
  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(container, data, &error), error);
  Vector<u32> masks;
  REQUIRE_MESSAGE(
      geometry::read_shape_masks(result.path, geometry::cluster_file_hash(data), masks, &error),
      error);
  REQUIRE(masks.size() == data.mesh.mesh.vertices.size());
  u32 corners = 0;
  for (u32 v = 0; v < masks.size(); ++v) {
    const Vec3 p = data.mesh.mesh.vertices[v];
    if (p.x != 20.0f || p.y != 12.0f || p.z != 0.0f) continue;
    ++corners;
    const geometry::ShapeMask mask = geometry::unpack_shape_mask(masks[v]);
    CHECK(std::fabs(mask.convexity - 0.75f) < 0.005f);
    CHECK(mask.concavity == 0.0f);
    CHECK(mask.openness == 1.0f);
  }
  CHECK(corners > 0);

  // A container that is not there is a failure with a sentence, not a mesh that did not ask.
  content_build::run_shape_mask_step(tmp.file("absent.clusters"), ddc, one, result);
  CHECK(result.state == content_build::ShapeMaskState::Failed);
  CHECK_FALSE(result.error.empty());
}
