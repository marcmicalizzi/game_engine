// End to end: engine-content turns a glTF file into a .clusters container and reads it back,
// builds a manifest of them incrementally and in parallel, refuses a mesh that breaks a
// validation rule, and reports a container's content-build metrics.
//
// The fixture is a unit cube written as a GLB at test time (its twelve triangles split into any
// number of primitives that divides them, one material each, the first textured with a 4x4
// checker PNG in the BIN chunk), so nothing binary lives in the tree and the test does not
// depend on the sample models tools/fetch-samples.ps1 downloads.
#include <core/json/json.h>
#include <core/math/math.h>
#include <core/platform/process.h>
#include <domain/assets/gltf.h>
#include <domain/geometry/cluster_file.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <part_border_wall.h>
#include <sstream>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
  JsonValue result;              // parsed stdout when it was one JSON document
  std::vector<JsonValue> lines;  // parsed stdout line by line, for the commands that stream
};

// The built executable, or the bundle's copy of it when this run came out of a test bundle
// (tests/support/test_paths.h).
const std::string& content_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}

Run content(std::vector<std::string> args, bool merge_stderr = false) {
  std::vector<std::string_view> argv;
  argv.push_back(content_exe());
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Run run;
  if (!p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error, merge_stderr)) {
    FAIL("cannot spawn engine-content: " << error);
    return run;
  }
  p.close_stdin();
  p.read_all(run.output);
  run.exit_code = p.wait();
  if (!run.output.empty()) (void)parse_json(run.output, run.result);
  // One JSON object per line is the contract for build-all, so the lines are parsed separately.
  usize at = 0;
  while (at < run.output.size()) {
    usize end = run.output.find('\n', at);
    if (end == std::string::npos) end = run.output.size();
    std::string_view line(run.output.data() + at, end - at);
    while (!line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    if (!line.empty()) {
      JsonValue value;
      if (parse_json(line, value).ok && value.is_object()) run.lines.push_back(std::move(value));
    }
    at = end + 1;
  }
  return run;
}

u64 number(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  u64 out = 0;
  return value != nullptr && value->get_u64(out) ? out : ~u64{0};
}

std::string text_of(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  return value != nullptr && value->is_string() ? std::string(value->as_string()) : std::string();
}

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_u16(std::vector<u8>& out, u16 v) {
  out.push_back(static_cast<u8>(v & 0xffu));
  out.push_back(static_cast<u8>(v >> 8));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

void pad4(std::vector<u8>& out, u8 fill) {
  while (out.size() % 4 != 0)
    out.push_back(fill);
}

std::string n(u32 v) { return std::to_string(v); }

// How the cube is written: how many primitives its twelve triangles are split into (any divisor
// of twelve), a scale that changes the bytes without changing anything else, whether the first
// vertex is at a position that is not finite, and whether the texture is an external file that
// is not there instead of the PNG in the BIN chunk.
struct CubeOptions {
  u32 primitives = 2;
  f32 scale = 1.0f;
  bool nan_position = false;
  bool external_image = false;
  // One morph target on every primitive, moving the +x face's four corners out by a quarter:
  // enough for a channel with deltas on some vertices and none on the rest.
  bool morph = false;
  // A face whose four UVs are one point: an atlas island of no area, the defect the content
  // build's UV repair exists for (geometry.md, "UV-degenerate triangles: the repair"). -1: none.
  i32 point_uv_face = -1;
  // The two zero-area triangles the content build's zero-area repair drops (geometry.md,
  // "Zero-area triangles: the repair"), each in the face's second triangle (corners 0, 2, 3): on
  // `collinear_face` corner 2 is moved to the midpoint of corners 0 and 3, so the triangle is three
  // distinct points on one line (exactly: every coordinate is ±0.5 or 0); on `coincident_face`
  // corner 3 is moved onto corner 0, two distinct vertices at one point. And `repeated_index_face`
  // writes that triangle as corners 0, 2, 2: a repeated index, which the repair does not cover and
  // the build still refuses. -1: none.
  i32 collinear_face = -1;
  i32 coincident_face = -1;
  i32 repeated_index_face = -1;
  // A face with no area at all: corner 1 moved onto corner 0 and corner 2 onto corner 3, so both of
  // its triangles have coincident corners. -1: none.
  i32 flat_face = -1;
  // The index buffer names the faces last to first. The weld numbers vertices by first use, so
  // this makes it renumber every one of them — which the vertex order of the default cube never
  // does, and which is what a builder that leaves a stream out of the weld gets wrong.
  bool reverse_faces = false;
  // Two scene roots naming the one mesh, the second three metres along x: the import flattens them
  // into one mesh and says so in an info line of the `assets` category, which is what the case for
  // a host's `--log <category>=info` listens for (roadmap T322).
  bool two_roots = false;
  // The first material asks for masks from the mesh's shape (G335), with the engine's defaults.
  bool shape_masks = false;
};

// The six base colors the generated materials cycle through; the first is the textured one.
const char* k_base_colors[6] = {"[1,1,1,1]",         "[0.9,0.15,0.1,1]", "[0.15,0.8,0.25,1]",
                                "[0.2,0.35,0.95,1]", "[0.95,0.8,0.1,1]", "[0.6,0.2,0.8,1]"};

// A unit cube as a GLB: 24 vertices with normals and UVs, twelve triangles split into
// `primitives` index accessors with one material each, and a 4x4 checker PNG in the BIN chunk.
// The same fixture apps/engine_view/tests/mesh_view_tests.cpp renders.
bool write_cube_glb(const std::string& path, const CubeOptions& options = {}) {
  if (options.primitives == 0 || options.primitives > 6 || 12 % options.primitives != 0)
    return false;
  const Vec3 normals[6] = {Vec3{1, 0, 0},  Vec3{-1, 0, 0}, Vec3{0, 1, 0},
                           Vec3{0, -1, 0}, Vec3{0, 0, 1},  Vec3{0, 0, -1}};
  const Vec3 tangents[6] = {Vec3{0, 1, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1},
                            Vec3{0, 0, 1}, Vec3{1, 0, 0}, Vec3{1, 0, 0}};
  std::vector<u8> bin;
  const f32 h = 0.5f * options.scale;
  for (u32 f = 0; f < 6; ++f) {  // positions: corners wound counter-clockwise from outside
    const Vec3 nrm = normals[f];
    const Vec3 t = tangents[f];
    const Vec3 b = cross(nrm, t);
    Vec3 corners[4] = {nrm * h - t * h - b * h, nrm * h + t * h - b * h, nrm * h + t * h + b * h,
                       nrm * h - t * h + b * h};
    if (static_cast<i32>(f) == options.collinear_face)
      corners[2] = (corners[0] + corners[3]) * 0.5f;
    if (static_cast<i32>(f) == options.coincident_face) corners[3] = corners[0];
    if (static_cast<i32>(f) == options.flat_face) {
      corners[1] = corners[0];
      corners[2] = corners[3];
    }
    for (const Vec3& c : corners) {
      put_f32(bin, c.x);
      put_f32(bin, c.y);
      put_f32(bin, c.z);
    }
  }
  if (options.nan_position) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    u32 bits = 0;
    std::memcpy(&bits, &nan, 4);
    for (u32 i = 0; i < 4; ++i)
      bin[i] = static_cast<u8>((bits >> (8 * i)) & 0xffu);
  }
  const u32 normal_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    for (u32 c = 0; c < 4; ++c) {
      put_f32(bin, normals[f].x);
      put_f32(bin, normals[f].y);
      put_f32(bin, normals[f].z);
    }
  }
  const u32 uv_offset = static_cast<u32>(bin.size());
  for (u32 f = 0; f < 6; ++f) {
    const f32 uvs[8] = {0, 0, 1, 0, 1, 1, 0, 1};
    const f32 point[8] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};
    for (const f32 v : static_cast<i32>(f) == options.point_uv_face ? point : uvs)
      put_f32(bin, v);
  }
  const u32 index_offset = static_cast<u32>(bin.size());
  for (u32 k = 0; k < 6; ++k) {
    const u32 f = options.reverse_faces ? 5 - k : k;
    const u16 base = static_cast<u16>(f * 4);
    const u16 last = static_cast<i32>(f) == options.repeated_index_face
                         ? static_cast<u16>(base + 2)
                         : static_cast<u16>(base + 3);
    const u16 tris[6] = {base, static_cast<u16>(base + 1), static_cast<u16>(base + 2),
                         base, static_cast<u16>(base + 2), last};
    for (const u16 i : tris)
      put_u16(bin, i);
  }
  const u32 index_bytes = static_cast<u32>(bin.size()) - index_offset;
  pad4(bin, 0);
  const u32 png_offset = static_cast<u32>(bin.size());
  Vector<u8> pixels(4 * 4 * 4);
  for (u32 y = 0; y < 4; ++y) {
    for (u32 x = 0; x < 4; ++x) {
      const bool a = ((x + y) & 1) == 0;
      u8* p = &pixels[(y * 4 + x) * 4];
      p[0] = a ? 40 : 240;
      p[1] = a ? 90 : 220;
      p[2] = a ? 230 : 40;
      p[3] = 255;
    }
  }
  Vector<u8> png;
  if (!image::encode_png(4, 4, 4, std::span<const u8>(pixels.data(), pixels.size()), png))
    return false;
  bin.insert(bin.end(), png.begin(), png.end());
  const u32 png_bytes = png.size();
  pad4(bin, 0);
  const u32 target_offset = static_cast<u32>(bin.size());
  if (options.morph) {
    for (u32 f = 0; f < 6; ++f) {
      for (u32 c = 0; c < 4; ++c) {
        put_f32(bin, f == 0 ? 0.25f : 0.0f);
        put_f32(bin, 0.0f);
        put_f32(bin, 0.0f);
      }
    }
  }
  const u32 target_bytes = static_cast<u32>(bin.size()) - target_offset;
  const u32 target_accessor = 3 + options.primitives;

  // One index accessor and one material per primitive, all over the same index buffer view.
  const u32 group_indices = 36 / options.primitives;
  std::string primitives;
  std::string materials;
  std::string index_accessors;
  for (u32 g = 0; g < options.primitives; ++g) {
    if (g != 0) {
      primitives += ',';
      materials += ',';
      index_accessors += ',';
    }
    primitives +=
        "{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":" + n(3 + g) +
        ",\"material\":" + n(g) +
        (options.morph ? ",\"targets\":[{\"POSITION\":" + n(target_accessor) + "}]" : "") + "}";
    materials += "{\"pbrMetallicRoughness\":{\"baseColorFactor\":";
    materials += k_base_colors[g];
    if (g == 0) materials += ",\"baseColorTexture\":{\"index\":0}";
    materials += ",\"metallicFactor\":0,\"roughnessFactor\":";
    materials += g == 0 ? "0.8" : "0.5";
    materials += "}";
    if (g == 0 && options.shape_masks) materials += ",\"extras\":{\"shape_masks\":true}";
    materials += "}";
    index_accessors += "{\"bufferView\":3,\"byteOffset\":" + n(g * group_indices * 2) +
                       ",\"componentType\":5123,\"count\":" + n(group_indices) +
                       ",\"type\":\"SCALAR\"}";
  }

  const std::string image = options.external_image
                                ? "{\"uri\":\"textures/not_there.png\"}"
                                : "{\"bufferView\":4,\"mimeType\":\"image/png\"}";
  std::string json =
      std::string("{\"asset\":{\"version\":\"2.0\"},\"scene\":0,") +
      (options.two_roots ? "\"scenes\":[{\"nodes\":[0,1]}],\"nodes\":[{\"mesh\":0},{\"mesh\":0,"
                           "\"translation\":[3,0,0]}],"
                         : "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],") +
      "\"meshes\":[{\"primitives\":[" + primitives + "]" +
      (options.morph ? ",\"weights\":[0]" : "") +
      "}],"
      "\"materials\":[" +
      materials +
      "],"
      "\"textures\":[{\"source\":0}],"
      "\"images\":[" +
      image +
      "],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":24,\"type\":\"VEC2\"}," +
      index_accessors +
      (options.morph ? ",{\"bufferView\":5,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"}"
                     : "") +
      "],"
      "\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(uv_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(uv_offset) +
      ",\"byteLength\":" + n(index_offset - uv_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "},{\"buffer\":0,\"byteOffset\":" + n(png_offset) + ",\"byteLength\":" + n(png_bytes) + "}" +
      (options.morph ? ",{\"buffer\":0,\"byteOffset\":" + n(target_offset) +
                           ",\"byteLength\":" + n(target_bytes) + "}"
                     : "") +
      "],\"buffers\":[{\"byteLength\":" + n(static_cast<u32>(bin.size())) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';

  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

// A card folded along x = 1: two quads that share that edge **with the same UVs on it** and
// different normals, which is one atlas island with a hard edge inside it — the way a remesher
// that splits its normals along a crease writes one. The weld keeps the edge's two copies apart
// (their normals differ), so by index the card is two pieces; by the atlas it is one.
bool write_card_glb(const std::string& path) {
  const Vec3 positions[8] = {Vec3{0, 0, 0}, Vec3{1, 0, 0},    Vec3{1, 1, 0},    Vec3{0, 1, 0},
                             Vec3{1, 0, 0}, Vec3{2, 0, 0.5f}, Vec3{2, 1, 0.5f}, Vec3{1, 1, 0}};
  const Vec3 fold = normalize(Vec3{-0.5f, 0.0f, 1.0f});
  const Vec3 normals[8] = {Vec3{0, 0, 1}, Vec3{0, 0, 1}, Vec3{0, 0, 1}, Vec3{0, 0, 1},
                           fold,          fold,          fold,          fold};
  const f32 uvs[16] = {0, 0, 0.5f, 0, 0.5f, 0.5f, 0, 0.5f, 0.5f, 0, 1, 0, 1, 0.5f, 0.5f, 0.5f};
  const u16 indices[12] = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
  std::vector<u8> bin;
  for (const Vec3& p : positions) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  for (const Vec3& q : normals) {
    put_f32(bin, q.x);
    put_f32(bin, q.y);
    put_f32(bin, q.z);
  }
  for (const f32 v : uvs)
    put_f32(bin, v);
  for (const u16 i : indices)
    put_u16(bin, i);
  pad4(bin, 0);
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3}]}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":8,\"type\":\"VEC3\","
      "\"min\":[0,0,0],\"max\":[2,1,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":8,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":8,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":12,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":96},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":96},"
      "{\"buffer\":0,\"byteOffset\":192,\"byteLength\":64},"
      "{\"buffer\":0,\"byteOffset\":256,\"byteLength\":24}],"
      "\"buffers\":[{\"byteLength\":" +
      n(static_cast<u32>(bin.size())) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), json.begin(), json.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return f.good();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  if (!f.is_open()) return false;
  f << text;
  return f.good();
}

