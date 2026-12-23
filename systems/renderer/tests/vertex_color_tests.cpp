// A mesh's vertex colour multiplies its material's base colour (roadmap R244;
// docs/subsystems/renderer.md, "A mesh's vertex colour"; `renderer.material.vertex_color`, off).
// Off a device: what a load collects and what it costs, and which pipelines take the constant. On
// one: a quad with a colour is the quad whose base colour is the product, on every raster path, in
// the reference path tracer, at a traced hit and in a bounce; and with the switch off, or no colour
// to draw, the picture and the buffers are the ones they were.
#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/gfx/device.h>
#include <domain/gfx/vertex_color.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/vertex_colors.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 128;

// **The bounds. Each was chosen from the text and none has met a picture: the first run on a card
// owes every one of them its measured value** (R244).
//
// One code of 255, derived: the two base colours compared differ by the product's rounding (about
// 1e-6), so a pixel moves only where that crosses a byte's edge.
constexpr int k_rounding = 1;
// Chosen: how far, in linear light, a pixel of the reference may be from the product's. A path
// whose lobe is drawn within that rounding of its threshold takes the other one, so one pixel far
// out among thousands at zero is that and not a colour lost; every tinted pixel out is.
constexpr f64 k_reference_apart = 0.002;
// Chosen: how many times nearer to the product's floor than to a white wall's the floor under a
// coloured wall is, summed, once the bounce has gathered `k_bounce_frames`. The bounce is an
// estimate, so its worst pixel is reported and not bounded.
constexpr u64 k_bounce_nearer = 4;
constexpr u32 k_bounce_frames = 32;
// Chosen: a difference nobody could take for rounding, which the tint makes in green and blue.
constexpr int k_plain_to_see = 32;
// By arithmetic at the default field of view: a quad 2 m wide 3 m off covers about 6,700 of the
// 16,384 pixels, and one of the two at 5 m about 2,400. Floors, so that a case has a subject.
constexpr u32 k_near_pixels = 2000;
constexpr u32 k_far_pixels = 500;
// Chosen: of the floor before the wall.
constexpr u32 k_floor_pixels = 1000;

// A tunable set for the length of a scope.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

constexpr const char* k_switch = "renderer.material.vertex_color";

// ---- off a device ------------------------------------------------------------------------------

// A mesh of `vertices` vertices as the collection reads one: its positions' count and its stream.
geometry::ClusterLodMesh made_mesh(u32 vertices, bool stream, u32 color) {
  geometry::ClusterLodMesh out;
  out.mesh.vertices.resize(vertices, Vec3{});
  if (stream) {
    geometry::VertexExtra v;
    v.color = color;
    out.mesh.extra.resize(vertices, v);
  }
  return out;
}

Vector<geometry::ClusterMeshPart> parts_of(const Vector<geometry::ClusterLodMesh>& meshes) {
  Vector<geometry::ClusterMeshPart> out;
  u32 at = 0;
  for (const geometry::ClusterLodMesh& mesh : meshes) {
    geometry::ClusterMeshPart part;
    part.first_vertex = at;
    at += mesh.mesh.vertices.size();
    out.push_back(part);
  }
  return out;
}

SceneVertexColors collected(const Vector<geometry::ClusterLodMesh>& meshes,
                            const geometry::ClusterMesh& merged) {
  const Vector<geometry::ClusterMeshPart> parts = parts_of(meshes);
  SceneVertexColors out;
  collect_vertex_colors(
      std::span<const geometry::ClusterLodMesh>(meshes.data(), meshes.size()),
      std::span<const geometry::ClusterMeshPart>(parts.data(), parts.size()), merged, out);
  return out;
}

bool has_constant(const gfx::Specialization& spec) {
  for (u32 i = 0; i < spec.count; ++i) {
    if (spec.ids[i] == gfx::k_spec_scene_vertex_color) return spec.values[i] == 1u;
  }
  return false;
}

// ---- on a device -------------------------------------------------------------------------------

bool write_file(const std::string& path, const void* data, usize size) {
  std::ofstream f(path, std::ios::binary);
  f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  return f.good();
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((bits >> (8 * i)) & 0xffu));
}

// The quad's four corners' colours, bottom left, bottom right, top right, top left.
struct Corners {
  Vec3 at[4];
};
Corners uniform(Vec3 c) { return Corners{{c, c, c, c}}; }

struct QuadMaterial {
  Vec3 base{0.8f, 0.8f, 0.8f};
  f32 metallic = 0.0f;
  f32 roughness = 1.0f;
};

