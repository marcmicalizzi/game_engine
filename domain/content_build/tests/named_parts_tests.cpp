// G225 (assets.md and geometry.md, "Named parts"): a glTF's named nodes reach the container as
// parts — sections 56 to 58 — that a picked pixel names at every level of detail. The file is
// written by the test (a tile of named patches sharing one material, a few with `extras`, one node
// with no name, a root that carries none), built through the content build, read back and picked
// on the CPU against the cut `geometry::lod_selects` makes at a fine and at a coarse threshold.
#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <domain/assets/gltf.h>
#include <domain/content_build/content_build.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace engine;

namespace {

// The tile: patches on a 6 x 4 layout, 3 m apart, each a 2 m square grid of quads with a gentle
// relief so the simplifier has something to take away. Every fifth uses the second mesh (a finer
// grid), the rest the first, so most parts instance one mesh with another node.
constexpr u32 k_columns = 6;
constexpr u32 k_rows = 4;
constexpr u32 k_named = k_columns * k_rows;
constexpr u32 k_grid_a = 16;  // quads a side: 512 triangles
constexpr u32 k_grid_b = 20;  // 800 triangles
constexpr f32 k_spacing = 3.0f;

u32 grid_of(u32 building) { return building % 5 == 0 ? k_grid_b : k_grid_a; }
f32 centre_x(u32 building) { return static_cast<f32>(building % k_columns) * k_spacing + 1.0f; }
f32 centre_y(u32 building) { return static_cast<f32>(building / k_columns) * k_spacing + 1.0f; }
std::string building_name(u32 building) {
  char text[32];
  std::snprintf(text, sizeof(text), "building_%02u", building);
  return text;
}
// The extras three of the parts carry, as the file writes them.
std::string extras_of(u32 building) {
  if (building == 2) return R"({"OBJECTID":1002,"height_m":12.5})";
  if (building == 7) return R"({"OBJECTID":1007,"uses":["office","retail"]})";
  if (building == 19) return R"({"note":"a \"quoted\" word"})";
  return {};
}

// One grid's float positions then u32 indices, appended to `bin`; the byte offsets come back.
void append_grid(u32 n, std::vector<u8>& bin, u32& positions_at, u32& indices_at) {
  positions_at = static_cast<u32>(bin.size());
  for (u32 j = 0; j <= n; ++j) {
    for (u32 i = 0; i <= n; ++i) {
      const f32 x = 2.0f * static_cast<f32>(i) / static_cast<f32>(n);
      const f32 y = 2.0f * static_cast<f32>(j) / static_cast<f32>(n);
      const f32 p[3] = {x, y, 0.05f * std::sin(3.0f * x) * std::cos(2.0f * y)};
      const u8* bytes = reinterpret_cast<const u8*>(p);
      bin.insert(bin.end(), bytes, bytes + sizeof(p));
    }
  }
  indices_at = static_cast<u32>(bin.size());
  for (u32 j = 0; j < n; ++j) {
    for (u32 i = 0; i < n; ++i) {
      const u32 a = j * (n + 1) + i;
      const u32 quad[6] = {a, a + 1, a + n + 2, a, a + n + 2, a + n + 1};
      const u8* bytes = reinterpret_cast<const u8*>(quad);
      bin.insert(bin.end(), bytes, bytes + sizeof(quad));
    }
  }
}

// What the file states about its nodes.
enum class Names { all, one, none };