std::string file_bytes(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << f.rdbuf();
  return buffer.str();
}

// The source index list validate_cluster_lod wants for a merged mesh: each primitive's indices
// shifted by the source vertex counts of the primitives before it, which is how
// engine-content's per-primitive DAGs were merged.
bool merged_source_indices(const std::string& mesh_path, Vector<u32>& out) {
  assets::MeshData mesh;
  std::string error;
  if (!assets::load_gltf(mesh_path, mesh, &error)) return false;
  assets::weld_vertices(mesh);  // the builder's own weld, so the indices are the ones it clustered
  const u32 vertices = mesh.positions.size();
  u32 base = 0;
  for (const assets::Primitive& primitive : mesh.primitives) {
    if (primitive.index_count < 3) continue;
    for (u32 i = 0; i < primitive.index_count; ++i)
      out.push_back(mesh.indices[primitive.first_index + i] + base);
    base += vertices;
  }
  return true;
}

}  // namespace

TEST_CASE("engine-content: build writes a cluster file that reads back and validates") {
  const test::TempDir tmp("engine_content_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string out = slashes(dir / "cube.clusters");
  REQUIRE(write_cube_glb(mesh));

  const Run built = content({"build", mesh, out});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);
  REQUIRE_MESSAGE(built.result.is_object(), built.output);
  CHECK(number(built.result, "triangles") == 12);
  CHECK(number(built.result, "leaf_clusters") == 2);  // six triangles per material, one each
  CHECK(number(built.result, "clusters") >= 2);
  CHECK(number(built.result, "lod_levels") >= 1);
  CHECK(number(built.result, "vertices") == 24);
  CHECK(number(built.result, "materials") == 2);
  CHECK(number(built.result, "images") == 1);
  CHECK(number(built.result, "embedded_images") == 1);  // the checker PNG is in the BIN chunk
  CHECK(number(built.result, "deduplicated_images") == 0);
  CHECK(number(built.result, "image_bytes") > 0);  // and the container carries it
  CHECK(number(built.result, "warnings") == 0);
  CHECK(number(built.result, "bytes") > 0);
  CHECK(number(built.result, "bytes") == std::filesystem::file_size(out));
  CHECK(built.result.find("build_ms") != nullptr);
  CHECK(number(built.result, "hash") != 0);
  // The cube carries no `_CANONICAL_ID`, so its vertices are named by the position weld.
  CHECK(text_of(built.result, "vertex_id_source") == "position_weld");

  // The container records what it was built from, whatever the destination was.
  u64 source_hash = 0;
  std::string error;
  REQUIRE_MESSAGE(assets::source_mesh_hash(mesh, source_hash, &error), error);
  // An import's key: the defaults with the loose-island rule on (geometry.md, "Loose islands").
  const u64 key = geometry::cluster_cache_key(
      source_hash, geometry::imported_lod_options(geometry::ClusterLodOptions{}), /*weld=*/true,
      geometry::ClusterPagesOptions{}.page_bytes);
  CHECK(number(built.result, "source_hash") == source_hash);
  CHECK(number(built.result, "build_key") == key);

  geometry::ClusterFileData data;
  REQUIRE_MESSAGE(geometry::read_cluster_file(out, data, &error), error);
  CHECK(data.mesh.mesh.clusters.size() == number(built.result, "clusters"));
  CHECK(data.mesh.leaf_triangle_count == 12);
  CHECK(data.materials.size() == 2);
  CHECK(data.cluster_material.size() == data.mesh.mesh.clusters.size());
  CHECK(data.image_paths.size() == 1);
  CHECK(data.image_paths[0].empty());  // an embedded image keeps its slot with an empty path
  // ...and its bytes, so the container draws the picture the GLB draws wherever it ends up. They
  // are the encoded file as found, not a decode: what goes in comes out byte for byte.
  REQUIRE(data.images.size() == 1);
  CHECK(data.images[0].mime_type == "image/png");
  CHECK(data.images[0].bytes.size() == number(built.result, "image_bytes"));
  CHECK(data.images[0].bytes.size() > 8);
  const u8 png_signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
  CHECK(std::memcmp(data.images[0].bytes.data(), png_signature, sizeof(png_signature)) == 0);
  CHECK(data.source_path == mesh);  // the glTF those paths would have been relative to
  CHECK(data.source_hash == source_hash);
  CHECK(data.build_key == key);
  CHECK(data.materials[0].base_color_image == 0);
  CHECK(data.materials[1].base_color_image == -1);
  CHECK(data.materials[1].base_color.x == doctest::Approx(0.9f));
  CHECK(geometry::cluster_file_hash(data) == number(built.result, "hash"));
  // Both materials are used, one per primitive.
  bool used[2] = {false, false};
  for (const u32 material : data.cluster_material) {
    REQUIRE(material < 2);
    used[material] = true;
  }
  CHECK(used[0]);
  CHECK(used[1]);

  Vector<u32> source_indices;
  REQUIRE(merged_source_indices(mesh, source_indices));
  CHECK_MESSAGE(geometry::validate_cluster_lod(data.mesh, source_indices, &error), error);

  // info names every section of the file it just wrote.
  const Run described = content({"info", out});
  REQUIRE_MESSAGE(described.exit_code == 0, described.output);
  REQUIRE_MESSAGE(described.result.is_object(), described.output);
  CHECK(number(described.result, "version") == geometry::k_cluster_file_version);
  CHECK(number(described.result, "total_bytes") == number(built.result, "bytes"));
  CHECK(number(described.result, "hash") == number(built.result, "hash"));
  CHECK(number(described.result, "clusters") == number(built.result, "clusters"));
  CHECK(number(described.result, "materials") == 2);
  CHECK(number(described.result, "source_hash") == source_hash);
  CHECK(number(described.result, "build_key") == key);
  REQUIRE(described.result.find("source_path") != nullptr);
  CHECK(described.result.find("source_path")->as_string() == mesh);
  // One canonical id per cluster vertex, in the id space the build derived.
  CHECK(number(described.result, "vertex_ids") == number(built.result, "vertices"));
  CHECK(text_of(described.result, "vertex_id_source") == "position_weld");
  const JsonValue* sections = described.result.find("sections");
  REQUIRE(sections != nullptr);
  REQUIRE(sections->is_array());
  CHECK(sections->size() == 33);
  bool ids_listed = false;
  for (usize i = 0; i < sections->size(); ++i) {
    const JsonValue& section = (*sections)[i];
    if (number(section, "kind") != 30) continue;
    ids_listed = true;
    CHECK(text_of(section, "name") == "vertex_ids");
    CHECK(number(section, "element_size") == 4);
    CHECK(number(section, "element_count") == number(built.result, "vertices"));
  }
  CHECK(ids_listed);
  for (const char* name : {"clusters",
                           "lod",
                           "vertices",
                           "attributes",
                           "triangles",
                           "vertex_source",
                           "level_cluster_counts",
                           "cluster_material",
                           "materials",
                           "image_paths",
                           "strings",
                           "scalars",
                           "quantized",
                           "source_path",
                           "source_hash",
                           "pages",
                           "page_children",
                           "page_scalars",
                           "skin",
                           "skin_scalars",
                           "images",
                           "image_bytes",
                           "vertex_ids",
                           "vertex_id_scalars"}) {
    bool found = false;
    for (usize i = 0; i < sections->size(); ++i) {
      const JsonValue* section_name = (*sections)[i].find("name");
      if (section_name != nullptr && section_name->as_string() == name) found = true;
    }
    CHECK_MESSAGE(found, "info does not name the " << name << " section");
  }

  // The container is laid out in streaming pages by default: the cube is one page, coarse first,
  // and `info` reports the table.
  CHECK(number(built.result, "pages") == 1);
  CHECK(number(built.result, "page_bytes") == geometry::ClusterPagesOptions{}.page_bytes);
  REQUIRE(data.pages.pages.size() == 1);
  CHECK(data.pages.page_of_cluster.size() == data.mesh.mesh.clusters.size());
  CHECK(data.mesh.lod[0].level + 1 == data.mesh.level_cluster_counts.size());
  std::string page_error;
  CHECK_MESSAGE(geometry::validate_cluster_pages(data.mesh, data.pages, &page_error), page_error);
  const JsonValue* page_info = described.result.find("pages");
  REQUIRE(page_info != nullptr);
  CHECK(number(*page_info, "count") == 1);
  CHECK(number(*page_info, "bytes") > 0);
  CHECK(number(*page_info, "root_pages") == 1);

  // --page-bytes 0 writes no page table and leaves the clusters where the builders put them,
  // level 0 first; it is a different container, so it addresses a different cache entry.
  const std::string unpaged_path = slashes(dir / "unpaged.clusters");
  const Run unpaged = content({"build", mesh, unpaged_path, "--page-bytes", "0"});
  REQUIRE_MESSAGE(unpaged.exit_code == 0, unpaged.output);
  CHECK(number(unpaged.result, "pages") == 0);
  CHECK(number(unpaged.result, "build_key") != key);
  geometry::ClusterFileData unpaged_data;
  REQUIRE_MESSAGE(geometry::read_cluster_file(unpaged_path, unpaged_data, &error), error);
  CHECK(unpaged_data.pages.pages.empty());
  CHECK(unpaged_data.mesh.lod[0].level == 0);
  CHECK(unpaged_data.mesh.mesh.clusters.size() == data.mesh.mesh.clusters.size());
  // A smaller target is a third container again, with more pages than the default.
  const Run small_pages =
      content({"build", mesh, slashes(dir / "small_pages.clusters"), "--page-bytes", "1024"});
  REQUIRE_MESSAGE(small_pages.exit_code == 0, small_pages.output);
  CHECK(number(small_pages.result, "pages") >= number(built.result, "pages"));
  CHECK(number(small_pages.result, "build_key") != key);

  // --no-weld keeps the file's duplicate vertices, --max-triangles makes smaller clusters.
  const Run unwelded = content({"build", mesh, slashes(dir / "unwelded.clusters"), "--no-weld"});
  REQUIRE_MESSAGE(unwelded.exit_code == 0, unwelded.output);
  CHECK(number(unwelded.result, "triangles") == 12);
  const Run tight =
      content({"build", mesh, slashes(dir / "tight.clusters"), "--max-triangles", "4"});
  REQUIRE_MESSAGE(tight.exit_code == 0, tight.output);
  CHECK(number(tight.result, "leaf_clusters") >= 4);  // twelve triangles, four per cluster

  // This test used to copy the container it built to one fixed name under the system temp
  // directory, so that "the last one built" stayed behind for a look. That was the last fixed
  // temp path in the tree and the one two concurrent runs could still meet on, which is what
  // AGENTS.md's "Test hygiene" now rules out outright. Nothing read the copy, so it is gone;
  // a failing run keeps this test's whole scratch directory and prints where (TempDir), and a
  // container to look at on a *passing* run is one `engine-content build` away.
}