// A quad of half-width 1 in the XY plane facing +z, with `COLOR_0` as three floats a vertex when
// `colors` is given.
std::string write_quad(const std::filesystem::path& dir, const std::string& name,
                       const QuadMaterial& material, const Corners* colors) {
  std::vector<u8> bin;
  const f32 positions[12] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const f32 uvs[8] = {0, 1, 1, 1, 1, 0, 0, 0};
  for (const f32 v : positions)
    put_f32(bin, v);
  for (const f32 v : normals)
    put_f32(bin, v);
  for (const f32 v : uvs)
    put_f32(bin, v);
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  for (const u16 i : indices) {
    bin.push_back(static_cast<u8>(i & 0xff));
    bin.push_back(static_cast<u8>(i >> 8));
  }
  for (u32 i = 0; i < 4; ++i)
    bin.push_back(0);  // 140 to 144: the colours start on a 4-byte boundary
  if (colors != nullptr) {
    for (const Vec3& c : colors->at) {
      put_f32(bin, c.x);
      put_f32(bin, c.y);
      put_f32(bin, c.z);
    }
  }
  REQUIRE(write_file((dir / (name + ".bin")).string(), bin.data(), bin.size()));
  const auto f = [](f32 v) { return std::to_string(v); };
  const std::string json =
      std::string("{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
                  "\"nodes\":[{\"mesh\":0}],"
                  "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
                  "\"TEXCOORD_0\":2") +
      (colors != nullptr ? ",\"COLOR_0\":4" : "") +
      "},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
      f(material.base.x) + "," + f(material.base.y) + "," + f(material.base.z) +
      ",1],\"metallicFactor\":" + f(material.metallic) +
      ",\"roughnessFactor\":" + f(material.roughness) +
      "}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-1,-1,0],\"max\":[1,1,0]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}" +
      (colors != nullptr
           ? ",{\"bufferView\":4,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"}"
           : "") +
      "],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}" +
      (colors != nullptr ? ",{\"buffer\":0,\"byteOffset\":144,\"byteLength\":48}" : "") +
      "],\"buffers\":[{\"uri\":\"" + name + ".bin\",\"byteLength\":" + std::to_string(bin.size()) +
      "}]}";
  const std::string path = (dir / (name + ".gltf")).string();
  REQUIRE(write_file(path, json.data(), json.size()));
  return path;
}

// A colour that a byte holds exactly, so the product below is the file's to the float's rounding.
const Vec3 k_tint{1.0f, 128.0f / 255.0f, 64.0f / 255.0f};

QuadMaterial times(QuadMaterial m, Vec3 c) {
  m.base = Vec3{m.base.x * c.x, m.base.y * c.y, m.base.z * c.z};
  return m;
}

bool open_device(gfx::Device& device, bool traced) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return false;
  }
  if (traced && !device.features().ray_query) {
    MESSAGE("skipped: " << device.adapter().name << " has no ray queries, so no hit is shaded");
    return false;
  }
  return true;
}

RenderSettings plain_settings(RasterMode mode = RasterMode::Vertex) {
  RenderSettings s;
  s.raster = mode;
  s.shadows = ShadowMode::Off;
  s.dither = false;
  return s;
}

FrameDesc facing(f32 distance) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, distance});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, 0.0f});
  return frame;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  bool made = false;

  // False with `skip` set when the device cannot draw these settings as asked.
  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings,
             std::string& skip) {
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      skip = unavailable_reason(availability, device);
      return false;
    }
    const bool as_asked = settings.raster == RasterMode::Vertex     ? resolved.vertex_path
                          : settings.raster == RasterMode::RayTrace ? resolved.ray_path
                                                                    : true;
    if (!as_asked) {
      skip = "the device resolves this path to another";
      return false;
    }
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), "gpu scene: " << error);
    SceneRenderer::Desc rd;
    rd.width = k_size;
    rd.height = k_size;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), "renderer: " << error);
    made = true;
    return true;
  }

  // The picture and its ids after `frames` frames.
  CapturedFrame shot(FrameDesc frame, u32 frames = 1) {
    std::string error;
    for (u32 i = 0; i + 1 < frames; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    }
    frame.frame_index = frames - 1;
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    CapturedFrame out;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    return out;
  }

  // The mesh the pixel's instance places, or k_no_id where the scene is not.
  u32 mesh_at(const CapturedFrame& picture, u32 pixel) const {
    const u32 instance = picture.ids[pixel * k_id_words];
    if (instance >= data.instances.size()) return k_no_id;
    return data.instances[instance].mesh;
  }

  ~Rig() {
    if (!made) return;
    renderer.destroy();
    scene.destroy();
  }
};

SceneDesc one(const std::string& mesh) {
  SceneDesc desc;
  desc.meshes.push_back(mesh);
  desc.cache = false;
  return desc;
}

