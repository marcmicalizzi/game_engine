// A material mapped by its surface's own facing (roadmap R236; renderer.md, "A material mapped by
// its surface's facing"; assets.md, "A projection an imported material asks for"). Towers written
// at test time the way the Toronto proof of concept's pipeline writes them — a chamfered tower with
// no authored coordinates, and the same tower with coordinates in metres a face (u along the wall
// from the face's start, v up: a seam at every corner) — and a roof face at 60 degrees, each with a
// checker the test writes, loaded through `load_scene` as any mesh is and drawn in the albedo view.
// What is promised is measured, not looked at: how many pixel pairs across a face's edge break the
// pattern, how much a roof stretches it, and the bytes a scene moved by whole cells draws. Skipped
// with a message on a machine with no Vulkan device, as every renderer test is; the scene-file case
// needs no device.
#include "test_device.h"

#include <core/math/math.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/image/png.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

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

constexpr u32 k_size = 384;      // the frame, square
constexpr u32 k_texture = 64;    // the checker's side in texels: two cells a side
constexpr f32 k_half = 5.0f;     // the tower's half-width, metres
constexpr f32 k_chamfer = 2.5f;  // each corner cut back this far along both walls
constexpr f32 k_height = 10.0f;  // the tower's walls
constexpr f32 k_tile_m = 0.75f;  // the projection's tile: 2 * k_half - k_chamfer is 10 tiles
constexpr f64 k_cell_m = 64.0;   // the world's cell (core/math/world.h)
constexpr u32 k_albedo_view = static_cast<u32>(gfx::ResolveMode::Albedo);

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

struct Geometry {
  std::vector<Vec3> positions;
  std::vector<Vec3> normals;
  std::vector<Vec2> uvs;  // empty: the file has no TEXCOORD_0
  std::vector<u32> indices;

  // A quad a, b, c, d (counter-clockwise from outside), flat, with `uv` at its corners.
  void quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d, const Vec2* uv) {
    const u32 base = static_cast<u32>(positions.size());
    const Vec3 n = normalize(cross(b - a, d - a));
    for (const Vec3& p : {a, b, c, d}) {
      positions.push_back(p);
      normals.push_back(n);
    }
    if (uv != nullptr)
      for (u32 i = 0; i < 4; ++i)
        uvs.push_back(uv[i]);
    for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
      indices.push_back(base + i);
  }
};

// The chamfered tower's eight walls on the ground, centred on the origin, each a flat quad of its
// own (an exporter's flat-shaded multipatch), with coordinates in metres a face when `metres`.
Geometry tower(bool metres) {
  const f32 a = k_half - k_chamfer;
  const f32 h = k_half;
  // The footprint's corners counter-clockwise seen from above (+y): +z wall first.
  const Vec2 corners[8] = {{a, h}, {-a, h}, {-h, a}, {-h, -a}, {-a, -h}, {a, -h}, {h, -a}, {h, a}};
  Geometry g;
  for (u32 i = 0; i < 8; ++i) {
    const Vec2 p = corners[i];
    const Vec2 q = corners[(i + 1) % 8];
    const Vec3 a0{p.x, 0.0f, p.y};
    const Vec3 b0{q.x, 0.0f, q.y};
    const Vec3 b1{q.x, k_height, q.y};
    const Vec3 a1{p.x, k_height, p.y};
    // Outward is the face's normal: from a to b along the wall, then up, counter-clockwise from
    // outside when the footprint runs clockwise seen from outside, which the check below settles.
    Vec3 w0 = a0, w1 = b0, w2 = b1, w3 = a1;
    const Vec3 mid{0.5f * (p.x + q.x), 0.0f, 0.5f * (p.y + q.y)};
    if (dot(cross(b0 - a0, a1 - a0), mid) < 0.0f) {
      w0 = b0;
      w1 = a0;
      w2 = a1;
      w3 = b1;
    }
    const f32 len = length(w1 - w0);
    const Vec2 uv[4] = {{0.0f, k_height}, {len, k_height}, {len, 0.0f}, {0.0f, 0.0f}};
    g.quad(w0, w1, w2, w3, metres ? uv : nullptr);
  }
  return g;
}