TEST_CASE("engine-content: --cache writes the container the source's hash addresses") {
  const test::TempDir tmp("engine_content_cache_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string ddc = slashes(dir / "ddc");
  REQUIRE(write_cube_glb(mesh));

  // The path the app must choose, computed here from the same two helpers the renderer uses.
  u64 source_hash = 0;
  std::string error;
  REQUIRE_MESSAGE(assets::source_mesh_hash(mesh, source_hash, &error), error);
  const std::string expected = geometry::cluster_cache_path(
      ddc, geometry::cluster_cache_key(
               source_hash, geometry::imported_lod_options(geometry::ClusterLodOptions{}), true,
               geometry::ClusterPagesOptions{}.page_bytes));

  const Run cached = content({"build", mesh, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(cached.exit_code == 0, cached.output);
  REQUIRE_MESSAGE(cached.result.is_object(), cached.output);
  const JsonValue* path = cached.result.find("path");
  REQUIRE_MESSAGE(path != nullptr, cached.output);
  CHECK(path->as_string() == expected);  // the app prints where it put it
  REQUIRE_MESSAGE(std::filesystem::exists(expected), expected);
  CHECK(std::filesystem::file_size(expected) == number(cached.result, "bytes"));
  CHECK(number(cached.result, "source_hash") == source_hash);
  const JsonValue* flag = cached.result.find("cached");
  REQUIRE(flag != nullptr);
  CHECK(flag->as_bool());

  // The container names the source, so a renderer that finds it in the cache still resolves
  // the image paths relative to the glTF rather than to the cache directory.
  geometry::ClusterFileData data;
  REQUIRE_MESSAGE(geometry::read_cluster_file(expected, data, &error), error);
  CHECK(data.source_path == mesh);
  CHECK(data.mesh.leaf_triangle_count == 12);

  // The same source and options land on the same entry; a different limit does not.
  const Run again = content({"build", mesh, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(again.exit_code == 0, again.output);
  REQUIRE(again.result.find("path") != nullptr);
  CHECK(again.result.find("path")->as_string() == expected);
  const Run tighter = content({"build", mesh, "--cache", "--ddc", ddc, "--max-triangles", "8"});
  REQUIRE_MESSAGE(tighter.exit_code == 0, tighter.output);
  REQUIRE(tighter.result.find("path") != nullptr);
  CHECK(tighter.result.find("path")->as_string() != expected);
  CHECK(std::filesystem::exists(std::string(tighter.result.find("path")->as_string())));

  // Two destinations for one build is a usage error, in either direction.
  CHECK(content({"build", mesh, slashes(dir / "out.clusters"), "--cache", "--ddc", ddc}, true)
            .exit_code == 2);
  CHECK(content({"build", mesh, "--ddc", ddc}, true).exit_code == 2);
}

// `--no-morph` is how "what does the morph stream cost this asset?" becomes a pair of command
// lines: the same source built twice, once with its targets and once without. The one property it
// must have beyond dropping the channels is that the container **says** it was built differently
// — a different build key — or `build-all` would skip a full build over a container that has none
// of the channels it asked for.
TEST_CASE("engine-content: --no-morph builds the container without the source's channels") {
  const test::TempDir tmp("engine_content_morph_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "morph_cube.glb");
  CubeOptions options;
  options.morph = true;
  REQUIRE(write_cube_glb(mesh, options));

  const std::string with = slashes(dir / "with.clusters");
  const std::string without = slashes(dir / "without.clusters");
  const Run a = content({"build", mesh, with});
  REQUIRE_MESSAGE(a.exit_code == 0, a.output);
  const Run b = content({"build", mesh, without, "--no-morph"});
  REQUIRE_MESSAGE(b.exit_code == 0, b.output);
  CHECK(number(a.result, "source_hash") == number(b.result, "source_hash"));
  CHECK(number(a.result, "build_key") != number(b.result, "build_key"));

  const Run info_with = content({"info", with});
  const Run info_without = content({"info", without});
  REQUIRE_MESSAGE(info_with.exit_code == 0, info_with.output);
  REQUIRE_MESSAGE(info_without.exit_code == 0, info_without.output);
  CHECK(number(info_with.result, "morph_channels") == 1);
  CHECK(number(info_with.result, "morph_deltas") == 4);  // the +x face's corners, and no others
  CHECK(number(info_without.result, "morph_channels") == 0);
  CHECK(number(info_without.result, "morph_deltas") == 0);
  CHECK(number(b.result, "bytes") < number(a.result, "bytes"));
}

// The count above cannot tell a delta on the right vertex from one on the wrong vertex, and the
// default cube could not have shown the difference anyway: every primitive's vertices come out of
// the weld in the order they went in. With the faces indexed last to first the weld renumbers all
// of them, and until cluster cache version 11 — when the builders did not hand the weld the
// channels — the +x face's four deltas landed on the -z face (geometry.md, "Morph channels"). So
// this asks the container where they are: on exactly the four vertices whose normal is +x, and
// on nothing else.
TEST_CASE("engine-content: a morph delta lands on its own vertex when the weld renumbers") {
  const test::TempDir tmp("engine_content_morph_place");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "morph_cube_reversed.glb");
  CubeOptions options;
  options.morph = true;
  options.reverse_faces = true;
  REQUIRE(write_cube_glb(mesh, options));
  const std::string out = slashes(dir / "reversed.clusters");
  const Run run = content({"build", mesh, out});
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);

  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(out, data, &error), error);
  const geometry::ClusterMesh& built = data.mesh.mesh;
  REQUIRE(built.morph_channels.size() == 1);
  u32 on_face = 0;    // +x vertices carrying the channel's quarter
  u32 off_face = 0;   // any other vertex carrying anything
  u32 face_bare = 0;  // +x vertices carrying nothing
  for (u32 c = 0; c < built.clusters.size(); ++c) {
    for (u32 local = 0; local < built.clusters[c].vertex_count; ++local) {
      const u32 v = built.clusters[c].vertex_offset + local;
      const Vec3 normal = geometry::decode_normal_oct(built.attributes[v].normal_oct);
      const bool plus_x = normal.x > 0.999f;
      Vec3 delta;
      Vec3 normal_delta;
      const bool stored = geometry::morph_delta_at(built, c, 0, local, delta, normal_delta);
      if (plus_x && stored && length(delta - Vec3{0.25f, 0.0f, 0.0f}) < 1.0e-4f) {
        ++on_face;
      } else if (plus_x) {
        ++face_bare;
      } else if (stored) {
        ++off_face;
      }
    }
  }
  CHECK(on_face == 4);
  CHECK(face_bare == 0);
  CHECK(off_face == 0);
}

// `--atlas repack` (docs/subsystems/atlas.md): the textured material is re-charted and its texture
// rebaked into the new atlas, the untextured one is left alone, the container carries the rebaked
// PNG in place of the source's, and the build key says which atlas the container has — so a
// repacked container is never the answer to a build that asked for the source's atlas, and the
// normal-map rule, which changes the bytes, moves the key too.
TEST_CASE("engine-content: --atlas repack re-charts the textured material and rebakes its image") {
  const test::TempDir tmp("engine_content_atlas_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  REQUIRE(write_cube_glb(mesh));  // two primitives: the first textured, the second not

  const std::string kept = slashes(dir / "kept.clusters");
  const std::string repacked = slashes(dir / "repacked.clusters");
  const Run keep = content({"build", mesh, kept});
  REQUIRE_MESSAGE(keep.exit_code == 0, keep.output);
  const JsonValue* keep_atlas = keep.result.find("atlas");
  REQUIRE_MESSAGE(keep_atlas != nullptr, keep.output);
  CHECK(text_of(*keep_atlas, "mode") == "keep");

  const Run run = content({"build", mesh, repacked, "--atlas", "repack", "--jobs", "1"}, true);
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  CHECK(run.output.find("atlas: repack: ") != std::string::npos);  // the line for a person
  REQUIRE(!run.lines.empty());
  const JsonValue& summary = run.lines.back();
  CHECK(number(summary, "source_hash") == number(keep.result, "source_hash"));
  CHECK(number(summary, "build_key") != number(keep.result, "build_key"));
  CHECK(number(summary, "triangles") == 12);
  CHECK(number(summary, "materials") == 2);
  CHECK(number(summary, "images") == 1);
  CHECK(number(summary, "embedded_images") == 1);
  const JsonValue* atlas = summary.find("atlas");
  REQUIRE_MESSAGE(atlas != nullptr, run.output);
  CHECK(text_of(*atlas, "mode") == "repack");
  CHECK(text_of(*atlas, "normal_maps") == "convert");
  CHECK(number(*atlas, "materials_repacked") == 1);
  CHECK(number(*atlas, "materials_untextured") == 1);
  CHECK(number(*atlas, "triangles") == 6);
  CHECK(number(*atlas, "images_after") == 1);
  // The material's row carries where its charting went (G22). The cube's six textured triangles are
  // charted directly, so there is no piece and no solve; domain/atlas's tests have the proxy's.
  const JsonValue* detail = atlas->find("detail");
  REQUIRE(detail != nullptr);
  REQUIRE(detail->size() == 1);
  const JsonValue& detail_row = (*detail)[0];
  CHECK(number(detail_row, "pieces") == 0);
  CHECK(number(detail_row, "largest_piece") == 0);
  CHECK(number(detail_row, "shared_vertices") == 0);
  for (const char* key :
       {"proxy_ms", "transfer_ms", "conformal_ms", "conformal_work_ms", "conformal_longest_ms"}) {
    CAPTURE(std::string(key));
    f64 ms = -1.0;
    const JsonValue* value = detail_row.find(key);
    REQUIRE(value != nullptr);
    CHECK(value->get_f64(ms));
    CHECK(ms == 0.0);
  }
  const JsonValue* images = atlas->find("images");
  REQUIRE(images != nullptr);
  REQUIRE(images->size() == 1);
  const JsonValue& image_row = (*images)[0];
  CHECK(text_of(image_row, "space") == "srgb");
  CHECK(number(image_row, "size") == 256);  // the 4x4 checker, raised to the smallest atlas
  const JsonValue* rebake_error = image_row.find("rebake_error");
  REQUIRE(rebake_error != nullptr);
  CHECK(number(*rebake_error, "samples") > 0);
  f64 mean = 1.0e9;
  REQUIRE(rebake_error->find("mean") != nullptr);
  CHECK(rebake_error->find("mean")->get_f64(mean));
  MESSAGE("cube rebake error, mean " << mean << " of 255");
  CHECK(mean < 2.0);

  // The container: one image, carried as a PNG with no path, at the atlas's size.
  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(repacked, data, &error), error);
  REQUIRE(data.image_paths.size() == 1);
  CHECK(data.image_paths[0].empty());
  REQUIRE(data.images.size() == 1);
  CHECK(data.images[0].mime_type == "image/png");
  image::Image decoded;
  REQUIRE(image::decode_image(
      std::span<const u8>(data.images[0].bytes.data(), data.images[0].bytes.size()), decoded, 4));
  CHECK(decoded.width == 256);
  CHECK(decoded.height == 256);
  CHECK(data.build_key == number(summary, "build_key"));

  // The same bytes whatever --jobs says, and the same through build-all's "atlas" option.
  const std::string parallel = slashes(dir / "parallel.clusters");
  const Run eight = content({"build", mesh, parallel, "--atlas", "repack", "--jobs", "8"});
  REQUIRE_MESSAGE(eight.exit_code == 0, eight.output);
  const std::string bytes = file_bytes(repacked);
  CHECK(bytes.size() > 0);
  CHECK(file_bytes(parallel) == bytes);
  const std::string manifest = slashes(dir / "atlas.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"cube.glb\",\"output\":\"m.clusters\","
                     "\"options\":{\"atlas\":\"repack\"}}]}"));
  const Run all = content({"build-all", manifest});
  REQUIRE_MESSAGE(all.exit_code == 0, all.output);
  CHECK(file_bytes(slashes(dir / "m.clusters")) == bytes);
  REQUIRE(all.lines.size() == 2);
  CHECK(number(all.lines[0], "build_key") == number(summary, "build_key"));

  // The normal-map rule and the chart cost change the bytes a repack can make, so they move the
  // key.
  const Run resample = content({"build", mesh, slashes(dir / "r.clusters"), "--atlas", "repack",
                                "--atlas-normal-maps", "resample"});
  REQUIRE_MESSAGE(resample.exit_code == 0, resample.output);
  CHECK(number(resample.result, "build_key") != number(summary, "build_key"));
  const Run costly = content({"build", mesh, slashes(dir / "c.clusters"), "--atlas", "repack",
                              "--atlas-chart-cost", "4000"});
  REQUIRE_MESSAGE(costly.exit_code == 0, costly.output);
  CHECK(number(costly.result, "build_key") != number(summary, "build_key"));
  // Supersampling is a different container (domain/atlas's test checks the sizes it bakes).
  const Run doubled = content({"build", mesh, slashes(dir / "s.clusters"), "--atlas", "repack",
                               "--atlas-supersample", "2"});
  REQUIRE_MESSAGE(doubled.exit_code == 0, doubled.output);
  CHECK(number(doubled.result, "build_key") != number(summary, "build_key"));
  const JsonValue* doubled_atlas = doubled.result.find("atlas");
  REQUIRE(doubled_atlas != nullptr);
  CHECK(number(*doubled_atlas, "supersample") == 2);

  // And what is not a mode is a usage error.
  CHECK(content({"build", mesh, slashes(dir / "x.clusters"), "--atlas", "fresh"}, true).exit_code ==
        2);
  CHECK(content({"build", mesh, slashes(dir / "x.clusters"), "--atlas-normal-maps", "flip"}, true)
            .exit_code == 2);
  CHECK(content({"build", mesh, slashes(dir / "x.clusters"), "--atlas-chart-cost", "0"}, true)
            .exit_code == 2);
  CHECK(content({"build", mesh, slashes(dir / "x.clusters"), "--atlas-supersample", "3"}, true)
            .exit_code == 2);
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"cube.glb\",\"output\":\"m.clusters\","
                     "\"options\":{\"atlas\":\"fresh\"}}]}"));
  CHECK(content({"build-all", manifest}, true).exit_code == 1);
}