int apart(const CapturedFrame& a, const CapturedFrame& b, u32 pixel) {
  int d = 0;
  for (u32 c = 0; c < 3; ++c)
    d = std::max(d, std::abs(int{a.color[pixel * 4 + c]} - int{b.color[pixel * 4 + c]}));
  return d;
}

// Over the pixels where `rig` drew mesh `mesh`.
struct Apart {
  u32 pixels = 0;
  int worst = 0;
  u64 sum = 0;
};
Apart apart_on(const Rig& rig, u32 mesh, const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.color.size() == b.color.size());
  Apart out;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (rig.mesh_at(a, p) != mesh) continue;
    ++out.pixels;
    const int d = apart(a, b, p);
    out.worst = std::max(out.worst, d);
    out.sum += static_cast<u64>(d);
  }
  return out;
}

const char* name_of(RasterMode mode) {
  return mode == RasterMode::Vertex ? "vertex" : mode == RasterMode::Hardware ? "mesh" : "ray";
}

// ---- a colour that says where it was authored --------------------------------------------------

// Red is x and green is y, over -1 to 1. Both are whole numbers of 32nds below, so this is the same
// float wherever it is asked, and a cluster's vertex, whose position is its source's own, says
// which colour it must hold.
Vec4 color_at(Vec3 p) { return Vec4{(p.x + 1.0f) * 0.5f, (p.y + 1.0f) * 0.5f, 1.0f, 1.0f}; }

// The buffer `upload_vertex_streams` fills, and `vertex_color_tint`'s arithmetic over it.
Vector<u32> buffer_of(const SceneData& data) {
  Vector<u32> words;
  for (const geometry::VertexExtra& v : data.lod.mesh.extra) {
    words.push_back(v.tangent);
    words.push_back(v.uv1);
    words.push_back(v.color);
  }
  Vector<u32> table;
  vertex_color_table(data.vertex_colors, table);
  for (const u32 word : table)
    words.push_back(word);
  return words;
}
u32 color_read(const Vector<u32>& words, u32 extra_vertices, u32 mesh, u32 vertex) {
  const u32 table = extra_vertices * 3;
  if (mesh >= words[table]) return geometry::k_vertex_color_white;
  const u32 run = table + 1 + mesh * 4;
  const u32 at = vertex - words[run];
  if (at >= words[run + 1]) return geometry::k_vertex_color_white;
  return words[words[run + 2] + at * words[run + 3]];
}

// Mesh `mesh`'s vertices whose colour is not the one authored at their position (white for a plain
// mesh), and how many of its vertices are a coarse level's.
struct Held {
  u32 vertices = 0;
  u32 coarse = 0;
  u32 wrong = 0;
};
Held held(const SceneData& data, u32 mesh, bool colored) {
  REQUIRE(data.vertex_colors.any());
  const Vector<u32> words = buffer_of(data);
  const geometry::ClusterMesh& merged = data.lod.mesh;
  const geometry::ClusterMeshPart& part = data.parts[mesh];
  Held out;
  for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
    const geometry::ClusterDesc& cluster = merged.clusters[c];
    for (u32 k = 0; k < cluster.vertex_count; ++k) {
      const u32 v = cluster.vertex_offset + k;
      const u32 want = colored ? geometry::encode_color_rgba8(color_at(merged.vertices[v]))
                               : geometry::k_vertex_color_white;
      ++out.vertices;
      if (data.lod.lod[c].level > 0) ++out.coarse;
      if (color_read(words, static_cast<u32>(merged.extra.size()), mesh, v) != want) ++out.wrong;
    }
  }
  return out;
}

}  // namespace