// A roof face 8 m a side through the origin, sloping up towards -z at 60 degrees (its normal
// (0, cos 60, sin 60)), with coordinates in metres in plan, x and z, when `plan`: what the Toronto
// pipeline writes for a roof, stretched by 1 / cos 60 along the slope.
Geometry roof(bool plan) {
  const f32 c = 0.5f;           // cos 60
  const f32 s = 0.8660254038f;  // sin 60
  const f32 r = 4.0f;
  // Along the slope, up: (0, s, -c); across: x.
  const Vec3 up{0.0f, s * r, -c * r};
  const Vec3 a = Vec3{-r, 0.0f, 0.0f} - up;
  const Vec3 b = Vec3{r, 0.0f, 0.0f} - up;
  const Vec3 cc = Vec3{r, 0.0f, 0.0f} + up;
  const Vec3 d = Vec3{-r, 0.0f, 0.0f} + up;
  const Vec2 uv[4] = {{a.x, a.z}, {b.x, b.z}, {cc.x, cc.z}, {d.x, d.z}};
  Geometry g;
  g.quad(a, b, cc, d, plan ? uv : nullptr);
  return g;
}

// The checker, two cells of 32 texels a side, 30 and 220 in every channel; or, with `ramp`, the
// asymmetric mark: red rising along the image's u (4 codes a texel), green rising up the image
// (glTF's v runs down it), so a plane transposed or mirrored, or read upside down, reads the ramps
// the wrong way along the picture's rows or columns.
bool write_checker(const std::filesystem::path& path, bool ramp = false) {
  std::vector<u8> rgba(k_texture * k_texture * 4);
  for (u32 y = 0; y < k_texture; ++y) {
    for (u32 x = 0; x < k_texture; ++x) {
      const u8 v = ((x / 32) ^ (y / 32)) != 0 ? 220 : 30;
      u8* t = &rgba[(y * k_texture + x) * 4];
      t[0] = t[1] = t[2] = v;
      if (ramp) {
        t[0] = static_cast<u8>(x * 4);
        t[1] = static_cast<u8>((k_texture - 1 - y) * 4);
        t[2] = 128;
      }
      t[3] = 255;
    }
  }
  Vector<u8> png;
  return image::encode_png(k_texture, k_texture, 4, std::span<const u8>(rgba.data(), rgba.size()),
                           png) &&
         write_file(path.string(), png.data(), png.size());
}

// One mesh's glTF in `dir`: one material whose base colour is the checker beside it, with `extras`
// (empty: none).
bool write_mesh(const std::filesystem::path& dir, const Geometry& g, const std::string& extras,
                bool ramp = false) {
  std::filesystem::create_directories(dir);
  if (!write_checker(dir / "checker.png", ramp)) return false;
  std::vector<u8> bin;
  Vec3 lo{1e9f, 1e9f, 1e9f};
  Vec3 hi{-1e9f, -1e9f, -1e9f};
  for (const Vec3& p : g.positions) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
    lo = Vec3{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = Vec3{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  for (const Vec3& n : g.normals) {
    put_f32(bin, n.x);
    put_f32(bin, n.y);
    put_f32(bin, n.z);
  }
  for (const Vec2& t : g.uvs) {
    put_f32(bin, t.x);
    put_f32(bin, t.y);
  }
  for (const u32 i : g.indices)
    for (u32 b = 0; b < 4; ++b)
      bin.push_back(static_cast<u8>((i >> (8 * b)) & 0xffu));
  if (!write_file((dir / "mesh.bin").string(), bin.data(), bin.size())) return false;
  const usize n = g.positions.size();
  const usize vec3_bytes = n * 12;
  const usize uv_bytes = g.uvs.size() * 8;
  const usize index_bytes = g.indices.size() * 4;
  const bool has_uv = !g.uvs.empty();
  const auto num = [](f32 v) { return std::to_string(v); };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1" +
      std::string(has_uv ? ",\"TEXCOORD_0\":3" : "") +
      "},\"indices\":2,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0},"
      "\"metallicFactor\":0,\"roughnessFactor\":1}" +
      (extras.empty() ? std::string() : ",\"extras\":" + extras) +
      "}],\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"checker.png\"}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":" +
      std::to_string(n) + ",\"type\":\"VEC3\",\"min\":[" + num(lo.x) + "," + num(lo.y) + "," +
      num(lo.z) + "],\"max\":[" + num(hi.x) + "," + num(hi.y) + "," + num(hi.z) +
      "]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":" +
      std::to_string(n) +
      ",\"type\":\"VEC3\"},"
      "{\"bufferView\":" +
      std::string(has_uv ? "3" : "2") +
      ",\"componentType\":5125,\"count\":" + std::to_string(g.indices.size()) +
      ",\"type\":\"SCALAR\"}" +
      (has_uv ? ",{\"bufferView\":2,\"componentType\":5126,\"count\":" + std::to_string(n) +
                    ",\"type\":\"VEC2\"}"
              : std::string()) +
      "],\"bufferViews\":["
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      std::to_string(vec3_bytes) + "},{\"buffer\":0,\"byteOffset\":" + std::to_string(vec3_bytes) +
      ",\"byteLength\":" + std::to_string(vec3_bytes) + "}";
  usize offset = 2 * vec3_bytes;
  if (has_uv) {
    json += ",{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
            ",\"byteLength\":" + std::to_string(uv_bytes) + "}";
    offset += uv_bytes;
  }
  json += ",{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
          ",\"byteLength\":" + std::to_string(index_bytes) + "}";
  offset += index_bytes;
  json += "],\"buffers\":[{\"uri\":\"mesh.bin\",\"byteLength\":" + std::to_string(offset) + "}]}";
  return write_file((dir / "mesh.gltf").string(), json.data(), json.size());
}

std::string extras_for(const char* space, f32 tile_m) {
  return "{\"projection\":\"" + std::string(space) +
         "\",\"projection_tile_m\":" + std::to_string(tile_m) + "}";
}

// One mesh's scene at `at` (the instance's origin), through the derived-data root in the test's
// scratch directory, in the albedo view; `projection` the scene's `Mesh.projection`.
struct Rig {
  SceneData data;
  GpuScene scene;
  SceneRenderer renderer;
  bool made = false;

  void build(const gfx::Device& device, const std::string& mesh, const std::string& ddc,
             WorldPos at, const Vector<SceneMeshInfo::MaterialProjection>& projection = {},
             const Vector<SceneMeshInfo::MaterialSampling>& sampling = {},
             const Vector<WorldPos>& more = {}) {
    std::string error;
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.cache = true;
    desc.ddc = ddc;
    SceneMeshInfo info;
    info.name = "tower";
    info.projection = projection;
    info.sampling = sampling;
    desc.mesh_info.push_back(std::move(info));
    SceneInstance instance;
    instance.origin = at;
    desc.instances.push_back(instance);
    for (const WorldPos& also : more) {  // further instances of the one mesh
      instance.origin = also;
      desc.instances.push_back(instance);
    }
    REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.view_mode = k_albedo_view;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), "gpu scene: " << error);
    SceneRenderer::Desc rd;
    rd.width = k_size;
    rd.height = k_size;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), "renderer: " << error);
    made = true;
  }

  CapturedFrame shot(WorldPos eye, WorldPos target) {
    FrameDesc frame;
    frame.camera.position = eye;
    frame.camera.target = target;
    frame.view_mode = k_albedo_view;
    CaptureChannels channels;
    channels.color = true;
    channels.normals = true;
    channels.ids = true;
    CapturedFrame out;
    std::string error;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    return out;
  }

  ~Rig() {
    if (!made) return;
    renderer.destroy();
    scene.destroy();
  }
};