// Writes `<dir>/<stem>.gltf` and its `.bin`: a root node named "tile" (no mesh) whose children are
// the named patches (unnamed under `Names::none`; only the first named under `Names::one`) and one
// patch with no name. Returns the glTF's path.
std::string write_tile(const std::string& dir, const std::string& stem, Names names) {
  std::vector<u8> bin;
  u32 pos[2] = {0, 0};
  u32 idx[2] = {0, 0};
  append_grid(k_grid_a, bin, pos[0], idx[0]);
  append_grid(k_grid_b, bin, pos[1], idx[1]);
  const u32 grids[2] = {k_grid_a, k_grid_b};
  std::string views;
  std::string accessors;
  for (u32 m = 0; m < 2; ++m) {
    const u32 n = grids[m];
    const u32 vertex_count = (n + 1) * (n + 1);
    const u32 index_count = n * n * 6;
    if (m != 0) {
      views += ",";
      accessors += ",";
    }
    views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(pos[m]) +
             ",\"byteLength\":" + std::to_string(vertex_count * 12) + "},";
    views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(idx[m]) +
             ",\"byteLength\":" + std::to_string(index_count * 4) + "}";
    accessors +=
        "{\"bufferView\":" + std::to_string(2 * m) +
        ",\"componentType\":5126,\"type\":\"VEC3\",\"count\":" + std::to_string(vertex_count) +
        ",\"min\":[0,0,-0.05],\"max\":[2,2,0.05]},";
    accessors +=
        "{\"bufferView\":" + std::to_string(2 * m + 1) +
        ",\"componentType\":5125,\"type\":\"SCALAR\",\"count\":" + std::to_string(index_count) +
        "}";
  }
  std::string nodes = "{\"name\":\"tile\",\"children\":[";
  for (u32 b = 0; b <= k_named; ++b)
    nodes += (b == 0 ? "" : ",") + std::to_string(b + 1);
  nodes += "]}";
  for (u32 b = 0; b < k_named; ++b) {
    nodes += ",{";
    const bool named = names == Names::all || (names == Names::one && b == 0);
    if (named) nodes += "\"name\":\"" + building_name(b) + "\",";
    nodes += "\"mesh\":" + std::to_string(grid_of(b) == k_grid_a ? 0 : 1);
    nodes += ",\"translation\":[" + std::to_string(centre_x(b) - 1.0f) + "," +
             std::to_string(centre_y(b) - 1.0f) + ",0]";
    const std::string extras = extras_of(b);
    if (!extras.empty()) nodes += ",\"extras\":" + extras;
    nodes += "}";
  }
  // The patch with no name, past the layout's last row.
  nodes += ",{\"mesh\":0,\"translation\":[0," + std::to_string(k_spacing * k_rows) + ",0]}";
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[" +
      nodes + "],\"meshes\":[" +
      "{\"name\":\"patch\",\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1,"
      "\"material\":0}]}," +
      "{\"name\":\"fine\",\"primitives\":[{\"attributes\":{\"POSITION\":2},\"indices\":3,"
      "\"material\":0}]}" +
      "],\"materials\":[{\"name\":\"concrete\"}],\"buffers\":[{\"uri\":\"" + stem +
      ".bin\",\"byteLength\":" + std::to_string(bin.size()) + "}],\"bufferViews\":[" + views +
      "],\"accessors\":[" + accessors + "]}";
  const std::string path = io::join_path(dir, stem + ".gltf");
  std::ofstream(path, std::ios::binary) << json;
  std::ofstream(io::join_path(dir, stem + ".bin"), std::ios::binary)
      .write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  return path;
}

bool build(const std::string& input, const std::string& output, u32 workers, std::string& message) {
  const content_build::MeshOptions options;
  u64 source_hash = 0;
  if (!content_build::source_hash_of(input, options, source_hash, &message)) return false;
  const u64 key = content_build::mesh_build_key(input, source_hash, options);
  jobs::JobSystem pool(content_build::job_config(workers));
  content_build::BuildResult result;
  content_build::Diagnostic error;
  const bool ok = content_build::build_one(input, output, options, false, &pool, source_hash, key,
                                           result, error);
  message = error.message;
  return ok;
}

std::string read_bytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The nearest triangle of the cut a straight-down ray at (x, y) meets, and its cluster; ~0u for
// none. The cut is `lod_selects`' at `threshold_px` seen from 10 m above the point.
u32 pick(const geometry::ClusterFileData& data, f32 x, f32 y, f32 threshold_px) {
  const geometry::ClusterLodMesh& lod = data.mesh;
  geometry::LodView view;
  view.camera = Vec3{x, y, 10.0f};
  view.proj_scale = 1000.0f;
  view.threshold_px = threshold_px;
  const Vec3 origin{x, y, 10.0f};
  f32 nearest = 1e30f;
  u32 hit = ~0u;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    if (!geometry::lod_selects(lod.lod[c], view)) continue;
    const geometry::ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 t = 0; t < desc.triangle_count; ++t) {
      const u32 packed = lod.mesh.triangles[desc.triangle_offset + t];
      const Vec3 a = lod.mesh.vertices[desc.vertex_offset + (packed & 0xffu)];
      const Vec3 b = lod.mesh.vertices[desc.vertex_offset + ((packed >> 8) & 0xffu)];
      const Vec3 v = lod.mesh.vertices[desc.vertex_offset + ((packed >> 16) & 0xffu)];
      // Where the vertical line through (x, y) crosses the triangle, by its 2D barycentrics.
      const f32 d = (b.y - v.y) * (a.x - v.x) + (v.x - b.x) * (a.y - v.y);
      if (std::fabs(d) < 1e-12f) continue;
      const f32 l0 = ((b.y - v.y) * (origin.x - v.x) + (v.x - b.x) * (origin.y - v.y)) / d;
      const f32 l1 = ((v.y - a.y) * (origin.x - v.x) + (a.x - v.x) * (origin.y - v.y)) / d;
      const f32 l2 = 1.0f - l0 - l1;
      if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) continue;
      const f32 z = l0 * a.z + l1 * b.z + l2 * v.z;
      if (origin.z - z < nearest) {
        nearest = origin.z - z;
        hit = c;
      }
    }
  }
  return hit;
}

}  // namespace