// **What a load collects, and what it costs**: the runs one a mesh, the colours four bytes a vertex
// of the coloured meshes alone, and nothing at all where no mesh has a colour to draw.
TEST_CASE("vertex colour: only the coloured meshes of a scene pay for a colour") {
  const u32 red = 0xff0000ffu;  // RGBA8, R in the low byte
  Vector<geometry::ClusterLodMesh> meshes;
  meshes.push_back(made_mesh(1000, false, 0));
  meshes.push_back(made_mesh(4, true, red));
  meshes.push_back(made_mesh(7, true, geometry::k_vertex_color_white));  // tangents, no colour
  meshes.push_back(made_mesh(3, true, 0xff00ff00u));

  // Several meshes: the merge dropped the stream, so the merged mesh carries none.
  const geometry::ClusterMesh dropped{};
  const SceneVertexColors colors = collected(meshes, dropped);
  REQUIRE(colors.any());
  REQUIRE(colors.runs.size() == 4);
  CHECK(colors.colors.size() == 4 + 3);  // not the thousand vertices beside them, nor the white 7
  CHECK(colors.runs[0].vertex_count == 0);
  CHECK(colors.runs[2].vertex_count == 0);
  CHECK(colors.runs[1].first_vertex == 1000);
  CHECK(colors.runs[1].vertex_count == 4);
  CHECK(colors.runs[1].stride == 1);
  CHECK(colors.runs[3].first_vertex == 1011);
  CHECK(colors.runs[3].vertex_count == 3);

  // The words as the shader reads them: the count, the runs, and each run's own colours where it
  // says they are, from the buffer's start since no stream lies before the table.
  Vector<u32> words;
  vertex_color_table(colors, words);
  REQUIRE(words.size() == 1 + 4 * 4 + 7);
  CHECK(words[0] == 4);
  CHECK(words[1 + 4] == 1000);
  CHECK(words[colors.runs[1].word] == red);
  CHECK(words[colors.runs[1].word + 3] == red);
  CHECK(words[colors.runs[3].word] == 0xff00ff00u);
  CHECK(colors.runs[3].word + 3 == words.size());

  // None coloured: no runs, no table. White says nothing, and neither does an alpha.
  Vector<geometry::ClusterLodMesh> plain;
  plain.push_back(made_mesh(8, false, 0));
  plain.push_back(made_mesh(8, true, 0x00ffffffu));
  const SceneVertexColors none = collected(plain, dropped);
  CHECK_FALSE(none.any());
  CHECK(none.colors.empty());
  vertex_color_table(none, words);
  CHECK(words.empty());
}

// One mesh keeps its imported stream, so its run points into it and no colour is copied.
TEST_CASE("vertex colour: a scene of one mesh draws the colours its stream already holds") {
  Vector<geometry::ClusterLodMesh> meshes;
  meshes.push_back(made_mesh(5, true, 0xff0000ffu));
  const SceneVertexColors colors = collected(meshes, meshes[0].mesh);
  REQUIRE(colors.runs.size() == 1);
  CHECK(colors.colors.empty());
  CHECK(colors.runs[0].first_vertex == 0);
  CHECK(colors.runs[0].vertex_count == 5);
  CHECK(colors.runs[0].word == 2);  // VertexExtra's third word
  CHECK(colors.runs[0].stride == 3);
  Vector<u32> words;
  vertex_color_table(colors, words);
  CHECK(words.size() == 5);  // what the switch adds to a one-mesh scene's buffer: twenty bytes
}

// **A coarse level's vertex holds the colour of the vertex it is.** A saddle of 8,192 triangles
// whose colour says where it was authored, built into its levels, laid out in pages (which reorders
// every stream) and written as a container: each vertex of each level is read as the shader reads
// it, in a scene of the one mesh, whose stream is uploaded, and behind another mesh, where the
// colours are copied out. Then a glTF without the cache, into it and out of it.
TEST_CASE("vertex colour: every level's vertices hold the colour authored at them") {
  const test::TempDir tmp("renderer_vertex_color_levels");
  constexpr u32 k_side = 65;
  Vector<Vec3> positions;
  Vector<Vec4> colors;
  Vector<u32> indices;
  for (u32 j = 0; j < k_side; ++j) {
    for (u32 i = 0; i < k_side; ++i) {
      const f32 x = static_cast<f32>(i) / 32.0f - 1.0f;
      const f32 y = static_cast<f32>(j) / 32.0f - 1.0f;
      const Vec3 p{x, y, 0.125f * (x * x - y * y)};
      positions.push_back(p);
      colors.push_back(color_at(p));
    }
  }
  for (u32 j = 0; j + 1 < k_side; ++j) {
    for (u32 i = 0; i + 1 < k_side; ++i) {
      const u32 a = j * k_side + i;
      for (const u32 v : {a, a + 1, a + k_side + 1, a, a + k_side + 1, a + k_side})
        indices.push_back(v);
    }
  }
  geometry::AttributeSource attributes;
  attributes.colors = std::span<const Vec4>(colors.data(), colors.size());
  geometry::ClusterFileData file;
  std::string error;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, geometry::ClusterLodOptions{},
                                              file.mesh, &error, attributes),
                  error);
  geometry::ClusterPagesOptions pages;
  pages.page_bytes = 16 * 1024;  // several pages, so the clusters really are reordered
  REQUIRE_MESSAGE(geometry::build_cluster_pages(file.mesh, pages, file.pages, &error), error);
  REQUIRE(file.pages.pages.size() > 1);
  const std::string container = tmp.file("saddle.clusters");
  REQUIRE_MESSAGE(geometry::write_cluster_file(container, file, &error), error);

  const ScopedTunable on(k_switch, "true");
  {
    SceneData data;
    REQUIRE_MESSAGE(load_scene(one(container), data, error), error);
    CHECK(data.vertex_colors.colors.empty());  // one mesh: the stream it already holds
    const Held h = held(data, 0, true);
    MESSAGE("one mesh: " << h.vertices << " vertices, " << h.coarse << " of coarse levels");
    REQUIRE(h.coarse > 0);
    CHECK(h.wrong == 0);
  }
  const std::string plain = write_quad(tmp.native(), "plain", {}, nullptr);
  {
    SceneDesc desc = one(plain);
    desc.meshes.push_back(container);
    for (u32 m = 0; m < 2; ++m) {
      SceneInstance at;
      at.mesh = m;
      desc.instances.push_back(at);
    }
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    REQUIRE(data.lod.mesh.extra.empty());  // several: the merge dropped it
    const Held beside = held(data, 0, false);
    CHECK(beside.vertices > 0);
    CHECK(beside.wrong == 0);
    const Held h = held(data, 1, true);
    REQUIRE(h.coarse > 0);
    CHECK(h.wrong == 0);
  }

  const Corners corners{{Vec3{0, 0, 1}, Vec3{1, 0, 1}, Vec3{1, 1, 1}, Vec3{0, 1, 1}}};
  const std::string gltf = write_quad(tmp.native(), "corners", {}, &corners);
  for (u32 load = 0; load < 3; ++load) {
    INFO(std::string(load == 0   ? "without the cache"
                     : load == 1 ? "into the cache"
                                 : "out of the cache"));
    SceneDesc desc = one(gltf);
    desc.cache = load != 0;
    desc.ddc = tmp.file("ddc");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    const Held h = held(data, 0, true);
    CHECK(h.vertices >= 4);
    CHECK(h.wrong == 0);
  }
}