bool covered(const CapturedFrame& f, u32 x, u32 y) {
  return f.ids[(y * f.width + x) * k_id_words] != k_no_id;
}

// **The pattern across a face's edge, by count**: of the pixel pairs side by side along a row that
// are both on the tower and whose normals differ (a face's edge lies between them), the share whose
// albedo differs by more than 64 codes — a checker cell's edge on the face's edge, or the pattern
// broken there. Pairs within a face (`within`) for scale: the share a cell's edge alone gives.
struct Seams {
  u64 pairs = 0;
  u64 broken = 0;
  f64 share() const { return pairs == 0 ? 0.0 : static_cast<f64>(broken) / pairs; }
};

Seams seams(const CapturedFrame& f, Seams* within = nullptr) {
  Seams s;
  for (u32 y = 0; y < f.height; ++y) {
    for (u32 x = 0; x + 1 < f.width; ++x) {
      if (!covered(f, x, y) || !covered(f, x + 1, y)) continue;
      const u8* na = &f.normals[(y * f.width + x) * 3];
      const u8* nb = &f.normals[(y * f.width + x + 1) * 3];
      int dn = 0;
      for (u32 c = 0; c < 3; ++c)
        dn = std::max(dn, std::abs(int{na[c]} - int{nb[c]}));
      const u8* a = &f.color[(y * f.width + x) * 4];
      const u8* b = &f.color[(y * f.width + x + 1) * 4];
      const bool differs = std::abs(int{a[1]} - int{b[1]}) > 64;
      Seams* into = dn > 8 ? &s : within;
      if (into == nullptr) continue;
      ++into->pairs;
      if (differs) ++into->broken;
    }
  }
  return s;
}

