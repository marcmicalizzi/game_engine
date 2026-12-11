// G225 (assets.md, "Named parts"; renderer.md, "Picking"): a glTF's named nodes reach a loaded
// scene as parts, and a captured frame's pixel names the node whose surface it shows, at the
// finest level and at a coarse one, whether the load built the mesh (a miss) or read the container
// a miss wrote (a hit). The file is written by the test: six named patches instancing one mesh, one
// with `extras`, and a patch with no name. Each picked pixel is checked against where its triangle
// lies, not against a projection: the triangle's centroid says which patch it is on. Skipped with a
// message on a machine with no Vulkan device, as every renderer test is.
#include "test_device.h"

#include <core/math/math.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/named_parts.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_size = 256;
constexpr u32 k_columns = 3;
constexpr u32 k_rows = 2;
constexpr u32 k_named = k_columns * k_rows;
constexpr u32 k_grid = 16;  // quads a side of a patch: 512 triangles
constexpr f32 k_spacing = 3.0f;
constexpr f32 k_patch = 2.0f;

std::string building_name(u32 building) {
  char text[32];
  std::snprintf(text, sizeof(text), "building_%02u", building);
  return text;
}

void put_f32(std::vector<u8>& out, f32 v) {
  const u8* bytes = reinterpret_cast<const u8*>(&v);
  out.insert(out.end(), bytes, bytes + 4);
}