// The constant goes to the resolve and to the bounce's sample where the scene holds colours, and to
// no pipeline otherwise; the early compile's key tells the two apart.
TEST_CASE("vertex colour: a pipeline takes the constant only where the scene holds colours") {
  ScenePipelineFacts facts;
  CHECK_FALSE(has_constant(resolve_pipeline_choice(facts, false, 0).specialization));
  CHECK_FALSE(has_constant(scene_gi_sample_specialization(facts, 0, 0)));
  const u32 before = resolve_pipeline_choice(facts, true, 0).specialization.count;
  facts.vertex_color = true;
  CHECK(has_constant(resolve_pipeline_choice(facts, false, 0).specialization));
  CHECK(has_constant(scene_gi_sample_specialization(facts, 0, 0)));
  CHECK(resolve_pipeline_choice(facts, true, 0).specialization.count == before + 1);
  // The half-rate sun pass and the sun pass read no colour.
  CHECK_FALSE(has_constant(scene_fact_specialization(facts)));
  ResolveKey plain;
  ResolveKey colored;
  colored.vertex_color = true;
  CHECK_FALSE(plain == colored);
}

// **Off is what it was** and a scene with nothing to draw is too: the buffers, the pipelines' word
// and the picture's bytes.
TEST_CASE("vertex colour: off, or with no colour to draw, a scene is the bytes it was") {
  const test::TempDir tmp("renderer_vertex_color_off");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  const std::string colored = write_quad(dir, "colored", {}, &tint);
  const std::string plain = write_quad(dir, "plain", {}, nullptr);
  gfx::Device device;
  if (!open_device(device, false)) return;
  std::string skip;
  CapturedFrame reference;
  {
    Rig rig;  // the switch off, no colour in the file
    if (!rig.build(device, one(plain), plain_settings(), skip)) {
      MESSAGE("skipped: the vertex path is not here: " << skip);
      return;
    }
    CHECK(rig.scene.extra.address == 0);
    reference = rig.shot(facing(3.0f));
    REQUIRE(reference.covered > k_near_pixels);
  }
  {
    Rig rig;  // the switch off, a colour in the file: nothing collected, the picture unmoved
    REQUIRE(rig.build(device, one(colored), plain_settings(), skip));
    CHECK_FALSE(rig.data.vertex_colors.any());
    CHECK(rig.scene.extra_vertices == rig.data.lod.mesh.vertices.size());
    CHECK(rig.shot(facing(3.0f)).color == reference.color);
  }
  const ScopedTunable on(k_switch, "true");
  {
    Rig rig;  // the switch on, no colour in the file
    REQUIRE(rig.build(device, one(plain), plain_settings(), skip));
    CHECK_FALSE(rig.data.vertex_colors.any());
    CHECK(rig.scene.extra.address == 0);
    CHECK(rig.shot(facing(3.0f)).color == reference.color);
  }
  {
    Rig rig;  // the switch on, and the coloured file: this case can fail
    REQUIRE(rig.build(device, one(colored), plain_settings(), skip));
    CHECK(rig.data.vertex_colors.any());
    const CapturedFrame drawn = rig.shot(facing(3.0f));
    CHECK(apart_on(rig, 0, drawn, reference).worst > k_plain_to_see);
  }
}