// **The stretch, by count**: on the pixels covered, the checker's edges met per pixel along the
// picture's rows over those met along its columns, an edge being where a pair of neighbours lies on
// both sides of the checker's middle code (so a filtered edge is met once however wide its ramp,
// and a plane blended in at a tenth never reaches it). A roof seen straight on, its slope up the
// picture, shows square cells as 1 and cells stretched along the slope by k as k.
f64 stretch(const CapturedFrame& f) {
  u64 along_x = 0, along_y = 0, px = 0, py = 0;
  for (u32 y = 0; y + 1 < f.height; ++y) {
    for (u32 x = 0; x + 1 < f.width; ++x) {
      if (!covered(f, x, y)) continue;
      const int v = f.color[(y * f.width + x) * 4 + 1];
      if (covered(f, x + 1, y)) {
        ++px;
        if ((v > 125) != (f.color[(y * f.width + x + 1) * 4 + 1] > 125)) ++along_x;
      }
      if (covered(f, x, y + 1)) {
        ++py;
        if ((v > 125) != (f.color[((y + 1) * f.width + x) * 4 + 1] > 125)) ++along_y;
      }
    }
  }
  if (along_y == 0 || px == 0 || py == 0) return 0.0;
  return (static_cast<f64>(along_x) / px) / (static_cast<f64>(along_y) / py);
}

u64 differing(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.color.size() == b.color.size());
  u64 n = 0;
  for (u32 i = 0; i < a.color.size(); i += 4)
    if (std::memcmp(&a.color[i], &b.color[i], 4) != 0) ++n;
  return n;
}

// Pixels whose visibility (instance, cluster, triangle) differs: what the rasterizers drew.
u64 differing_ids(const CapturedFrame& a, const CapturedFrame& b) {
  REQUIRE(a.ids.size() == b.ids.size());
  u64 n = 0;
  for (u32 i = 0; i < a.ids.size(); i += k_id_words)
    if (std::memcmp(&a.ids[i], &b.ids[i], k_id_words * sizeof(u32)) != 0) ++n;
  return n;
}

// The corner the camera looks at: the +x+z chamfer, from 16 m out along its normal and a little
// above the tower's middle.
WorldPos corner_eye(WorldPos at) {
  const f32 c = k_half - 0.5f * k_chamfer;
  return absolute(at, Vec3{c + 11.3f, 6.0f, c + 11.3f});
}
WorldPos corner_target(WorldPos at) {
  const f32 c = k_half - 0.5f * k_chamfer;
  return absolute(at, Vec3{c, 5.0f, c});
}

}  // namespace

// **The pattern runs round each corner; the authored coordinates break it.** The tower with no
// coordinates asks for the world's projection in its own `extras` (tile 0.75 m, so the corner's
// cut stands on the tile's lattice and the chamfer's two planes read the same texel), the one with
// coordinates in metres a face asks for nothing. Seen from outside a corner, the share of pairs
// across a face's edge whose albedo breaks is near the share within a face (a cell's edge alone)
// for the projection, and several times it for the authored form. The authored tower's scene has no
// projected material: its resolve compiles without the projection's lines.
TEST_CASE("renderer: a projected material's pattern runs round a chamfered tower's corners") {
  const test::TempDir tmp("engine_renderer_projected_corner");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_mesh(root / "bare", tower(false), extras_for("world", k_tile_m)));
  REQUIRE(write_mesh(root / "metres", tower(true), ""));
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const WorldPos at = WorldPos::origin();
  CapturedFrame projected;
  CapturedFrame authored;
  {
    Rig rig;
    rig.build(device, (root / "bare" / "mesh.gltf").string(), ddc, at);
    CHECK(rig.scene.has_projected_materials());
    projected = rig.shot(corner_eye(at), corner_target(at));
  }
  {
    Rig rig;
    rig.build(device, (root / "metres" / "mesh.gltf").string(), ddc, at);
    CHECK_FALSE(rig.scene.has_projected_materials());  // asks for nothing: the plain resolve
    authored = rig.shot(corner_eye(at), corner_target(at));
  }
  Seams projected_within;
  Seams authored_within;
  const Seams p = seams(projected, &projected_within);
  const Seams a = seams(authored, &authored_within);
  MESSAGE("across a face's edge: projected "
          << p.broken << " of " << p.pairs << " pairs broken (" << p.share() * 100.0
          << "%), within a face " << projected_within.share() * 100.0 << "%; authored " << a.broken
          << " of " << a.pairs << " (" << a.share() * 100.0 << "%), within "
          << authored_within.share() * 100.0 << "%");
  REQUIRE(p.pairs > 200);  // the corner's two edges, the whole height of the picture
  REQUIRE(a.pairs > 200);
  CHECK(p.share() < 2.0 * projected_within.share() + 0.02);
  CHECK(a.share() > 3.0 * authored_within.share());
  CHECK(a.share() > 2.0 * p.share());
  device.destroy();
}