TEST_CASE("engine-content: the same mesh builds the same bytes whatever --jobs says") {
  const test::TempDir tmp("engine_content_jobs_tests");
  const std::filesystem::path dir = tmp.native();
  // Six primitives, so six per-primitive DAG builds race and the merge has an order to get
  // wrong; it must merge by primitive index, never by which job finished first.
  const std::string mesh = slashes(dir / "cube6.glb");
  REQUIRE(write_cube_glb(mesh, CubeOptions{.primitives = 6}));

  const std::string serial = slashes(dir / "serial.clusters");
  const std::string parallel = slashes(dir / "parallel.clusters");
  const Run one = content({"build", mesh, serial, "--jobs", "1"});
  REQUIRE_MESSAGE(one.exit_code == 0, one.output);
  const Run eight = content({"build", mesh, parallel, "--jobs", "8"});
  REQUIRE_MESSAGE(eight.exit_code == 0, eight.output);
  CHECK(number(one.result, "leaf_clusters") == 6);  // one cluster per two-triangle primitive
  CHECK(number(one.result, "materials") == 6);
  CHECK(number(one.result, "hash") == number(eight.result, "hash"));
  const std::string serial_bytes = file_bytes(serial);
  CHECK(serial_bytes.size() > 0);
  CHECK(serial_bytes == file_bytes(parallel));

  // And the same through build-all, where the parallelism is one job per mesh instead: the two
  // entries name the same source with the same options, so their containers are the same bytes
  // as each other and the same bytes at either thread count.
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"cube6.glb\",\"output\":\"a.clusters\"},"
                     "{\"source\":\"cube6.glb\",\"output\":\"b.clusters\"}]}"));
  const Run all_one = content({"build-all", manifest, "--jobs", "1"});
  REQUIRE_MESSAGE(all_one.exit_code == 0, all_one.output);
  const std::string a = file_bytes(slashes(dir / "a.clusters"));
  CHECK(a.size() > 0);
  CHECK(a == file_bytes(slashes(dir / "b.clusters")));
  std::filesystem::remove(dir / "a.clusters");
  std::filesystem::remove(dir / "b.clusters");
  const Run all_eight = content({"build-all", manifest, "--jobs", "8"});
  REQUIRE_MESSAGE(all_eight.exit_code == 0, all_eight.output);
  CHECK(file_bytes(slashes(dir / "a.clusters")) == a);
  CHECK(file_bytes(slashes(dir / "b.clusters")) == a);
}