// **A uniform colour is the product in the base colour**, shaded, on every raster path, on a rigid
// and on a deformed instance, and under the resolve by pixel class with its fold.
TEST_CASE("vertex colour: a coloured quad is the quad whose base colour is the product") {
  const test::TempDir tmp("renderer_vertex_color_product");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  const std::string colored = write_quad(dir, "colored", {}, &tint);
  const std::string product = write_quad(dir, "product", times({}, k_tint), nullptr);
  gfx::Device device;
  if (!open_device(device, false)) return;
  const ScopedTunable on(k_switch, "true");
  u32 ran = 0;
  const auto same = [&](const std::string& what, const RenderSettings& settings) {
    INFO(what);
    std::string skip;
    Rig a;
    if (!a.build(device, one(colored), settings, skip)) {
      MESSAGE(what << ": not here: " << skip);
      return;
    }
    Rig b;
    REQUIRE(b.build(device, one(product), settings, skip));
    const CapturedFrame ca = a.shot(facing(3.0f));
    const Apart d = apart_on(a, 0, ca, b.shot(facing(3.0f)));
    MESSAGE(what << ": " << d.pixels << " pixels, worst " << d.worst);
    CHECK(d.pixels > k_near_pixels);
    CHECK(d.worst <= k_rounding);
    ++ran;
  };
  for (const RasterMode mode : {RasterMode::Vertex, RasterMode::Hardware, RasterMode::RayTrace})
    same(std::string(name_of(mode)) + " path", plain_settings(mode));
  RenderSettings deformed = plain_settings();
  deformed.deform = true;
  deformed.deform_kind = gfx::k_deform_wave;
  same("a deformed instance", deformed);
  {
    const ScopedTunable classes("renderer.resolve.classes", "draws");
    const ScopedTunable fold("renderer.resolve.class_fold", "true");
    same("the class fold", plain_settings());
  }
  CHECK(ran > 0);
}

// **The colour is interpolated across the triangle, linearly in linear light**: corners whose red
// is their x and whose green is their y make a picture whose base colour at a pixel is where the
// pixel's ray meets the quad, which the camera alone says.
TEST_CASE("vertex colour: corner colours are interpolated in linear light") {
  const test::TempDir tmp("renderer_vertex_color_corners");
  const std::filesystem::path dir = tmp.native();
  const Corners corners{{Vec3{0, 0, 1}, Vec3{1, 0, 1}, Vec3{1, 1, 1}, Vec3{0, 1, 1}}};
  QuadMaterial white;
  white.base = Vec3{1.0f, 1.0f, 1.0f};
  const std::string file = write_quad(dir, "corners", white, &corners);
  gfx::Device device;
  if (!open_device(device, false)) return;
  const ScopedTunable on(k_switch, "true");
  RenderSettings settings = plain_settings();
  settings.view_mode = static_cast<u32>(gfx::ResolveMode::Albedo);
  Rig rig;
  std::string skip;
  if (!rig.build(device, one(file), settings, skip)) {
    MESSAGE("skipped: the vertex path is not here: " << skip);
    return;
  }
  const f32 distance = 3.0f;
  const FrameDesc frame = facing(distance);
  const CapturedFrame shot = rig.shot(frame);
  const f64 half_fov = 0.5 * static_cast<f64>(frame.camera.fov_y);
  const f64 reach = std::tan(half_fov) * static_cast<f64>(distance);
  const auto code = [](f64 v) {  // display.slang's `display_encode`, to a byte
    return static_cast<int>(std::lround(std::pow(std::clamp(v, 0.0, 1.0), 1.0 / 2.2) * 255.0));
  };
  u32 pixels = 0;
  int worst = 0;
  for (u32 y = 0; y < k_size; ++y) {
    for (u32 x = 0; x < k_size; ++x) {
      const u32 p = y * k_size + x;
      if (rig.mesh_at(shot, p) != 0) continue;
      ++pixels;
      const f64 at_x = (2.0 * (x + 0.5) / k_size - 1.0) * reach;
      const f64 at_y = (1.0 - 2.0 * (y + 0.5) / k_size) * reach;
      worst = std::max(worst, std::abs(int{shot.color[p * 4 + 0]} - code((at_x + 1.0) * 0.5)));
      worst = std::max(worst, std::abs(int{shot.color[p * 4 + 1]} - code((at_y + 1.0) * 0.5)));
      worst = std::max(worst, std::abs(int{shot.color[p * 4 + 2]} - 255));
    }
  }
  MESSAGE("interpolated corners: " << pixels << " pixels, worst " << worst << " of 255");
  CHECK(pixels > k_near_pixels);
  CHECK(worst <= k_rounding);
}