TEST_CASE("named parts: a glTF's named nodes import as parts with their names and extras") {
  const test::TempDir tmp("named_parts_import");
  REQUIRE(tmp.ok());
  const std::string path = write_tile(tmp.path(), "tile", Names::all);
  assets::MeshData mesh;
  std::string error;
  REQUIRE_MESSAGE(assets::load_gltf(path, mesh, &error), error);
  // The root carries no geometry and the last patch no name: neither is a part.
  REQUIRE(mesh.parts.size() == k_named);
  REQUIRE(mesh.primitives.size() == k_named + 1);
  for (u32 b = 0; b < k_named; ++b) {
    CAPTURE(b);
    const assets::NamedPart& part = mesh.parts[b];
    CHECK(part.name == building_name(b));
    CHECK(part.node == b + 1);
    CHECK(part.extras == extras_of(b));  // the file's own text, never parsed
    CHECK(part.first_primitive == b);
    CHECK(part.primitive_count == 1);
    const u32 n = grid_of(b);
    CHECK(mesh.primitives[b].index_count == n * n * 6);
  }
  // Two nodes instancing one mesh (1 and 2 both place the first) are two parts, each with its own
  // primitive at its own place.
  const assets::Primitive& p1 = mesh.primitives[mesh.parts[1].first_primitive];
  const assets::Primitive& p2 = mesh.primitives[mesh.parts[2].first_primitive];
  CHECK(p1.index_count == p2.index_count);
  const Vec3 a1 = mesh.positions[mesh.indices[p1.first_index]];
  const Vec3 a2 = mesh.positions[mesh.indices[p2.first_index]];
  CHECK(std::fabs((a2.x - a1.x) - k_spacing) < 1e-5f);

  // One named node is the mesh itself: no parts, and neither file takes the tag in its key.
  for (const Names names : {Names::one, Names::none}) {
    const std::string other = write_tile(tmp.path(), names == Names::one ? "one" : "none", names);
    assets::MeshData plain;
    REQUIRE_MESSAGE(assets::load_gltf(other, plain, &error), error);
    CHECK(plain.parts.empty());
    u64 key = 0;
    u64 bytes = 0;
    REQUIRE(assets::source_mesh_hash(other, key, bytes, &error));
    CHECK(key == bytes);
  }
  // The named file's key folds "G225PART" over its bytes, so an entry built before is rebuilt.
  u64 key = 0;
  u64 bytes = 0;
  REQUIRE(assets::source_mesh_hash(path, key, bytes, &error));
  CHECK(key == hash_combine(bytes, u64{0x4732323550415254ull}));
}