// **A 60 degree roof is not stretched as a plan projection stretches it.** The roof seen straight
// on, its slope up the picture: in metres in plan (the pipeline's roofs) the checker's cells are
// twice as long up the slope as across (1 / cos 60); projected by its facing, the plane it reads
// most is the upright one, 1 / sin 60 = 1.15, and the one it blends in a tenth of is under the
// count's threshold.
TEST_CASE("renderer: a projected material does not stretch on a 60 degree roof") {
  const test::TempDir tmp("engine_renderer_projected_roof");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_mesh(root / "bare", roof(false), ""));
  REQUIRE(write_mesh(root / "plan", roof(true), ""));
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const WorldPos at = WorldPos::origin();
  // Straight on: 9 m out along the roof's normal (0, cos 60, sin 60).
  const WorldPos eye = absolute(at, Vec3{0.0f, 4.5f, 7.794228634f});
  CapturedFrame projected;
  CapturedFrame plan;
  {
    Rig rig;
    // The scene's word for a file that has none (`Mesh.projection`), in the mesh's own space.
    rig.build(device, (root / "bare" / "mesh.gltf").string(), ddc, at,
              {{-1, geometry::material_sampling_projection(true, false, 500u)}});
    CHECK(rig.scene.has_projected_materials());
    projected = rig.shot(eye, at);
  }
  {
    Rig rig;
    rig.build(device, (root / "plan" / "mesh.gltf").string(), ddc, at);
    plan = rig.shot(eye, at);
  }
  const f64 sp = stretch(projected);
  const f64 sa = stretch(plan);
  MESSAGE("cells' length up the slope over across: projected " << sp << ", plan " << sa);
  CHECK(sp > 0.95);
  CHECK(sp < 1.3);
  CHECK(sa > 1.7);
  device.destroy();
}

// **No absolute position: the world's form moved by whole tiles of cells draws the same bytes.**
// The world-projected tower and its camera moved 3,000 cells (192 km, 256,000 tiles of 0.75 m) draw
// the bytes they drew at the origin; moved one cell (64 m, 85 tiles and a third) the pattern stays
// where the world has it and the picture changes; the mesh's own form moved one cell draws the
// same bytes, its pattern travelling with it. And a material that asks for stochastic sampling too
// draws through both (the two combine), unlike the projection alone.
TEST_CASE("renderer: a projected material holds its phase by cells, not by position") {
  const test::TempDir tmp("engine_renderer_projected_cells");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_mesh(root / "bare", tower(false), ""));
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  const std::string mesh = (root / "bare" / "mesh.gltf").string();
  const u32 tile_mm = static_cast<u32>(k_tile_m * 1000.0f + 0.5f);
  const Vector<SceneMeshInfo::MaterialProjection> world = {
      {-1, geometry::material_sampling_projection(true, true, tile_mm)}};
  const Vector<SceneMeshInfo::MaterialProjection> own = {
      {-1, geometry::material_sampling_projection(true, false, tile_mm)}};
  const auto draw = [&](const Vector<SceneMeshInfo::MaterialProjection>& projection, f64 cells,
                        const Vector<SceneMeshInfo::MaterialSampling>& sampling = {}) {
    const WorldPos at = WorldPos{cells * k_cell_m, 0.0, -cells * k_cell_m};
    Rig rig;
    rig.build(device, mesh, ddc, at, projection, sampling);
    return rig.shot(corner_eye(at), corner_target(at));
  };
  const CapturedFrame world_0 = draw(world, 0.0);
  const CapturedFrame world_far = draw(world, 3000.0);
  const CapturedFrame world_3 = draw(world, 3.0);
  const CapturedFrame own_far = draw(own, 3000.0);
  const CapturedFrame world_1 = draw(world, 1.0);
  const CapturedFrame own_0 = draw(own, 0.0);
  const CapturedFrame own_1 = draw(own, 1.0);
  const CapturedFrame both = draw(world, 0.0, {{-1, true}});
  const u64 far = differing(world_0, world_far);
  // Three cells is 256 tiles too, a negative cell's remainder included (the z axis runs -3); what
  // the rasterizers drew does not move at all; the mesh's own form moved 3000 cells neither.
  CHECK(differing(world_0, world_3) == 0u);
  CHECK(differing(own_0, own_far) == 0u);
  CHECK(differing_ids(world_0, world_far) == 0u);
  const u64 one = differing(world_0, world_1);
  const u64 own_moved = differing(own_0, own_1);
  const u64 stochastic = differing(world_0, both);
  MESSAGE("pixels that differ: world form 3000 cells "
          << far << ", one cell " << one << "; mesh form one cell " << own_moved
          << "; with stochastic sampling " << stochastic);
  CHECK(far == 0u);
  CHECK(one > 1000u);
  CHECK(own_moved == 0u);
  CHECK(stochastic > 1000u);
  device.destroy();
}