// **In a scene of several meshes the coloured one alone changes**, where the merge drops the
// imported stream: the colours are copied for it, and the mesh beside it is its bytes.
TEST_CASE("vertex colour: beside a plain mesh only the coloured one is tinted") {
  const test::TempDir tmp("renderer_vertex_color_two");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  const std::string colored = write_quad(dir, "colored", {}, &tint);
  const std::string plain = write_quad(dir, "plain", {}, nullptr);
  const std::string product = write_quad(dir, "product", times({}, k_tint), nullptr);
  const auto pair = [&](const std::string& second) {
    SceneDesc desc = one(plain);
    desc.meshes.push_back(second);
    for (u32 m = 0; m < 2; ++m) {
      SceneInstance at;
      at.mesh = m;
      at.transform.position = Vec3{m == 0 ? -1.1f : 1.1f, 0.0f, 0.0f};
      desc.instances.push_back(at);
    }
    return desc;
  };
  gfx::Device device;
  if (!open_device(device, false)) return;
  std::string skip;
  CapturedFrame off;
  {
    Rig rig;
    if (!rig.build(device, pair(colored), plain_settings(), skip)) {
      MESSAGE("skipped: the vertex path is not here: " << skip);
      return;
    }
    CHECK(rig.scene.extra.address == 0);  // several meshes: no stream, and no table
    CHECK(rig.scene.place_bytes().host_vertex_colors == 0);
    off = rig.shot(facing(5.0f));
  }
  const ScopedTunable on(k_switch, "true");
  Rig rig;
  REQUIRE(rig.build(device, pair(colored), plain_settings(), skip));
  CHECK(rig.scene.extra.address != 0);
  CHECK(rig.scene.extra_vertices == 0);  // the table is not a stream: no tangent is read from it
  CHECK(rig.data.vertex_colors.colors.size() == rig.data.vertex_colors.runs[1].vertex_count);
  // The memory report counts what the host holds of them, four bytes a vertex and a run a mesh.
  const PlaceBytes place = rig.scene.place_bytes();
  CHECK(place.host_vertex_colors >= u64{rig.data.vertex_colors.colors.size()} * sizeof(u32) +
                                        2 * sizeof(gfx::VertexColorRun));
  CHECK(place.host_geometry > place.host_vertex_colors);
  CHECK(place.companions >= rig.scene.extra.size);  // and the card's table with the companions
  const CapturedFrame drawn = rig.shot(facing(5.0f));
  Rig baked;
  REQUIRE(baked.build(device, pair(product), plain_settings(), skip));
  const CapturedFrame want = baked.shot(facing(5.0f));
  const Apart left = apart_on(rig, 0, drawn, off);
  const Apart right = apart_on(rig, 1, drawn, want);
  CHECK(left.pixels > k_far_pixels);
  CHECK(left.worst == 0);
  CHECK(right.pixels > k_far_pixels);
  CHECK(right.worst <= k_rounding);
  CHECK(apart_on(rig, 1, drawn, off).worst > k_plain_to_see);
}

// **What draws without**: a streamed scene, whose vertices are its pages'.
TEST_CASE("vertex colour: a streamed scene draws without its colours") {
  const test::TempDir tmp("renderer_vertex_color_streamed");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  const std::string colored = write_quad(dir, "colored", {}, &tint);
  const ScopedTunable on(k_switch, "true");
  SceneDesc desc = one(colored);
  desc.stream = true;
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  REQUIRE_FALSE(data.pages.pages.empty());
  CHECK_FALSE(data.vertex_colors.any());
}