// `<dir>/tile.gltf` and its `.bin`: a root "tile" holding six named patches on a 3 x 2 layout
// (building_00 to building_05, every one an instance of the one mesh, building_04 with `extras`)
// and one patch with no name on the row past them.
std::string write_tile(const std::filesystem::path& dir) {
  std::filesystem::create_directories(dir);
  std::vector<u8> bin;
  const u32 vertex_count = (k_grid + 1) * (k_grid + 1);
  const u32 index_count = k_grid * k_grid * 6;
  for (u32 j = 0; j <= k_grid; ++j) {
    for (u32 i = 0; i <= k_grid; ++i) {
      const f32 x = k_patch * static_cast<f32>(i) / static_cast<f32>(k_grid);
      const f32 y = k_patch * static_cast<f32>(j) / static_cast<f32>(k_grid);
      put_f32(bin, x);
      put_f32(bin, y);
      put_f32(bin, 0.05f * std::sin(3.0f * x) * std::cos(2.0f * y));
    }
  }
  for (u32 v = 0; v < vertex_count; ++v) {
    put_f32(bin, 0.0f);
    put_f32(bin, 0.0f);
    put_f32(bin, 1.0f);
  }
  for (u32 j = 0; j < k_grid; ++j) {
    for (u32 i = 0; i < k_grid; ++i) {
      const u32 a = j * (k_grid + 1) + i;
      for (const u32 index : {a, a + 1, a + k_grid + 2, a, a + k_grid + 2, a + k_grid + 1}) {
        const u8* bytes = reinterpret_cast<const u8*>(&index);
        bin.insert(bin.end(), bytes, bytes + 4);
      }
    }
  }
  std::string nodes = "{\"name\":\"tile\",\"children\":[";
  for (u32 b = 0; b <= k_named; ++b)
    nodes += (b == 0 ? "" : ",") + std::to_string(b + 1);
  nodes += "]}";
  for (u32 b = 0; b < k_named; ++b) {
    nodes += ",{\"name\":\"" + building_name(b) + "\",\"mesh\":0,\"translation\":[" +
             std::to_string(static_cast<f32>(b % k_columns) * k_spacing) + "," +
             std::to_string(static_cast<f32>(b / k_columns) * k_spacing) + ",0]";
    if (b == 4) nodes += ",\"extras\":{\"OBJECTID\":1004}";
    nodes += "}";
  }
  nodes += ",{\"mesh\":0,\"translation\":[0," + std::to_string(k_spacing * k_rows) + ",0]}";
  const u32 positions_bytes = vertex_count * 12;
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[" +
      nodes +
      "],\"meshes\":[{\"name\":\"patch\",\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1},\"indices\":2,\"material\":0}]}],"
      "\"materials\":[{\"name\":\"concrete\",\"pbrMetallicRoughness\":{\"metallicFactor\":0}}],"
      "\"buffers\":[{\"uri\":\"tile.bin\",\"byteLength\":" +
      std::to_string(bin.size()) + "}],\"bufferViews\":[" +
      "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" + std::to_string(positions_bytes) + "}," +
      "{\"buffer\":0,\"byteOffset\":" + std::to_string(positions_bytes) +
      ",\"byteLength\":" + std::to_string(positions_bytes) + "}," +
      "{\"buffer\":0,\"byteOffset\":" + std::to_string(2 * positions_bytes) +
      ",\"byteLength\":" + std::to_string(index_count * 4) + "}],\"accessors\":[" +
      "{\"bufferView\":0,\"componentType\":5126,\"type\":\"VEC3\",\"count\":" +
      std::to_string(vertex_count) + ",\"min\":[0,0,-0.05],\"max\":[2,2,0.05]}," +
      "{\"bufferView\":1,\"componentType\":5126,\"type\":\"VEC3\",\"count\":" +
      std::to_string(vertex_count) + "}," +
      "{\"bufferView\":2,\"componentType\":5125,\"type\":\"SCALAR\",\"count\":" +
      std::to_string(index_count) + "}]}";
  const std::filesystem::path path = dir / "tile.gltf";
  std::ofstream(path, std::ios::binary) << json;
  std::ofstream(dir / "tile.bin", std::ios::binary)
      .write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
  return path.string();
}

// Which patch a point of the tile is on: the named building's index, `k_named` for the patch with
// no name, ~0u for a point between patches (a triangle is never there).
u32 patch_at(f32 x, f32 y) {
  const f32 column = std::floor(x / k_spacing);
  const f32 row = std::floor(y / k_spacing);
  if (column < 0.0f || row < 0.0f || x - column * k_spacing > k_patch ||
      y - row * k_spacing > k_patch) {
    return ~0u;
  }
  const u32 c = static_cast<u32>(column);
  const u32 r = static_cast<u32>(row);
  if (r < k_rows && c < k_columns) return r * k_columns + c;
  if (r == k_rows && c == 0) return k_named;
  return ~0u;
}

struct TileRig {
  SceneData data;
  GpuScene scene;
  SceneRenderer renderer;
  bool made = false;

  void build(const gfx::Device& device, const std::string& mesh, const std::string& ddc,
             f32 lod_px) {
    std::string error;
    SceneDesc desc;
    desc.meshes.push_back(mesh);
    desc.cache = true;
    desc.ddc = ddc;
    REQUIRE_MESSAGE(load_scene(desc, data, error), "scene: " << error);
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.lod_px = lod_px;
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

  // From above the tile's middle, leaning back a little so no axis of the view is the tile's.
  CapturedFrame shot() {
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), Vec3{4.0f, -2.0f, 13.0f});
    frame.camera.target = absolute(WorldPos::origin(), Vec3{4.0f, 4.0f, 0.0f});
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    CapturedFrame out;
    std::string error;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    return out;
  }

  ~TileRig() {
    if (!made) return;
    renderer.destroy();
    scene.destroy();
  }
};

// What one frame's picks came to.
struct Picks {
  u32 named = 0;    // pixels on a named patch, every one named rightly
  u32 unnamed = 0;  // pixels on the patch with no name, every one naming none
  u32 coarse = 0;   // pixels whose cluster is above the finest level
  u32 per_building[k_named] = {};
};