// **The scene file's word, and the file's, read** with no device: `Mesh.projection` through
// `read_scene_file` and `load_scene` over a file that says nothing, a file's own
// `extras.projection` through the import, a later entry over an earlier, a tile out of range and an
// index past the file's materials refused by name, and the early compile's worker reading the
// file's word.
TEST_CASE("renderer: a scene's Mesh.projection and a file's extras.projection are read") {
  const test::TempDir tmp("engine_renderer_scene_projection");
  const std::filesystem::path root = tmp.native();
  REQUIRE(write_mesh(root / "plain", roof(false), ""));
  REQUIRE(write_mesh(root / "asked", roof(false), extras_for("WORLD", 2.5f)));
  REQUIRE(write_mesh(root / "odd", roof(false), "{\"projection\":\"sideways\"}"));
  const auto flags_of = [&](const std::string& meshes, std::string& error) {
    const std::string scene_path = (root / "scene.json").string();
    const std::string json = "{\"meshes\":[" + meshes + "]}";
    REQUIRE(write_file(scene_path, json.data(), json.size()));
    Vector<u32> flags;
    SceneDesc desc;
    if (!read_scene_file(scene_path, desc, error)) return flags;
    desc.cache = false;
    SceneData data;
    if (!load_scene(desc, data, error)) return flags;
    for (const SourceMesh& source : data.sources) {
      const u32 f = source.material_sampling_flags.empty() ? 0u : source.material_sampling_flags[0];
      CHECK(source.data.materials[0].projection ==
            (f & geometry::k_material_sampling_projection_mask));
      flags.push_back(f);
    }
    return flags;
  };
  std::string error;
  Vector<u32> f = flags_of(
      "{\"name\":\"a\",\"path\":\"plain/mesh.gltf\"},{\"name\":\"b\",\"path\":\"asked/mesh.gltf\"},"
      "{\"name\":\"c\",\"path\":\"odd/mesh.gltf\"}",
      error);
  REQUIRE_MESSAGE(f.size() == 3, error);
  CHECK(f[0] == 0u);
  CHECK(f[1] == geometry::material_sampling_projection(true, true, 2500u));  // any case
  CHECK(f[2] == 0u);  // a word the engine does not read: ignored, never refused
  f = flags_of(
      "{\"name\":\"a\",\"path\":\"plain/mesh.gltf\",\"projection\":[{}]},"
      "{\"name\":\"b\",\"path\":\"asked/mesh.gltf\",\"projection\":["
      "{\"space\":\"Mesh\",\"tile_m\":0.3},{\"material\":0,\"space\":\"None\"}]}",
      error);
  REQUIRE_MESSAGE(f.size() == 2, error);
  CHECK(f[0] == geometry::material_sampling_projection(true, true, 1000u));  // the defaults
  CHECK(f[1] == 0u);  // the later entry wins, and None asks for nothing
  error.clear();
  f = flags_of("{\"name\":\"a\",\"path\":\"plain/mesh.gltf\",\"projection\":[{\"tile_m\":70}]}",
               error);
  CHECK(f.empty());
  CHECK(error.find("projection.tile_m must be") != std::string::npos);
  error.clear();
  f = flags_of("{\"name\":\"a\",\"path\":\"plain/mesh.gltf\",\"projection\":[{\"material\":1}]}",
               error);
  CHECK(f.empty());
  CHECK(error.find("projection names material 1 of 1") != std::string::npos);
  // The early compile's worker: the file's word, and the scene's over a file that has none.
  MeshDeclarations asked;
  CHECK(read_mesh_declarations((root / "asked" / "mesh.gltf").string(), asked));
  CHECK(asked.projection);
  MeshDeclarations plain;
  CHECK(read_mesh_declarations((root / "plain" / "mesh.gltf").string(), plain));
  CHECK_FALSE(plain.projection);
  MeshDeclarations by_scene;
  CHECK(read_mesh_declarations((root / "plain" / "mesh.gltf").string(), by_scene, {},
                               {{0, geometry::material_sampling_projection(true, false, 0u)}}));
  CHECK(by_scene.projection);
  MeshDeclarations withdrawn;
  CHECK(read_mesh_declarations((root / "asked" / "mesh.gltf").string(), withdrawn, {}, {{-1, 0u}}));
  CHECK_FALSE(withdrawn.projection);
}