// **The reference path tracer multiplies the same colour**: one bounce under a uniform environment,
// the same seed, so the two pictures take the same paths and differ by the product's rounding.
TEST_CASE("vertex colour: the reference path tracer draws the product") {
  const test::TempDir tmp("renderer_vertex_color_reference");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  const std::string colored = write_quad(dir, "colored", {}, &tint);
  const std::string product = write_quad(dir, "product", times({}, k_tint), nullptr);
  gfx::Device device;
  if (!open_device(device, true)) return;
  const ScopedTunable on(k_switch, "true");
  RenderSettings settings = plain_settings();
  settings.shadows = ShadowMode::RayTraced;
  ReferenceFrame frames[2];
  for (u32 i = 0; i < 2; ++i) {
    Rig rig;
    std::string error;
    if (!rig.build(device, one(i == 0 ? colored : product), settings, error) ||
        !reference_available(rig.resolved, device, &error)) {
      MESSAGE("skipped: no reference here: " << error);
      return;
    }
    ReferenceRenderer reference;
    REQUIRE_MESSAGE(reference.create(device, rig.scene, rig.renderer, {}, &error), error);
    ReferenceSettings ask;
    ask.spp = 16;
    ask.max_bounces = 1;
    ask.uniform_sky = true;
    ask.pixel_center = true;
    REQUIRE_MESSAGE(reference.render(facing(3.0f).camera, ask, frames[i], &error), error);
    reference.destroy();
  }
  REQUIRE(frames[0].hdr.size() == frames[1].hdr.size());
  f64 worst = 0.0;
  u32 past = 0;
  for (u32 i = 0; i < frames[0].hdr.size(); ++i) {
    const f64 d =
        std::fabs(static_cast<f64>(frames[0].hdr[i]) - static_cast<f64>(frames[1].hdr[i]));
    worst = std::max(worst, d);
    if (d >= k_reference_apart) ++past;
  }
  // The colour is in the picture: under this sky, bluer than it is red, a grey surface's blue is
  // over its red and the tinted one's is under it.
  const u32 centre = (frames[0].height / 2 * frames[0].width + frames[0].width / 2) * 4;
  CHECK(frames[0].hdr[centre + 2] < frames[0].hdr[centre + 0]);
  MESSAGE("reference: worst difference in linear light " << worst << ", " << past << " of "
                                                         << frames[0].hdr.size()
                                                         << " values past the bound");
  CHECK(worst < k_reference_apart);
}

// **A hit takes the colour too**: a wall behind a floor, lit by the default sun, seen in the floor
// — in its mirror when the floor is polished metal, in the bounce when it is rough and the indirect
// light is on. The floor's pixels under a coloured wall are held to the floor's under a wall whose
// base colour is the product, against how far a white wall's are.
TEST_CASE("vertex colour: a reflection and a bounce carry the wall's colour") {
  const test::TempDir tmp("renderer_vertex_color_hits");
  const std::filesystem::path dir = tmp.native();
  const Corners tint = uniform(k_tint);
  QuadMaterial mirror;
  mirror.metallic = 1.0f;
  mirror.roughness = 0.05f;
  const std::string floors[2] = {write_quad(dir, "mirror", mirror, nullptr),
                                 write_quad(dir, "rough", {}, nullptr)};
  const std::string walls[3] = {write_quad(dir, "colored", {}, &tint),
                                write_quad(dir, "product", times({}, k_tint), nullptr),
                                write_quad(dir, "white", {}, nullptr)};
  gfx::Device device;
  if (!open_device(device, true)) return;
  const ScopedTunable on(k_switch, "true");
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, 1.2f, 3.0f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.5f, -0.5f});
  for (u32 f = 0; f < 2; ++f) {
    const std::string what = f == 0 ? "the reflection" : "the bounce";
    INFO(what);
    const ScopedTunable gi("renderer.gi.mode", f == 0 ? "off" : "bounce");
    CapturedFrame shots[3];
    Apart d[3];
    for (u32 w = 0; w < 3; ++w) {
      SceneDesc desc = one(floors[f]);
      desc.meshes.push_back(walls[w]);
      SceneInstance floor;
      floor.transform.rotation = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, radians(-90.0f));
      desc.instances.push_back(floor);
      SceneInstance wall;
      wall.mesh = 1;
      wall.transform.position = Vec3{0.0f, 1.0f, -1.0f};
      desc.instances.push_back(wall);
      RenderSettings settings = plain_settings();
      settings.shadows = ShadowMode::RayTraced;
      Rig rig;
      std::string skip;
      if (!rig.build(device, desc, settings, skip)) {
        MESSAGE("skipped, " << what << ": " << skip);
        return;
      }
      REQUIRE(rig.resolved.gi_mode == (f == 0 ? GiMode::Off : GiMode::Bounce));
      if (f == 0) REQUIRE(rig.scene.has_reflective_materials());
      shots[w] = rig.shot(frame, f == 0 ? 2 : k_bounce_frames);
      if (w != 0) d[w] = apart_on(rig, 0, shots[0], shots[w]);
    }
    MESSAGE(what << ": the floor under a coloured wall, " << d[1].pixels
                 << " pixels; against the product's, summed " << d[1].sum << ", worst "
                 << d[1].worst << "; against a white wall's, summed " << d[2].sum << ", worst "
                 << d[2].worst);
    REQUIRE(d[1].pixels > k_floor_pixels);
    // The wall's colour reaches the floor at all: a code at a pixel in four, on the mean.
    REQUIRE(d[2].sum > d[2].pixels / 4);
    CHECK(d[1].sum * k_bounce_nearer < d[2].sum);
    // A mirror's ray is the same ray; a bounce's cache is not.
    if (f == 0) CHECK(d[1].worst <= k_rounding);
  }
}