TEST_CASE("engine-content: build-all builds a manifest once and skips what is up to date") {
  const test::TempDir tmp("engine_content_manifest_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string first = slashes(dir / "first.glb");
  const std::string second = slashes(dir / "second.glb");
  REQUIRE(write_cube_glb(first));
  REQUIRE(write_cube_glb(second, CubeOptions{.primitives = 3, .scale = 2.0f}));
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"first.glb\",\"output\":\"first.clusters\"},"
                     "{\"source\":\"second.glb\",\"output\":\"second.clusters\","
                     "\"options\":{\"max_triangles\":8,\"max_vertices\":32,\"weld\":true}}]}"));

  // Everything is built the first time, one JSON line per mesh in manifest order and a summary.
  const Run built = content({"build-all", manifest});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);
  REQUIRE_MESSAGE(built.lines.size() == 3, built.output);
  CHECK(text_of(built.lines[0], "source") == first);
  CHECK(text_of(built.lines[0], "status") == "built");
  CHECK(text_of(built.lines[0], "path") == slashes(dir / "first.clusters"));
  CHECK(number(built.lines[0], "triangles") == 12);
  CHECK(text_of(built.lines[1], "source") == second);
  CHECK(text_of(built.lines[1], "status") == "built");
  CHECK(number(built.lines[1], "leaf_clusters") >= 3);  // three primitives, eight triangles max
  CHECK(number(built.lines[2], "built") == 2);
  CHECK(number(built.lines[2], "skipped") == 0);
  CHECK(number(built.lines[2], "failed") == 0);
  CHECK(built.lines[2].find("seconds") != nullptr);
  REQUIRE(std::filesystem::exists(dir / "first.clusters"));
  REQUIRE(std::filesystem::exists(dir / "second.clusters"));
  const std::string first_bytes = file_bytes(slashes(dir / "first.clusters"));
  const std::string second_bytes = file_bytes(slashes(dir / "second.clusters"));

  // Nothing changed, so nothing is built and nothing is rewritten.
  const Run skipped = content({"build-all", manifest});
  REQUIRE_MESSAGE(skipped.exit_code == 0, skipped.output);
  REQUIRE_MESSAGE(skipped.lines.size() == 3, skipped.output);
  CHECK(text_of(skipped.lines[0], "status") == "skipped");
  CHECK(text_of(skipped.lines[1], "status") == "skipped");
  CHECK(number(skipped.lines[2], "built") == 0);
  CHECK(number(skipped.lines[2], "skipped") == 2);
  CHECK(number(skipped.lines[2], "failed") == 0);
  CHECK(file_bytes(slashes(dir / "first.clusters")) == first_bytes);
  CHECK(file_bytes(slashes(dir / "second.clusters")) == second_bytes);

  // One source's bytes change: that one is rebuilt and the other is still skipped.
  REQUIRE(write_cube_glb(first, CubeOptions{.scale = 3.0f}));
  const Run again = content({"build-all", manifest});
  REQUIRE_MESSAGE(again.exit_code == 0, again.output);
  REQUIRE_MESSAGE(again.lines.size() == 3, again.output);
  CHECK(text_of(again.lines[0], "status") == "built");
  CHECK(text_of(again.lines[1], "status") == "skipped");
  CHECK(number(again.lines[2], "built") == 1);
  CHECK(number(again.lines[2], "skipped") == 1);
  CHECK(file_bytes(slashes(dir / "first.clusters")) != first_bytes);
  CHECK(file_bytes(slashes(dir / "second.clusters")) == second_bytes);

  // A manifest entry that cannot be built fails on its own without stopping the others.
  const std::string broken = slashes(dir / "broken.json");
  REQUIRE(write_text(broken,
                     "{\"meshes\":[{\"source\":\"missing.glb\",\"output\":\"missing.clusters\"},"
                     "{\"source\":\"second.glb\",\"output\":\"second.clusters\"}]}"));
  const Run partial = content({"build-all", broken});
  CHECK(partial.exit_code == 1);
  REQUIRE_MESSAGE(partial.lines.size() == 3, partial.output);
  CHECK(text_of(partial.lines[0], "status") == "failed");
  CHECK_FALSE(text_of(partial.lines[0], "error").empty());
  CHECK(number(partial.lines[2], "failed") == 1);
  CHECK(number(partial.lines[2], "built") == 1);  // the options differ, so it is rebuilt

  // --cache puts the entries with no output where the cache addresses them, and finds them.
  const std::string ddc = slashes(dir / "ddc");
  const std::string cached_manifest = slashes(dir / "cached.json");
  REQUIRE(write_text(cached_manifest,
                     "{\"meshes\":[{\"source\":\"first.glb\"},{\"source\":\"second.glb\"}]}"));
  CHECK(content({"build-all", cached_manifest, "--ddc", ddc}, true).exit_code ==
        1);  // no --cache, no output
  const Run to_cache = content({"build-all", cached_manifest, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(to_cache.exit_code == 0, to_cache.output);
  CHECK(number(to_cache.lines[2], "built") == 2);
  u64 source_hash = 0;
  std::string error;
  REQUIRE_MESSAGE(assets::source_mesh_hash(first, source_hash, &error), error);
  const std::string entry = geometry::cluster_cache_path(
      ddc, geometry::cluster_cache_key(
               source_hash, geometry::imported_lod_options(geometry::ClusterLodOptions{}), true,
               geometry::ClusterPagesOptions{}.page_bytes));
  CHECK(text_of(to_cache.lines[0], "path") == entry);
  CHECK(std::filesystem::exists(entry));
  const Run cache_hit = content({"build-all", cached_manifest, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(cache_hit.exit_code == 0, cache_hit.output);
  CHECK(number(cache_hit.lines[2], "skipped") == 2);
}

TEST_CASE("engine-content: the validation rules refuse a broken mesh and warn about a soft one") {
  const test::TempDir tmp("engine_content_validation_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string out = slashes(dir / "out.clusters");

  // A position that is not finite stops the build, and the diagnostic names the primitive.
  const std::string nan_mesh = slashes(dir / "nan.glb");
  REQUIRE(write_cube_glb(nan_mesh, CubeOptions{.nan_position = true}));
  const Run refused = content({"build", nan_mesh, out}, true);
  CHECK(refused.exit_code == 1);
  CHECK_MESSAGE(refused.output.find("primitive 0") != std::string::npos, refused.output);
  CHECK_MESSAGE(refused.output.find("geometry.nan_position") != std::string::npos, refused.output);
  CHECK_MESSAGE(refused.output.find("not finite") != std::string::npos, refused.output);
  CHECK_FALSE(std::filesystem::exists(out));

  // A material naming an image that is not there is a warning: the build succeeds, says how
  // many warnings it had, and --strict turns the same warning into a refusal.
  const std::string missing_image = slashes(dir / "missing_image.glb");
  REQUIRE(write_cube_glb(missing_image, CubeOptions{.external_image = true}));
  const Run warned = content({"build", missing_image, out});
  REQUIRE_MESSAGE(warned.exit_code == 0, warned.output);
  CHECK(number(warned.result, "warnings") == 1);
  // An image the source names rather than embeds is the case a container cannot carry: it keeps
  // the path and says so, which is the other half of "self-sufficient, or precise about what it
  // still needs".
  CHECK(number(warned.result, "images") == 1);
  CHECK(number(warned.result, "embedded_images") == 0);
  CHECK(number(warned.result, "image_bytes") == 0);
  CHECK(std::filesystem::exists(out));
  std::filesystem::remove(out);
  const Run strict = content({"build", missing_image, out, "--strict"}, true);
  CHECK(strict.exit_code == 1);
  CHECK_MESSAGE(strict.output.find("material.missing_image") != std::string::npos, strict.output);
  CHECK_MESSAGE(strict.output.find("--strict") != std::string::npos, strict.output);
  CHECK_FALSE(std::filesystem::exists(out));

  // The same rule stops a manifest entry, and the failure is that entry's, not the run's.
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(
      write_text(manifest, "{\"meshes\":[{\"source\":\"nan.glb\",\"output\":\"nan.clusters\"}]}"));
  const Run in_manifest = content({"build-all", manifest});
  CHECK(in_manifest.exit_code == 1);
  REQUIRE_MESSAGE(in_manifest.lines.size() == 2, in_manifest.output);
  CHECK(text_of(in_manifest.lines[0], "status") == "failed");
  CHECK(text_of(in_manifest.lines[0], "rule") == "geometry.nan_position");
  CHECK(number(in_manifest.lines[1], "failed") == 1);

  // A manifest that is not one is a usage error before any mesh is touched.
  const std::string not_json = slashes(dir / "not.json");
  REQUIRE(write_text(not_json, "{\"nope\":1}"));
  CHECK(content({"build-all", not_json}, true).exit_code == 1);
  CHECK(content({"build-all", slashes(dir / "absent.json")}, true).exit_code == 1);
}

TEST_CASE("engine-content: an atlas island of no area is repaired and reported, not warned about") {
  const test::TempDir tmp("engine_content_repair_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string out = slashes(dir / "out.clusters");

  // The -x face of the cube (face 1, in the textured first primitive) with its four UVs on one
  // point. Its +y edge borders the +y face, the one other face of that primitive, so both of its
  // triangles fold into that island: the first by the two corners on the shared edge, with its
  // third corner put on that edge, and the second leaning on the first.
  const std::string mesh = slashes(dir / "point_uv.glb");
  REQUIRE(write_cube_glb(mesh, CubeOptions{.point_uv_face = 1}));
  const Run repaired = content({"build", mesh, out});
  REQUIRE_MESSAGE(repaired.exit_code == 0, repaired.output);
  CHECK(number(repaired.result, "warnings") == 0);  // a repair is not a warning
  const JsonValue* repairs = repaired.result.find("repairs");
  REQUIRE(repairs != nullptr);
  REQUIRE(repairs->is_array());
  REQUIRE(repairs->size() == 1);
  const JsonValue& row = (*repairs)[0];
  CHECK(text_of(row, "rule") == "geometry.uv_degenerate");
  CHECK(number(row, "islands") == 1);
  CHECK(number(row, "triangles") == 2);
  CHECK(number(row, "refolded") == 2);
  CHECK(number(row, "dropped") == 0);
  CHECK(number(row, "unrepaired") == 0);
  CHECK(number(row, "corners_from_neighbours") == 2);
  CHECK(number(row, "corners_on_edge") == 2);

  // And it says so on its own `repair` line, for a person.
  const Run said = content({"build", mesh, out}, true);
  CHECK_MESSAGE(said.output.find("repair: geometry.uv_degenerate") != std::string::npos,
                said.output);
  CHECK(said.output.find("2 refolded") != std::string::npos);

  // The cube as it comes has nothing to repair, and says that with an empty array.
  const std::string clean = slashes(dir / "clean.glb");
  REQUIRE(write_cube_glb(clean));
  const Run nothing = content({"build", clean, out}, true);
  REQUIRE_MESSAGE(nothing.exit_code == 0, nothing.output);
  CHECK(nothing.output.find("repair:") == std::string::npos);
  const Run nothing_json = content({"build", clean, out});
  const JsonValue* none = nothing_json.result.find("repairs");
  REQUIRE(none != nullptr);
  CHECK(none->size() == 0);

  // build-all carries the same row on the entry's line.
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"point_uv.glb\",\"output\":\"many.clusters\"}]}"));
  const Run all = content({"build-all", manifest});
  REQUIRE_MESSAGE(all.exit_code == 0, all.output);
  REQUIRE(all.lines.size() == 2);
  const JsonValue* entry_repairs = all.lines[0].find("repairs");
  REQUIRE(entry_repairs != nullptr);
  REQUIRE(entry_repairs->size() == 1);
  CHECK(number((*entry_repairs)[0], "refolded") == 2);
}

TEST_CASE(
    "engine-content: a zero-area triangle is dropped and reported, a repeated index refused") {
  const test::TempDir tmp("engine_content_zero_area_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string out = slashes(dir / "out.clusters");

  // A collinear triangle in the first primitive (face 2) and a coincident one in the second (face
  // 4): before the repair the build refused this file as `geometry.degenerate_triangle`, on the
  // first of them.
  const std::string mesh = slashes(dir / "zero_area.glb");
  REQUIRE(write_cube_glb(mesh, CubeOptions{.collinear_face = 2, .coincident_face = 4}));
  const Run repaired = content({"build", mesh, out});
  REQUIRE_MESSAGE(repaired.exit_code == 0, repaired.output);
  CHECK(number(repaired.result, "warnings") == 0);  // a repair is not a warning
  CHECK(number(repaired.result, "triangles") == 10);
  const JsonValue* repairs = repaired.result.find("repairs");
  REQUIRE(repairs != nullptr);
  REQUIRE(repairs->size() == 1);  // and nothing for the UV repair: every face keeps its island
  const JsonValue& row = (*repairs)[0];
  CHECK(text_of(row, "rule") == "geometry.zero_area");
  CHECK(number(row, "triangles") == 2);
  CHECK(number(row, "collinear") == 1);
  CHECK(number(row, "coincident") == 1);
  CHECK(number(row, "dropped") == 2);
  CHECK(number(row, "unrepaired") == 0);
  const Run said = content({"build", mesh, out}, true);
  CHECK_MESSAGE(said.output.find("repair: geometry.zero_area") != std::string::npos, said.output);
  CHECK(said.output.find("2 dropped") != std::string::npos);
  CHECK(said.output.find("degenerate_triangle") == std::string::npos);

  // build-all carries the same row on the entry's line.
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"zero_area.glb\",\"output\":\"many.clusters\"}]}"));
  const Run all = content({"build-all", manifest});
  REQUIRE_MESSAGE(all.exit_code == 0, all.output);
  const JsonValue* entry_repairs = all.lines[0].find("repairs");
  REQUIRE(entry_repairs != nullptr);
  REQUIRE(entry_repairs->size() == 1);
  CHECK(number((*entry_repairs)[0], "dropped") == 2);

  // A repeated index is still refused, with the same rule, after the repair has run and saying
  // what it removed — so whoever reads it knows this one is a different fault.
  const std::string repeated = slashes(dir / "repeated.glb");
  REQUIRE(write_cube_glb(repeated, CubeOptions{.collinear_face = 2, .repeated_index_face = 5}));
  const Run refused = content({"build", repeated, slashes(dir / "refused.clusters")}, true);
  CHECK(refused.exit_code == 1);
  CHECK_MESSAGE(refused.output.find("geometry.degenerate_triangle") != std::string::npos,
                refused.output);
  CHECK(refused.output.find("primitive 1 of") != std::string::npos);
  // Face 5's corners are vertices 20..23 of the file; the import gives each primitive its own copy
  // of the vertices it reads, so in the second primitive they are 44..47.
  CHECK_MESSAGE(refused.output.find("triangle 5 is degenerate: indices 44 46 46 repeat a vertex") !=
                    std::string::npos,
                refused.output);
  CHECK(refused.output.find("the zero-area repair ran first: it found 1 triangle") !=
        std::string::npos);
  CHECK(refused.output.find("1 collinear and 0 with coincident corners, and removed 1") !=
        std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "refused.clusters"));

  // A primitive with no area at all (six primitives, one face each; face 3 flat): the repair drops
  // one of its two triangles and keeps the other rather than empty the primitive, and the build
  // refuses it, naming the primitive.
  const std::string flat = slashes(dir / "flat.glb");
  REQUIRE(write_cube_glb(flat, CubeOptions{.primitives = 6, .flat_face = 3}));
  const Run no_area = content({"build", flat, slashes(dir / "flat.clusters")}, true);
  CHECK(no_area.exit_code == 1);
  CHECK_MESSAGE(
      no_area.output.find("geometry.degenerate_triangle: primitive 3 of") != std::string::npos,
      no_area.output);
  CHECK(no_area.output.find("has no triangle with any area") != std::string::npos);
  CHECK(no_area.output.find("it found 2 triangles") != std::string::npos);
  CHECK(no_area.output.find("0 collinear and 2 with coincident corners, and removed 1") !=
        std::string::npos);
}

TEST_CASE("engine-content: stats counts atlas islands, not the pieces a hard edge makes") {
  const test::TempDir tmp("engine_content_crease_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "card.glb");
  const std::string out = slashes(dir / "card.clusters");
  REQUIRE(write_card_glb(mesh));
  const Run built = content({"build", mesh, out});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);
  CHECK(number(built.result, "vertices") == 8);  // the weld kept the crease's copies apart
  const Run stats = content({"stats", out});
  REQUIRE_MESSAGE(stats.exit_code == 0, stats.output);
  const JsonValue* atlas = stats.result.find("atlas");
  REQUIRE(atlas != nullptr);
  // One island of half the atlas (two quarters, 8,388,608 texels), and no seam: the halves agree
  // about the UV along the fold, so a sample crossing it stays in the same part of the texture.
  CHECK(number(*atlas, "islands") == 1);
  CHECK(number(*atlas, "seam_vertices") == 0);
  const JsonValue* smallest = atlas->find("smallest_island_texels_4096");
  REQUIRE(smallest != nullptr);
  f64 texels = 0.0;
  REQUIRE(smallest->get_f64(texels));
  CHECK(texels == doctest::Approx(8388608.0));
}

TEST_CASE("engine-content: stats reports the metrics of a container") {
  const test::TempDir tmp("engine_content_stats_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string out = slashes(dir / "cube.clusters");
  REQUIRE(write_cube_glb(mesh));
  const Run built = content({"build", mesh, out, "--max-triangles", "4"});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);

  const Run stats = content({"stats", out});
  REQUIRE_MESSAGE(stats.exit_code == 0, stats.output);
  REQUIRE_MESSAGE(stats.result.is_object(), stats.output);
  for (const char* key :
       {"path", "clusters", "lod_levels", "level_clusters", "groups", "leaf_triangles",
        "triangles_per_cluster", "source_vertices", "referenced_source_vertices",
        "cluster_vertices", "vertex_duplication", "bytes", "quantization", "materials", "images",
        "image_detail", "source_path", "source_hash", "build_key"}) {
    CHECK_MESSAGE(stats.result.find(key) != nullptr, "stats has no \"" << key << "\"");
  }
  const u64 clusters = number(stats.result, "clusters");
  CHECK(clusters == number(built.result, "clusters"));

  // The per-level counts and the histogram both account for every cluster exactly once.
  const JsonValue* levels = stats.result.find("level_clusters");
  REQUIRE(levels != nullptr);
  REQUIRE(levels->is_array());
  CHECK(levels->size() == number(stats.result, "lod_levels"));
  u64 level_total = 0;
  for (usize i = 0; i < levels->size(); ++i) {
    u64 count = 0;
    REQUIRE((*levels)[i].get_u64(count));
    level_total += count;
  }
  CHECK(level_total == clusters);

  const JsonValue* per_cluster = stats.result.find("triangles_per_cluster");
  REQUIRE(per_cluster != nullptr);
  REQUIRE(per_cluster->is_object());
  const u64 min = number(*per_cluster, "min");
  const u64 median = number(*per_cluster, "median");
  const u64 max = number(*per_cluster, "max");
  CHECK(min >= 1);
  CHECK(min <= median);
  CHECK(median <= max);
  CHECK(max <= 4);  // --max-triangles 4
  const JsonValue* histogram = per_cluster->find("histogram");
  REQUIRE(histogram != nullptr);
  REQUIRE(histogram->is_array());
  u64 histogram_total = 0;
  u64 triangle_total = 0;
  u64 previous = 0;
  for (usize i = 0; i < histogram->size(); ++i) {
    const JsonValue& bucket = (*histogram)[i];
    const u64 triangles = number(bucket, "triangles");
    const u64 count = number(bucket, "clusters");
    CHECK(triangles >= previous);  // one entry per distinct count, ascending
    previous = triangles;
    CHECK(count >= 1);
    histogram_total += count;
    triangle_total += triangles * count;
  }
  CHECK(histogram_total == clusters);
  CHECK(triangle_total == number(*per_cluster, "total"));

  // The duplication ratio and the grid are the numbers the container carries.
  geometry::ClusterFileData data;
  std::string error;
  REQUIRE_MESSAGE(geometry::read_cluster_file(out, data, &error), error);
  CHECK(number(stats.result, "source_vertices") == data.mesh.mesh.source_vertex_count);
  CHECK(number(stats.result, "cluster_vertices") == data.mesh.mesh.vertices.size());
  // The duplication ratio counts the source vertices the clusters actually name, not the
  // container's per-primitive sum, so a merged mesh's ratio still reads as a ratio.
  std::vector<u32> referenced(data.mesh.mesh.vertex_source.begin(),
                              data.mesh.mesh.vertex_source.end());
  std::sort(referenced.begin(), referenced.end());
  referenced.erase(std::unique(referenced.begin(), referenced.end()), referenced.end());
  CHECK(number(stats.result, "referenced_source_vertices") == referenced.size());
  CHECK(number(stats.result, "referenced_source_vertices") <=
        number(stats.result, "source_vertices"));
  const JsonValue* ratio = stats.result.find("vertex_duplication");
  REQUIRE(ratio != nullptr);
  f64 duplication = 0.0;
  REQUIRE(ratio->get_f64(duplication));
  CHECK(duplication == doctest::Approx(static_cast<f64>(data.mesh.mesh.vertices.size()) /
                                       static_cast<f64>(referenced.size())));
  CHECK(duplication >= 1.0);  // every cluster vertex is a copy of one source vertex
  const JsonValue* quantization = stats.result.find("quantization");
  REQUIRE(quantization != nullptr);
  const JsonValue* grid_step = quantization->find("step");
  REQUIRE(grid_step != nullptr);
  f64 step = 0.0;
  REQUIRE(grid_step->get_f64(step));
  CHECK(step == doctest::Approx(static_cast<f64>(data.mesh.mesh.quant_scale)));

  // The levels' vertices outside the finest one's box (G355): read back from the container, they
  // are what the build of this one primitive counted.
  const JsonValue* stats_loose = stats.result.find("loose_islands");
  const JsonValue* built_loose = built.result.find("loose_islands");
  REQUIRE(stats_loose != nullptr);
  REQUIRE(built_loose != nullptr);
  CHECK(number(*stats_loose, "outside") == number(*built_loose, "outside"));
  f64 stats_farthest = -1.0, built_farthest = -2.0;
  REQUIRE(stats_loose->find("outside_farthest_m") != nullptr);
  REQUIRE(stats_loose->find("outside_farthest_m")->get_f64(stats_farthest));
  REQUIRE(built_loose->find("outside_farthest_m") != nullptr);
  REQUIRE(built_loose->find("outside_farthest_m")->get_f64(built_farthest));
  CHECK(stats_farthest == built_farthest);

  // How tightly the clusters hold their triangles (R546): the build measured the mesh it wrote, so
  // the container read back says the same, figure for figure.
  const JsonValue* stats_shape = stats.result.find("cluster_shape");
  const JsonValue* built_shape = built.result.find("cluster_shape");
  REQUIRE(stats_shape != nullptr);
  REQUIRE(built_shape != nullptr);
  CHECK(write_json(*stats_shape) == write_json(*built_shape));
  const JsonValue* every_level = stats_shape->find("all_levels");
  REQUIRE(every_level != nullptr);
  CHECK(number(*every_level, "clusters") == clusters);

  // The bytes add up to the file, section by section, with the header and the alignment named.
  const JsonValue* bytes = stats.result.find("bytes");
  REQUIRE(bytes != nullptr);
  CHECK(number(*bytes, "total") == std::filesystem::file_size(out));
  CHECK(number(*bytes, "total") == number(*bytes, "header") + number(*bytes, "section_table") +
                                       number(*bytes, "payloads") + number(*bytes, "padding"));
  const JsonValue* sections = bytes->find("sections");
  REQUIRE(sections != nullptr);
  REQUIRE(sections->is_array());
  CHECK(sections->size() == 33);
  u64 section_total = 0;
  for (usize i = 0; i < sections->size(); ++i)
    section_total += number((*sections)[i], "bytes");
  CHECK(section_total == number(*bytes, "payloads"));

  // The canonical ids. The cube's two primitives are imported as two blocks of 24 vertices at the
  // cube's 8 corners; each primitive names three faces, so the weld keeps 12 vertices of each —
  // 24 source vertices, three at every corner (a face's normal is its own). Derived ids name the
  // corners: 8 of them, every source vertex sharing its corner's with two others, 16 of the 24 the
  // duplicates the per-face normals cost, and no id anywhere at two positions.
  const JsonValue* identity = stats.result.find("identity");
  REQUIRE(identity != nullptr);
  CHECK(text_of(*identity, "source") == "position_weld");
  CHECK(number(*identity, "ids") == data.mesh.mesh.vertices.size());
  CHECK(number(*identity, "bytes") == data.mesh.mesh.vertices.size() * 4);
  CHECK(number(*identity, "source_vertices") == 24);
  CHECK(number(*identity, "distinct_ids") == 8);
  CHECK(number(*identity, "sharing") == 24);
  CHECK(number(*identity, "duplicates") == 16);
  CHECK(number(*identity, "largest_share") == 3);
  CHECK(number(*identity, "without_id") == 0);
  CHECK(number(*identity, "ids_at_several_positions") == 0);

  // The page table and the fly-in sweep: one page for a cube, a child-page histogram that adds
  // up to the pages, and one step per camera position, each drawing something and asking only
  // for pages it does not have.
  const JsonValue* page_stats = stats.result.find("pages");
  REQUIRE(page_stats != nullptr);
  CHECK(number(*page_stats, "count") == 1);
  CHECK(number(*page_stats, "root_pages") == 1);
  CHECK(number(*page_stats, "oversized") == 0);
  const JsonValue* child_histogram = page_stats->find("child_pages_histogram");
  REQUIRE(child_histogram != nullptr);
  REQUIRE(child_histogram->is_array());
  u64 histogram_pages = 0;
  for (usize i = 0; i < child_histogram->size(); ++i)
    histogram_pages += number((*child_histogram)[i], "pages");
  CHECK(histogram_pages == number(*page_stats, "count"));
  const JsonValue* streaming = page_stats->find("streaming");
  REQUIRE(streaming != nullptr);
  CHECK(number(*streaming, "steps") == 32);
  CHECK(number(*streaming, "budget_bytes") > 0);
  const JsonValue* steps = streaming->find("steps_detail");
  REQUIRE(steps != nullptr);
  REQUIRE(steps->is_array());
  CHECK(steps->size() == 32);
  u64 previous_clusters = 0;
  for (usize i = 0; i < steps->size(); ++i) {
    const JsonValue& entry = (*steps)[i];
    CHECK(number(entry, "clusters") >= 1);
    CHECK(number(entry, "pages_needed") >= 1);
    CHECK(number(entry, "pages_needed") <= number(*page_stats, "count"));
    CHECK(number(entry, "resident") >= 1);  // the root is never evicted
    CHECK(number(entry, "drawn") >= 1);
    // The camera flies in, so the ideal cut never coarsens from one step to the next.
    CHECK(number(entry, "clusters") >= previous_clusters);
    previous_clusters = number(entry, "clusters");
  }

  CHECK(content({"stats", mesh}, true).exit_code == 1);  // a GLB is not a container
  CHECK(content({"stats"}, true).exit_code == 2);
  CHECK(content({"stats", out, "--extra"}, true).exit_code == 2);
}

TEST_CASE("engine-content: failures and usage errors have their own exit codes") {
  const test::TempDir tmp("engine_content_error_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string out = slashes(dir / "out.clusters");

  const Run missing = content({"build", slashes(dir / "missing.glb"), out}, true);
  CHECK(missing.exit_code == 1);
  CHECK(missing.output.find("engine-content:") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(out));

  const std::string mesh = slashes(dir / "cube.glb");
  REQUIRE(write_cube_glb(mesh));
  const Run unwritable = content({"build", mesh, slashes(dir / "no/such/dir/out.clusters")}, true);
  CHECK(unwritable.exit_code == 1);
  CHECK(unwritable.output.find("cannot write") != std::string::npos);

  const Run not_a_cluster_file = content({"info", mesh}, true);
  CHECK(not_a_cluster_file.exit_code == 1);
  CHECK(not_a_cluster_file.output.find("magic") != std::string::npos);
  const Run info_missing = content({"info", slashes(dir / "missing.clusters")}, true);
  CHECK(info_missing.exit_code == 1);

  CHECK(content({}, true).exit_code == 2);
  CHECK(content({"frobnicate"}, true).exit_code == 2);
  CHECK(content({"build"}, true).exit_code == 2);
  CHECK(content({"build", mesh}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--nope"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--max-triangles"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--max-triangles", "many"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--max-triangles", "3"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--max-vertices", "999"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--jobs"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--jobs", "lots"}, true).exit_code == 2);
  CHECK(content({"build", mesh, out, "--jobs", "99999"}, true).exit_code == 2);
  CHECK(content({"build-all"}, true).exit_code == 2);
  CHECK(content({"build-all", "a.json", "b.json"}, true).exit_code == 2);
  CHECK(content({"build-all", "a.json", "--nope"}, true).exit_code == 2);
  CHECK(content({"info"}, true).exit_code == 2);
  CHECK(content({"info", out, "--extra"}, true).exit_code == 2);
  CHECK(content({"--help"}).exit_code == 0);
}

// A host's `--log <category>=info` is heard (roadmap T322). A line passes its category's own level
// and the global floor both (core/log's Category::enabled), and engine-content set the floor to
// warn before it applied the spec, so `--log assets=info` raised the category and printed none of
// its info lines. The host's reading (log::apply_host_level_spec) puts the floor at the spec's
// lowest level and holds every category the spec does not name at warnings. No device is opened.
TEST_CASE(
    "engine-content: --log <category>=info prints that category's info lines and no other's") {
  const test::TempDir tmp("engine_content_tests");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "two_roots.glb");
  REQUIRE(write_cube_glb(mesh, CubeOptions{.two_roots = true}));
  const std::string said = "glTF scene of several mesh roots imported as one mesh";

  // No spec: warnings and up, so the import's info line is not printed.
  const Run plain =
      content({"build", mesh, slashes(dir / "plain.clusters")}, /*merge_stderr=*/true);
  REQUIRE_MESSAGE(plain.exit_code == 0, plain.output);
  CHECK_MESSAGE(plain.output.find(said) == std::string::npos, plain.output);

  // The category named at info: its line, and no info line of any category the spec did not name.
  const Run heard =
      content({"build", mesh, slashes(dir / "heard.clusters"), "--log", "assets=info"}, true);
  REQUIRE_MESSAGE(heard.exit_code == 0, heard.output);
  // A text record is `HH:MM:SS.mmm <level> <category> [t<n>] <message> <fields>`, the level padded
  // to five characters (core/log's format_text), so a line is read by its fields, never by a
  // fixed run of spaces. Lines that are not records (the tool's own output) start otherwise.
  const auto record_of = [](const std::string& line, std::string& level, std::string& category) {
    std::istringstream fields(line);
    std::string time;
    std::string thread;
    if (!(fields >> time >> level >> category >> thread)) return false;
    return time.size() == 12 && time[2] == ':' && time[5] == ':' && time[8] == '.' &&
           thread.size() > 3 && thread.front() == '[' && thread[1] == 't' && thread.back() == ']';
  };
  bool said_by_assets = false;
  usize info_records = 0;
  std::istringstream lines(heard.output);
  for (std::string line; std::getline(lines, line);) {
    std::string level;
    std::string category;
    if (!record_of(line, level, category) || level != "info") continue;
    ++info_records;
    CHECK_MESSAGE(category == "assets", line);
    if (line.find(said) != std::string::npos) said_by_assets = category == "assets";
  }
  CHECK_MESSAGE(said_by_assets, heard.output);
  CHECK(info_records >= 1u);

  // A bare level is every category's, as it always was.
  const Run every =
      content({"build", mesh, slashes(dir / "every.clusters"), "--log", "info"}, true);
  REQUIRE_MESSAGE(every.exit_code == 0, every.output);
  CHECK_MESSAGE(every.output.find(said) != std::string::npos, every.output);

  // A malformed spec is a usage error that names the entry and changes nothing: no build, and not
  // the flood of every category's lines a trace sink under the default floor would print.
  const Run typo =
      content({"build", mesh, slashes(dir / "typo.clusters"), "--log", "assets=loud"}, true);
  CHECK(typo.exit_code == 2);
  CHECK_MESSAGE(typo.output.find("malformed log level entry 'assets=loud'") != std::string::npos,
                typo.output);
  CHECK_MESSAGE(typo.output.find(said) == std::string::npos, typo.output);
  CHECK_FALSE(std::filesystem::exists(dir / "typo.clusters"));
}

#if ENGINE_CONTENT_DWELLINGS
TEST_CASE("engine-content dwelling: --help prints its usage, a dashed output is refused (T210)") {
  // `dwelling --help` once took `--help` for its output directory and wrote house.structure.json,
  // house.plan.txt and house.walk.json into a folder of that name where it ran. Every refusal
  // below is checked before anything is written; the one run that writes, writes into scratch.
  for (const char* flag : {"--help", "-h"}) {
    CAPTURE(flag);
    const Run help = content({"dwelling", flag});
    CHECK(help.exit_code == 0);
    CHECK(help.output.find("usage: engine-content dwelling <out-dir>") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(flag));
  }
  CHECK(content({"dwelling", "-x"}, true).exit_code == 2);
  CHECK_FALSE(std::filesystem::exists("-x"));
  CHECK(content({"dwelling", "--nope"}, true).exit_code == 2);
  CHECK_FALSE(std::filesystem::exists("--nope"));
  test::TempDir dir("dwelling-dash");
  const std::string out = dir.file("out");
  const Run named = content({"dwelling", out, "--name", "--help"}, true);
  CHECK(named.exit_code == 2);
  CHECK(named.output.find("begins with a dash") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(out + "/--help.structure.json"));
  // And the ordinary run still writes its three files where it is told.
  const Run house = content({"dwelling", out});
  REQUIRE(house.exit_code == 0);
  for (const char* file : {"house.structure.json", "house.plan.txt", "house.walk.json"})
    CHECK(std::filesystem::exists(out + "/" + file));
}
#endif

// ---- C62: content classes (docs/content-classes.md, "How it travels through derived data") ----
//
// Neutral data only: the checker cube, a 4x4 checker PNG made here, and an engine category used as
// a name (`violence: mild`), so `build` needs no categories file.

namespace {

// The `.tex` files under a derived-data root, sorted.
std::vector<std::string> textures_in(const std::string& ddc) {
  std::vector<std::string> out;
  const std::filesystem::path dir = std::filesystem::path(ddc) / "textures";
  std::error_code ec;
  if (!std::filesystem::exists(dir, ec)) return out;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
    if (entry.path().extension() == ".tex") out.push_back(slashes(entry.path()));
  std::sort(out.begin(), out.end());
  return out;
}

bool write_checker_png(const std::string& path) {
  Vector<u8> pixels(4 * 4 * 4);
  for (u32 i = 0; i < 16; ++i) {
    const u8 v = ((i + i / 4) & 1) != 0 ? 200 : 60;
    pixels[i * 4 + 0] = v;
    pixels[i * 4 + 1] = v;
    pixels[i * 4 + 2] = v;
    pixels[i * 4 + 3] = 255;
  }
  Vector<u8> png;
  if (!image::encode_png(4, 4, 4, std::span<const u8>(pixels.data(), pixels.size()), png))
    return false;
  std::ofstream file(path, std::ios::binary);
  file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  return file.good();
}

}  // namespace

TEST_CASE("engine-content: a classified source's line and info name its class; others do not") {
  const test::TempDir tmp("engine_content_classes");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  REQUIRE(write_cube_glb(mesh));

  const Run plain = content({"build", mesh, slashes(dir / "plain.clusters")});
  REQUIRE_MESSAGE(plain.exit_code == 0, plain.output);
  CHECK(plain.result.find("content_classes") == nullptr);
  const Run plain_info = content({"info", slashes(dir / "plain.clusters")});
  REQUIRE_MESSAGE(plain_info.exit_code == 0, plain_info.output);
  CHECK(plain_info.result.find("content_classes") == nullptr);

  REQUIRE(write_text(slashes(dir / "cube.provenance.json"),
                     R"({"name":"cube","content_classes":{"violence":"mild"}})"));
  const std::string out = slashes(dir / "classed.clusters");
  const Run built = content({"build", mesh, out});
  REQUIRE_MESSAGE(built.exit_code == 0, built.output);
  CHECK(number(built.result, "build_key") != number(plain.result, "build_key"));
  const JsonValue* line = built.result.find("content_classes");
  REQUIRE_MESSAGE(line != nullptr, built.output);
  CHECK(line->find("levels")->find("violence")->as_string() == "mild");
  const Run info = content({"info", out});
  REQUIRE_MESSAGE(info.exit_code == 0, info.output);
  const JsonValue* recorded = info.result.find("content_classes");
  REQUIRE_MESSAGE(recorded != nullptr, info.output);
  CHECK(recorded->find("levels")->find("violence")->as_string() == "mild");
  const JsonValue* ladders = recorded->find("categories");
  REQUIRE(ladders != nullptr);
  REQUIRE(ladders->size() == 1u);
  CHECK((*ladders)[0].find("name")->as_string() == "violence");
  CHECK((*ladders)[0].find("levels")->size() == 3u);  // none, mild, graphic, by name
  bool named = false;
  for (usize s = 0; s < info.result.find("sections")->size(); ++s)
    named =
        named || (*info.result.find("sections"))[s].find("name")->as_string() == "content_classes";
  CHECK(named);

  // A sidecar that cannot be read refuses the build, naming it, and writes nothing.
  REQUIRE(
      write_text(slashes(dir / "cube.provenance.json"), R"({"content_classes":{"glow":"on"}})"));
  const Run refused = content({"build", mesh, slashes(dir / "refused.clusters")}, true);
  CHECK(refused.exit_code != 0);
  CHECK(refused.output.find("content.class") != std::string::npos);
  CHECK(refused.output.find("cube.provenance.json") != std::string::npos);
  CHECK_FALSE(std::filesystem::exists(dir / "refused.clusters"));
}

// G335 (geometry.md, "Shape masks"): the masks are built beside a container whose material asks,
// where the build has a root; a mesh that asks for none has the line, the sections and the folders
// it had.
TEST_CASE("engine-content: a material's ask builds the mesh's shape masks, and no other mesh's") {
  const test::TempDir tmp("engine_content_shape");
  const std::filesystem::path dir = tmp.native();
  const std::string plain = slashes(dir / "plain.glb");
  const std::string asking = slashes(dir / "asking.glb");
  REQUIRE(write_cube_glb(plain));
  REQUIRE(write_cube_glb(asking, CubeOptions{.shape_masks = true}));
  const std::string ddc = slashes(dir / "ddc");

  const Run without =
      content({"build", plain, slashes(dir / "plain.clusters"), "--ddc", ddc, "--no-textures"});
  REQUIRE_MESSAGE(without.exit_code == 0, without.output);
  CHECK(without.result.find("shape_masks") == nullptr);
  CHECK_FALSE(std::filesystem::exists(dir / "ddc" / "shape"));

  const std::string out = slashes(dir / "asking.clusters");
  const Run with = content({"build", asking, out, "--ddc", ddc, "--no-textures"});
  REQUIRE_MESSAGE(with.exit_code == 0, with.output);
  const JsonValue* masks = with.result.find("shape_masks");
  REQUIRE_MESSAGE(masks != nullptr, with.output);
  CHECK(text_of(*masks, "status") == "built");
  CHECK(number(*masks, "triangles") == 12);
  CHECK(number(*masks, "not_turning") == 0);
  CHECK(number(*masks, "bytes") == 40u + 4u * number(*masks, "vertices"));
  CHECK(std::filesystem::exists(text_of(*masks, "path")));
  const Run again = content({"build", asking, out, "--ddc", ddc, "--no-textures"});
  REQUIRE_MESSAGE(again.exit_code == 0, again.output);
  REQUIRE(again.result.find("shape_masks") != nullptr);
  CHECK(text_of(*again.result.find("shape_masks"), "status") == "skipped");

  // With no root there is nowhere to put them, and the container says it asks all the same.
  const std::string rootless = slashes(dir / "rootless.clusters");
  const Run bare = content({"build", asking, rootless});
  REQUIRE_MESSAGE(bare.exit_code == 0, bare.output);
  CHECK(bare.result.find("shape_masks") == nullptr);
  CHECK(file_bytes(rootless) == file_bytes(out));

  // A manifest: the asking mesh's line has them and the other's does not.
  const std::string manifest = slashes(dir / "meshes.json");
  REQUIRE(write_text(manifest,
                     "{\"meshes\":[{\"source\":\"plain.glb\",\"output\":\"a.clusters\"},"
                     "{\"source\":\"asking.glb\",\"output\":\"b.clusters\"}]}"));
  const Run all = content({"build-all", manifest, "--ddc", ddc, "--no-textures"});
  REQUIRE_MESSAGE(all.exit_code == 0, all.output);
  REQUIRE_MESSAGE(all.lines.size() == 3, all.output);
  CHECK(all.lines[0].find("shape_masks") == nullptr);
  REQUIRE_MESSAGE(all.lines[1].find("shape_masks") != nullptr, all.output);
  // The same bytes as `out`, so the same masks, found.
  CHECK(text_of(*all.lines[1].find("shape_masks"), "status") == "skipped");
}

TEST_CASE("engine-content: an image's sidecar classes its texture and never moves the container") {
  const test::TempDir tmp("engine_content_classes");
  const std::filesystem::path dir = tmp.native();
  const std::string mesh = slashes(dir / "cube.glb");
  const std::string ddc = slashes(dir / "ddc");
  CubeOptions options;
  options.external_image = true;  // the glTF names textures/not_there.png
  REQUIRE(write_cube_glb(mesh, options));
  std::filesystem::create_directories(dir / "textures");
  REQUIRE(write_checker_png(slashes(dir / "textures" / "not_there.png")));

  const Run neutral = content({"build", mesh, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(neutral.exit_code == 0, neutral.output);
  const std::vector<std::string> before = textures_in(ddc);
  REQUIRE(before.size() == 1u);
  const Run neutral_tex = content({"info", before[0]});
  REQUIRE_MESSAGE(neutral_tex.exit_code == 0, neutral_tex.output);
  CHECK(neutral_tex.result.find("content_classes") == nullptr);
  const std::string container = file_bytes(text_of(neutral.result, "path"));

  // The image gains a class: the container is the same entry with the same bytes, and the image
  // has a texture of its own, keyed apart, carrying section 6.
  REQUIRE(write_text(slashes(dir / "textures" / "not_there.provenance.json"),
                     R"({"content_classes":{"violence":"mild"}})"));
  const Run classed = content({"build", mesh, "--cache", "--ddc", ddc});
  REQUIRE_MESSAGE(classed.exit_code == 0, classed.output);
  CHECK(text_of(classed.result, "path") == text_of(neutral.result, "path"));
  CHECK(number(classed.result, "build_key") == number(neutral.result, "build_key"));
  CHECK(classed.result.find("content_classes") == nullptr);  // the source itself is neutral
  CHECK(file_bytes(text_of(classed.result, "path")) == container);
  const std::vector<std::string> after = textures_in(ddc);
  REQUIRE(after.size() == 2u);
  u32 classified = 0;
  for (const std::string& tex : after) {
    const Run tex_info = content({"info", tex});
    REQUIRE_MESSAGE(tex_info.exit_code == 0, tex_info.output);
    if (const JsonValue* c = tex_info.result.find("content_classes"); c != nullptr) {
      CHECK(c->find("levels")->find("violence")->as_string() == "mild");
      ++classified;
    }
  }
  CHECK(classified == 1u);

  // An image sidecar that cannot be read fails the command.
  REQUIRE(write_text(slashes(dir / "textures" / "not_there.provenance.json"), "{ not json"));
  const Run refused = content({"build", mesh, "--cache", "--ddc", ddc}, true);
  CHECK(refused.exit_code != 0);
  CHECK(refused.output.find("content.class") != std::string::npos);
}

// ---- what holding the borders costs a house's coarsest form (G346) ------------------------------

namespace {

// A house in thirteen materials, one part each: the four walls' plaster, the corner stones in
// steps, a plinth, a course between the storeys, and round every opening a dressing on the wall's
// face, the reveal, the frame and the pane, each sharing a border with the next; the roof; and
// brackets, open-backed boxes that stand on the walls and share no corner with them. One cell is an
// eighth of a unit, and every point is moved by a few 512ths, so that nothing is quite flat.
constexpr u32 k_house_parts = 13;
constexpr i32 k_house_wide = 88;
constexpr i32 k_house_deep = 64;
constexpr i32 k_house_high = 48;

struct HousePoint {
  i32 x = 0;
  i32 y = 0;
  i32 z = 0;
};

struct House {
  std::vector<std::vector<std::array<HousePoint, 4>>> quads{k_house_parts};
  std::vector<std::array<Vec3, 4>> bracket_quads;

  // A point of wall `side`, `u` along it, `v` up it and `d` behind its face. `u` runs to the right
  // for one who looks at the wall from outside.
  static HousePoint on_wall(u32 side, i32 u, i32 v, i32 d) {
    switch (side) {
      case 0: return {u, v, k_house_deep - d};
      case 1: return {k_house_wide - u, v, d};
      case 2: return {d, v, u};
      default: return {k_house_wide - d, v, k_house_deep - u};
    }
  }
  void quad(u32 part, HousePoint a, HousePoint b, HousePoint c, HousePoint d) {
    quads[part].push_back({a, b, c, d});
  }
};

// The opening a cell is in or beside: how many cells outside its edge (0 in it), over every
// opening of the wall.
i32 cells_from_opening(i32 length, i32 u, i32 v) {
  i32 nearest = 1000;
  for (i32 left = 11; left + 10 <= length - 11; left += 22) {
    for (const i32 low : {10, 32}) {
      const i32 du = u < left ? left - u : (u >= left + 10 ? u - left - 9 : 0);
      const i32 dv = v < low ? low - v : (v >= low + 12 ? v - low - 11 : 0);
      nearest = std::min(nearest, std::max(du, dv));
    }
  }
  return nearest;
}

void add_house_wall(House& house, u32 side) {
  const i32 length = side < 2 ? k_house_wide : k_house_deep;
  const auto at = [side](i32 u, i32 v, i32 d) { return House::on_wall(side, u, v, d); };
  for (i32 v = 0; v < k_house_high; ++v) {
    for (i32 u = 0; u < length; ++u) {
      const i32 from = cells_from_opening(length, u, v);
      const i32 corner = 4 + ((v / 4) % 2) * 3;
      u32 part = side;                                   // plaster
      if (u < corner || u >= length - corner) part = 4;  // the corner stones
      if (v < 6) part = 5;                               // the plinth
      if (v >= 26 && v < 28) part = 6;                   // the course
      if (from == 1 || from == 2) part = 7;              // the dressing
      if (from != 0) {
        house.quad(part, at(u, v, 0), at(u + 1, v, 0), at(u + 1, v + 1, 0), at(u, v + 1, 0));
        continue;
      }
      // Inside an opening: the frame's outer cells, the pane, and a reveal two cells deep where
      // the next cell is wall.
      const bool left = cells_from_opening(length, u - 1, v) != 0;
      const bool right = cells_from_opening(length, u + 1, v) != 0;
      const bool below = cells_from_opening(length, u, v - 1) != 0;
      const bool above = cells_from_opening(length, u, v + 1) != 0;
      house.quad(left || right || below || above ? 9u : 10u, at(u, v, 2), at(u + 1, v, 2),
                 at(u + 1, v + 1, 2), at(u, v + 1, 2));
      for (i32 d = 0; d < 2; ++d) {
        if (left) house.quad(8, at(u, v, d + 1), at(u, v + 1, d + 1), at(u, v + 1, d), at(u, v, d));
        if (right) {
          house.quad(8, at(u + 1, v, d), at(u + 1, v + 1, d), at(u + 1, v + 1, d + 1),
                     at(u + 1, v, d + 1));
        }
        if (below)
          house.quad(8, at(u, v, d), at(u + 1, v, d), at(u + 1, v, d + 1), at(u, v, d + 1));
        if (above) {
          house.quad(8, at(u, v + 1, d + 1), at(u + 1, v + 1, d + 1), at(u + 1, v + 1, d),
                     at(u, v + 1, d));
        }
      }
    }
  }
  // Four brackets a wall, between the openings: a face and four sides, the back open and a little
  // off the wall, at quarter cells so that no corner is one of the wall's.
  for (i32 b = 0; b < 4; ++b) {
    const f32 u0 = static_cast<f32>(8 + b * (length - 18) / 3) + 0.25f;
    const f32 corners[4][2] = {
        {u0, 28.75f}, {u0 + 1.5f, 28.75f}, {u0 + 1.5f, 30.25f}, {u0, 30.25f}};
    const auto point = [&](u32 k, f32 out) {
      const f32 u = corners[k][0];
      const f32 y = corners[k][1] / 8.0f;
      const f32 wide = static_cast<f32>(k_house_wide);
      const f32 deep = static_cast<f32>(k_house_deep);
      if (side == 0) return Vec3{u / 8.0f, y, (deep + out) / 8.0f};
      if (side == 1) return Vec3{(wide - u) / 8.0f, y, -out / 8.0f};
      if (side == 2) return Vec3{-out / 8.0f, y, u / 8.0f};
      return Vec3{(wide + out) / 8.0f, y, (deep - u) / 8.0f};
    };
    house.bracket_quads.push_back({point(0, 2.0f), point(1, 2.0f), point(2, 2.0f), point(3, 2.0f)});
    for (u32 k = 0; k < 4; ++k) {
      const u32 next = (k + 1) % 4;
      house.bracket_quads.push_back(
          {point(k, 0.25f), point(next, 0.25f), point(next, 2.0f), point(k, 2.0f)});
    }
  }
}

test::PartBorderWall make_house() {
  House house;
  for (u32 side = 0; side < 4; ++side)
    add_house_wall(house, side);
  for (i32 z = 0; z < k_house_deep; ++z) {
    for (i32 x = 0; x < k_house_wide; ++x) {
      house.quad(11, {x, k_house_high, z}, {x, k_house_high, z + 1}, {x + 1, k_house_high, z + 1},
                 {x + 1, k_house_high, z});
    }
  }

  // Four vertices a quad: the import's weld makes one of those that agree.
  test::PartBorderWall out;
  const auto add = [&out](const std::array<Vec3, 4>& corners) {
    const u32 first = out.positions.size();
    for (const Vec3& p : corners) {
      out.positions.push_back(p);
      out.uvs.push_back(Vec2{(p.x + p.z) / 16.0f, (p.y + p.z) / 16.0f});
    }
    test::add_wall_quad(out, first, first + 1, first + 2, first + 3);
  };
  const auto place = [](HousePoint p) {
    const auto grain = [&p](i32 a, i32 b, i32 c) {
      return static_cast<f32>(((p.x * a + p.y * b + p.z * c) % 7 + 7) % 7 - 3) / 512.0f;
    };
    return Vec3{static_cast<f32>(p.x) / 8.0f + grain(3, 5, 2),
                static_cast<f32>(p.y) / 8.0f + grain(2, 3, 5),
                static_cast<f32>(p.z) / 8.0f + grain(5, 2, 3)};
  };
  for (u32 part = 0; part < k_house_parts; ++part) {
    const u32 first = out.indices.size();
    if (part + 1 == k_house_parts) {
      for (const std::array<Vec3, 4>& q : house.bracket_quads)
        add(q);
    } else {
      for (const std::array<HousePoint, 4>& q : house.quads[part])
        add({place(q[0]), place(q[1]), place(q[2]), place(q[3])});
    }
    out.parts.push_back(test::PartBorderWallPart{first, out.indices.size() - first});
  }
  return out;
}

}  // namespace

// The figures geometry.md's "Part borders" gives for the coarsest form, pinned: what one made-up
// house costs is a fact about the builder, and a change that moves it moves the page too.
TEST_CASE("engine-content: what holding its borders costs a house of thirteen materials") {
  const test::TempDir tmp("engine_content_house");
  REQUIRE(tmp.ok());
  const test::PartBorderWall house = make_house();
  REQUIRE(house.parts.size() == k_house_parts);
  for (const test::PartBorderWallPart& part : house.parts)
    REQUIRE(part.index_count > 0);
  const std::string mesh = test::write_part_border_gltf(house, tmp.path(), "house");
  REQUIRE(!mesh.empty());
  const Run held = content({"build", mesh, tmp.file("held.clusters"), "--part-borders"});
  REQUIRE_MESSAGE(held.exit_code == 0, held.output);
  const Run loose = content({"build", mesh, tmp.file("loose.clusters")});
  REQUIRE_MESSAGE(loose.exit_code == 0, loose.output);
  REQUIRE(held.result.find("part_borders") != nullptr);
  REQUIRE(loose.result.find("part_borders") != nullptr);
  // Taken on MSVC, 2026-12-27.
  CHECK(number(*held.result.find("part_borders"), "positions") == 5416);
  CHECK(number(*loose.result.find("part_borders"), "positions") == 0);
  CHECK(number(held.result, "triangles") == 44128);
  CHECK(number(loose.result, "triangles") == 44128);
  CHECK(number(held.result, "coarsest_triangles") == 11250);
  // 517 until G355 held a grown part to its source's box, which makes other pairs (2026-12-28).
  CHECK(number(loose.result, "coarsest_triangles") == 492);
  MESSAGE("a house of thirteen materials: "
          << number(held.result, "triangles") << " triangles, "
          << number(*held.result.find("part_borders"), "positions")
          << " positions held; the coarsest cut " << number(held.result, "coarsest_triangles")
          << " triangles with the borders held and " << number(loose.result, "coarsest_triangles")
          << " without");
}