namespace {

// A wall in the plane z = 0 facing +z, from x0 to x1 and 8 m high, with no coordinates.
Geometry wall(f32 x0, f32 x1) {
  Geometry g;
  g.quad(Vec3{x0, 0.0f, 0.0f}, Vec3{x1, 0.0f, 0.0f}, Vec3{x1, 8.0f, 0.0f}, Vec3{x0, 8.0f, 0.0f},
         nullptr);
  return g;
}

// A 4 m box standing on the ground at the origin, its four walls and its roof, each face's quad
// counter-clockwise from outside, with no coordinates.
Geometry box() {
  Geometry g;
  const Vec3 centre{0.0f, 2.0f, 0.0f};
  const auto face = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    const Vec3 n = cross(b - a, d - a);
    if (dot(n, 0.25f * (a + b + c + d) - centre) < 0.0f)
      g.quad(d, c, b, a, nullptr);
    else
      g.quad(a, b, c, d, nullptr);
  };
  face({2, 0, -2}, {2, 0, 2}, {2, 4, 2}, {2, 4, -2});
  face({-2, 0, -2}, {-2, 0, 2}, {-2, 4, 2}, {-2, 4, -2});
  face({-2, 0, 2}, {2, 0, 2}, {2, 4, 2}, {-2, 4, 2});
  face({-2, 0, -2}, {2, 0, -2}, {2, 4, -2}, {-2, 4, -2});
  face({-2, 4, -2}, {2, 4, -2}, {2, 4, 2}, {-2, 4, 2});
  return g;
}

// Pixels whose colour differs in any channel by more than `codes`.
u64 differing_by(const CapturedFrame& a, const CapturedFrame& b, int codes) {
  REQUIRE(a.color.size() == b.color.size());
  u64 n = 0;
  for (u32 i = 0; i < a.color.size(); i += 4)
    for (u32 c = 0; c < 3; ++c)
      if (std::abs(int{a.color[i + c]} - int{b.color[i + c]}) > codes) {
        ++n;
        break;
      }
  return n;
}

// The ramps' directions on the pixels whose normal is `normal` (within the normals channel's
// rounding): neighbours along a row whose red rises to the right or falls, and neighbours along a
// column whose green rises up the picture or falls.
struct Ramps {
  u64 pixels = 0;
  u64 red_right = 0, red_left = 0, green_up = 0, green_down = 0;
};
Ramps ramps(const CapturedFrame& f, Vec3 normal) {
  const auto on = [&](u32 x, u32 y) {
    if (!covered(f, x, y)) return false;
    const u8* n = &f.normals[(y * f.width + x) * 3];
    for (u32 c = 0; c < 3; ++c) {
      const int want = static_cast<int>(std::lround((normal[c] * 0.5f + 0.5f) * 255.0f));
      if (std::abs(int{n[c]} - want) > 3) return false;
    }
    return true;
  };
  Ramps r;
  for (u32 y = 1; y < f.height; ++y) {
    for (u32 x = 0; x + 1 < f.width; ++x) {
      if (!on(x, y)) continue;
      ++r.pixels;
      const u8* p = &f.color[(y * f.width + x) * 4];
      if (on(x + 1, y)) {
        const int d = int{f.color[(y * f.width + x + 1) * 4]} - int{p[0]};
        if (d > 0) ++r.red_right;
        if (d < 0) ++r.red_left;
      }
      if (on(x, y - 1)) {
        const int d = int{f.color[((y - 1) * f.width + x) * 4 + 1]} - int{p[1]};
        if (d > 0) ++r.green_up;
        if (d < 0) ++r.green_down;
      }
    }
  }
  return r;
}

}  // namespace