TEST_CASE(
    "named parts: the container names every cluster's part, and a pick names the node at "
    "every level") {
  const test::TempDir tmp("named_parts_container");
  REQUIRE(tmp.ok());
  const std::string path = write_tile(tmp.path(), "tile", Names::all);
  std::string message;
  const std::string one = io::join_path(tmp.path(), "one.clusters");
  const std::string eight = io::join_path(tmp.path(), "eight.clusters");
  REQUIRE_MESSAGE(build(path, one, 1, message), message);
  REQUIRE_MESSAGE(build(path, eight, 8, message), message);
  // The same bytes whatever --jobs said: the parts are written in primitive order.
  CHECK(read_bytes(one) == read_bytes(eight));

  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(one, data, &error), error);
  REQUIRE(data.named_parts.size() == k_named);
  REQUIRE(data.cluster_named_part.size() == data.mesh.mesh.clusters.size());
  u32 unnamed = 0;
  Vector<u32> clusters_of(k_named, 0u);
  for (const u32 part : data.cluster_named_part) {
    if (part == geometry::k_no_named_part) {
      ++unnamed;
      continue;
    }
    REQUIRE(part < k_named);
    ++clusters_of[part];
  }
  CHECK(unnamed > 0);  // the patch with no name
  for (u32 b = 0; b < k_named; ++b) {
    CAPTURE(b);
    CHECK(geometry::named_part_name(data, b) == building_name(b));
    CHECK(geometry::named_part_extras(data, b) == extras_of(b));
    CHECK(data.named_parts[b].node == b + 1);
    CHECK(data.named_parts[b].triangles == grid_of(b) * grid_of(b) * 2);
    CHECK(clusters_of[b] > 1);  // a DAG of several clusters, every one of them this part's
  }

  // A pick at each patch's centre, against the finest cut and against the coarsest: the hit is a
  // cluster of that patch's part, a leaf at the fine threshold and a simplified one at the coarse.
  u32 coarse_hits = 0;
  for (u32 b = 0; b < k_named; ++b) {
    CAPTURE(b);
    for (const f32 threshold : {1e-6f, 1e9f}) {
      CAPTURE(threshold);
      const u32 cluster = pick(data, centre_x(b) + 0.13f, centre_y(b) - 0.21f, threshold);
      REQUIRE(cluster != ~0u);
      CHECK(geometry::named_part_name(data, geometry::named_part_of_cluster(data, cluster)) ==
            building_name(b));
      const f32 own = data.mesh.lod[cluster].own_error;
      if (threshold < 1.0f) {
        CHECK(own == 0.0f);
      } else {
        CHECK(own > 0.0f);
        coarse_hits += own > 0.0f ? 1u : 0u;
      }
    }
  }
  CHECK(coarse_hits == k_named);
  // The patch with no name is picked as no part's.
  const u32 nobody = pick(data, 1.0f, k_spacing * k_rows + 1.0f, 1e-6f);
  REQUIRE(nobody != ~0u);
  CHECK(geometry::named_part_of_cluster(data, nobody) == geometry::k_no_named_part);
}

TEST_CASE("named parts: a file with no named node builds the container it built before") {
  const test::TempDir tmp("named_parts_bytes");
  REQUIRE(tmp.ok());
  std::string message;
  const std::string named = write_tile(tmp.path(), "tile", Names::all);
  const std::string plain = write_tile(tmp.path(), "plain", Names::none);
  const std::string named_out = io::join_path(tmp.path(), "named.clusters");
  const std::string plain_out = io::join_path(tmp.path(), "plain.clusters");
  REQUIRE_MESSAGE(build(named, named_out, 2, message), message);
  REQUIRE_MESSAGE(build(plain, plain_out, 2, message), message);
  geometry::ClusterFileData a;
  geometry::ClusterFileData b;
  std::string error;
  REQUIRE(geometry::read_cluster_file(named_out, a, &error));
  REQUIRE(geometry::read_cluster_file(plain_out, b, &error));
  CHECK(b.named_parts.empty());
  CHECK(b.cluster_named_part.empty());
  CHECK(b.named_part_strings.empty());
  // The named file's container is the plain one's plus sections 56 to 58 and its own identity:
  // without them, the same bytes, so the parts moved nothing else of the build.
  a.named_parts.clear();
  a.cluster_named_part.clear();
  a.named_part_strings.clear();
  a.source_path = b.source_path;
  a.source_hash = b.source_hash;
  a.build_key = b.build_key;
  CHECK(geometry::cluster_file_hash(a) == geometry::cluster_file_hash(b));
}

TEST_CASE("named parts: a reader refuses a map or a string that names what the file lacks") {
  const test::TempDir tmp("named_parts_hostile");
  REQUIRE(tmp.ok());
  std::string message;
  const std::string path = write_tile(tmp.path(), "tile", Names::all);
  const std::string out = io::join_path(tmp.path(), "tile.clusters");
  REQUIRE_MESSAGE(build(path, out, 2, message), message);
  geometry::ClusterFileData good;
  std::string error;
  REQUIRE(geometry::read_cluster_file(out, good, &error));
  const std::string bad = io::join_path(tmp.path(), "bad.clusters");
  for (u32 form = 0; form < 4; ++form) {
    CAPTURE(form);
    geometry::ClusterFileData data = good;
    if (form == 0) data.cluster_named_part[0] = k_named;  // a part past the table
    if (form == 1) data.named_parts[3].name = data.named_part_strings.size();  // past section 58
    if (form == 2) data.cluster_named_part.resize(data.cluster_named_part.size() - 1);
    // Section 58 with its last NUL gone: its last string runs off the section's end.
    if (form == 3) data.named_part_strings.resize(data.named_part_strings.size() - 1);
    REQUIRE(geometry::write_cluster_file(bad, data, &error));
    geometry::ClusterFileData read;
    CHECK_FALSE(geometry::read_cluster_file(bad, read, &error));
    CHECK(read.named_parts.empty());
  }
}