// Every covered pixel's triangle, its centroid's patch, and the part the pick names for it.
Picks check_picks(const TileRig& rig, const CapturedFrame& frame) {
  Picks picks;
  const geometry::ClusterLodMesh& lod = rig.data.lod;
  for (u32 p = 0; p < frame.width * frame.height; ++p) {
    const u32 instance = frame.ids[p * k_id_words + 0];
    const u32 cluster = frame.ids[p * k_id_words + 1];
    const u32 triangle = frame.ids[p * k_id_words + 2];
    if (instance == k_no_id) continue;
    REQUIRE(cluster < lod.mesh.clusters.size());
    const geometry::ClusterDesc& desc = lod.mesh.clusters[cluster];
    REQUIRE(triangle < desc.triangle_count);
    const u32 packed = lod.mesh.triangles[desc.triangle_offset + triangle];
    const Vec3 a = lod.mesh.vertices[desc.vertex_offset + (packed & 0xffu)];
    const Vec3 b = lod.mesh.vertices[desc.vertex_offset + ((packed >> 8) & 0xffu)];
    const Vec3 c = lod.mesh.vertices[desc.vertex_offset + ((packed >> 16) & 0xffu)];
    const u32 patch = patch_at((a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f);
    REQUIRE(patch != ~0u);
    if (lod.lod[cluster].level > 0) ++picks.coarse;
    PickedPart picked;
    const bool named = picked_part(rig.scene, instance, cluster, picked);
    if (patch == k_named) {
      CHECK_FALSE(named);
      ++picks.unnamed;
      continue;
    }
    REQUIRE(named);
    CHECK(picked.name == building_name(patch));
    CHECK(picked.extras == (patch == 4 ? std::string_view(R"({"OBJECTID":1004})") : ""));
    ++picks.named;
    ++picks.per_building[patch];
  }
  return picks;
}

}  // namespace

// **A picked pixel names its node at every level, from a miss and from a hit.** Six named patches
// of one mesh and one with none, drawn from above at the finest threshold and at one that keeps
// only the DAG's roots; the first load builds the mesh and writes the container, the second reads
// it back. Every covered pixel names the patch its triangle lies on, the census by part counts
// each building's pixels as the picks do, and the two loads name the same pixels alike.
TEST_CASE("renderer: a captured pixel names the glTF node it shows, at every level") {
  const test::TempDir tmp("engine_renderer_named_parts");
  const std::filesystem::path root = tmp.native();
  const std::string mesh = write_tile(root / "tile");
  const std::string ddc = (root / "ddc").string();

  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  u32 fine_by_load[2][k_named] = {};
  // The first load is the miss, which builds the mesh and writes the container; every later one is
  // a hit that reads it back.
  for (u32 load = 0; load < 2; ++load) {
    for (const f32 lod_px : {1.0e-6f, 1.0e5f}) {
      INFO("load " << load << ", threshold " << lod_px << " px");
      TileRig rig;
      rig.build(device, mesh, ddc, lod_px);
      REQUIRE(rig.data.sources.size() == 1);
      CHECK(rig.data.sources[0].named_parts.size() == k_named);
      CHECK(rig.data.sources[0].cluster_named_part.size() == rig.data.parts[0].cluster_count);
      const CapturedFrame frame = rig.shot();
      const Picks picks = check_picks(rig, frame);
      CHECK(picks.unnamed > 100);
      for (u32 b = 0; b < k_named; ++b) {
        INFO(building_name(b));
        CHECK(picks.per_building[b] > 100);
      }
      // The finest threshold draws the leaves; the coarse one draws above them.
      if (lod_px < 1.0f) {
        CHECK(picks.coarse == 0);
        for (u32 b = 0; b < k_named; ++b)
          fine_by_load[load][b] = picks.per_building[b];
      } else {
        CHECK(picks.coarse == picks.named + picks.unnamed);
      }
      // The census by part: one entry a building, its pixels the picks'.
      Vector<FramePart> parts;
      frame_parts(rig.scene, std::span<const u32>(frame.ids.data(), frame.ids.size()), parts);
      REQUIRE(parts.size() == k_named);
      u32 counted = 0;
      for (const FramePart& part : parts) {
        PickedPart picked;
        REQUIRE(!part.clusters.empty());
        REQUIRE(picked_part(rig.scene, part.instance, part.clusters[0], picked));
        u32 building = k_named;
        for (u32 b = 0; b < k_named; ++b)
          building = picked.name == building_name(b) ? b : building;
        REQUIRE(building < k_named);
        CHECK(part.pixels == picks.per_building[building]);
        counted += part.pixels;
      }
      CHECK(counted == picks.named);
    }
  }
  for (u32 b = 0; b < k_named; ++b)
    CHECK(fine_by_load[0][b] == fine_by_load[1][b]);
}