// **The pattern runs on across a cell's edge.** Two instances of one 8 m wall abut at x = 0, the
// first in cell -1 (its origin at x = -8 m, where a 3 m tile's phase is 2,000 mm) and the second in
// cell 0, both in the world's form: the picture is the one a single 16 m wall in cell -1 draws,
// pixel for pixel within rounding, so the second instance's pattern starts where the first's ends.
// The mesh's own form restarts at each instance's origin, and is held to differ, so the count can
// fail.
TEST_CASE("renderer: a projected material's world form runs on across a cell's edge") {
  const test::TempDir tmp("engine_renderer_projected_seam");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_mesh(root / "half", wall(0.0f, 8.0f), ""));
  REQUIRE(write_mesh(root / "whole", wall(0.0f, 16.0f), ""));
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  static_assert(gfx::projection_phase_mm(-1, 3000u) == 2000u);
  const Vector<SceneMeshInfo::MaterialProjection> world = {
      {-1, geometry::material_sampling_projection(true, true, 3000u)}};
  const Vector<SceneMeshInfo::MaterialProjection> own = {
      {-1, geometry::material_sampling_projection(true, false, 3000u)}};
  const WorldPos left{-8.0, 0.0, 0.0};  // cell -1
  const WorldPos right = WorldPos::origin();
  const WorldPos eye{0.0, 4.0, 10.0};
  const WorldPos target{0.0, 4.0, 0.0};
  const auto draw = [&](const char* mesh, const Vector<SceneMeshInfo::MaterialProjection>& p,
                        const Vector<WorldPos>& more) {
    Rig rig;
    rig.build(device, (root / mesh / "mesh.gltf").string(), ddc, left, p, {}, more);
    REQUIRE(rig.scene.has_projected_materials());
    return rig.shot(eye, target);
  };
  const CapturedFrame two = draw("half", world, {right});
  const CapturedFrame one = draw("whole", world, {});
  const CapturedFrame two_own = draw("half", own, {right});
  u64 lit = 0;
  for (u32 i = 0; i < one.ids.size(); i += k_id_words)
    if (one.ids[i] != k_no_id) ++lit;
  const u64 seam = differing_by(two, one, 4);
  const u64 restarted = differing_by(two_own, one, 4);
  MESSAGE("two walls abutting across cells -1 and 0 against one wall: "
          << seam << " of " << lit
          << " pixels differ; the mesh "
             "form "
          << restarted);
  REQUIRE(lit > 40000u);
  CHECK(seam <= k_size);  // at most the seam's one column
  CHECK(restarted > 1000u);
  device.destroy();
}

// **Each plane is the right way round** ("u right, image up" on every face): the asymmetric ramp
// (red along the image's u, green up the image) on a box's four walls, each seen straight on from
// outside, and on its roof seen from above and in front, in the world's form at a 2 m tile. On the
// pixels of the face looked at, red rises to the picture's right and green up it, many times as
// often as either falls (the falls are the tile's edges, where a ramp starts again); a plane
// transposed reads no red ramp along the rows, a mirrored one reads it falling.
TEST_CASE("renderer: a projected material reads u right and image up on every face") {
  const test::TempDir tmp("engine_renderer_projected_ramps");
  const std::filesystem::path root = tmp.native();
  const std::string ddc = (root / "ddc").string();
  REQUIRE(write_mesh(root / "box", box(), extras_for("world", 2.0f), true));
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  Rig rig;
  rig.build(device, (root / "box" / "mesh.gltf").string(), ddc, WorldPos::origin());
  REQUIRE(rig.scene.has_projected_materials());
  struct View {
    const char* name;
    Vec3 normal;
    WorldPos eye;
    WorldPos target;
  };
  const View views[] = {
      {"+x", {1, 0, 0}, {10.0, 2.0, 0.0}, {2.0, 2.0, 0.0}},
      {"-x", {-1, 0, 0}, {-10.0, 2.0, 0.0}, {-2.0, 2.0, 0.0}},
      {"+z", {0, 0, 1}, {0.0, 2.0, 10.0}, {0.0, 2.0, 2.0}},
      {"-z", {0, 0, -1}, {0.0, 2.0, -10.0}, {0.0, 2.0, -2.0}},
      {"roof", {0, 1, 0}, {0.0, 12.0, 4.0}, {0.0, 4.0, 0.0}},
  };
  for (const View& v : views) {
    const Ramps r = ramps(rig.shot(v.eye, v.target), v.normal);
    MESSAGE(std::string(v.name) << ": " << r.pixels << " pixels; red rises right " << r.red_right << ", falls "
                   << r.red_left << "; green rises up " << r.green_up << ", falls "
                   << r.green_down);
    CHECK(r.pixels > 5000u);
    CHECK(r.red_right > 8 * r.red_left);
    CHECK(r.green_up > 8 * r.green_down);
  }
}

// **A mesh-form projection on a mesh that deforms is refused at the load** (`gfx::set_projection`,
// whose `deforms` the GPU scene fills from the deform table's rule): its corners in mesh space are
// the pool's bent ones, so the pattern would swim as the surface bends. The world's form is kept.
TEST_CASE("renderer: a mesh-form projection on a deforming mesh is refused, the world's kept") {
  gfx::ResolveMaterial own{};
  const u32 before = own.flags;
  const char* refused = gfx::set_projection(own, false, 750u, true);
  REQUIRE(refused != nullptr);
  CHECK(std::string(refused).find("deforms") != std::string::npos);
  CHECK(own.flags == before);
  gfx::ResolveMaterial world{};
  CHECK(gfx::set_projection(world, true, 750u, true) == nullptr);
  CHECK(gfx::material_projected(world));
  gfx::ResolveMaterial rigid{};
  CHECK(gfx::set_projection(rigid, false, 750u, false) == nullptr);
}
