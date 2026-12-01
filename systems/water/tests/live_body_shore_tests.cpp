// W233: a live body's drawn waterline lies on its depth's zero within a tenth of a cell
// (docs/subsystems/water.md, "A body drawn from the live state"; the grounding, the tolerance and
// the measurement of the rule before it are docs/experiments/live-waterline-grounding.md). A plane
// ramp is drawn as the ground under a grid body whose bed is the same plane at its cells' centres,
// and the state holds still or gently flowing water over it; seen from straight above at about a
// centimetre a pixel, every pair of neighbouring pixels of which one is the body's and the other
// the ground's is a point of the drawn waterline, and each is held within a tenth of a cell of the
// line where the state's depth is zero. Until W233 a dry vertex beside the water on a bank rising
// less than the park depth a cell was parked under its bed, and the edge followed the wet cells'
// centres three quarters of a cell inland at worst.

#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

constexpr u32 k_cells = 24;  // a side; 6 m at a quarter metre
constexpr f64 k_cell_m = 0.25;
constexpr f64 k_corner = -3.0;     // cell (0, 0)'s low corner, x and z
constexpr f64 k_level = 2.0;       // the block's level; the grid's datum is y = 0
constexpr u32 k_side = 640;        // pixels a side: 8 mm a pixel at the level
constexpr f64 k_eye_height = 7.0;  // 5 m over the level
constexpr f64 k_ramp_half = 15.0;  // the ramp's half side, metres
constexpr f64 k_tolerance = 0.1;   // cells (the grounding page's tolerance)

// One bank: its slope in degrees, the turn of its fall line from +x (45 runs along the mesh's
// diagonal, 135 across it), and the water's own slope falling towards the shore (0: still).
struct Bank {
  f64 slope_deg = 3.0;
  f64 turn_deg = 0.0;
  f64 surface_fall = 0.0;
};

// The zero passes through this point, not on any cell's centre or edge.
constexpr f64 k_zero_x = 0.0731;
constexpr f64 k_zero_z = 0.0417;

// How far up the bank `(x, z)` lies, metres along the fall line from the zero.
f64 along(const Bank& bank, f64 x, f64 z) {
  const f64 turn = bank.turn_deg * 3.14159265358979323846 / 180.0;
  return (x - k_zero_x) * std::cos(turn) + (z - k_zero_z) * std::sin(turn);
}
f64 ground_at(const Bank& bank, f64 x, f64 z) {
  return k_level + std::tan(bank.slope_deg * 3.14159265358979323846 / 180.0) * along(bank, x, z);
}
f64 surface_at(const Bank& bank, f64 x, f64 z) {
  return k_level - bank.surface_fall * along(bank, x, z);
}

std::string base64(const std::vector<u8>& bytes) {
  static constexpr char k_alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (usize i = 0; i < bytes.size(); i += 3) {
    const u32 a = bytes[i];
    const u32 b = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
    const u32 c = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
    const u32 v = (a << 16) | (b << 8) | c;
    out += k_alphabet[(v >> 18) & 63];
    out += k_alphabet[(v >> 12) & 63];
    out += i + 1 < bytes.size() ? k_alphabet[(v >> 6) & 63] : '=';
    out += i + 2 < bytes.size() ? k_alphabet[v & 63] : '=';
  }
  return out;
}

// The ramp: one quad on the bank's plane, two triangles counter-clockwise from +y.
std::string ramp_gltf(const Bank& bank) {
  std::vector<f32> positions;
  f32 lo = 1e9f;
  f32 hi = -1e9f;
  for (const f64 x : {-k_ramp_half, k_ramp_half}) {
    for (const f64 z : {-k_ramp_half, k_ramp_half}) {
      const f32 y = static_cast<f32>(ground_at(bank, x, z));
      lo = std::min(lo, y);
      hi = std::max(hi, y);
      positions.insert(positions.end(), {static_cast<f32>(x), y, static_cast<f32>(z)});
    }
  }
  // Corners (-,-), (-,+), (+,-), (+,+): the grid mesh's own winding.
  const f64 dx = (ground_at(bank, 1.0, 0.0) - ground_at(bank, 0.0, 0.0));
  const f64 dz = (ground_at(bank, 0.0, 1.0) - ground_at(bank, 0.0, 0.0));
  const f64 len = std::sqrt(dx * dx + 1.0 + dz * dz);
  std::vector<f32> normals;
  for (u32 i = 0; i < 4; ++i)
    normals.insert(normals.end(), {static_cast<f32>(-dx / len), static_cast<f32>(1.0 / len),
                                   static_cast<f32>(-dz / len)});
  const u16 indices[6] = {0, 1, 2, 2, 1, 3};
  std::vector<u8> bin(48 + 48 + 12);
  std::memcpy(bin.data(), positions.data(), 48);
  std::memcpy(bin.data() + 48, normals.data(), 48);
  std::memcpy(bin.data() + 96, indices, 12);
  char text[2048];
  std::snprintf(text, sizeof(text), R"({
  "asset": {"version": "2.0"},
  "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
  "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [0.4, 0.35, 0.3, 1],
                 "metallicFactor": 0, "roughnessFactor": 0.9}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2,
                              "material": 0}]}],
  "buffers": [{"byteLength": 108, "uri": "data:application/octet-stream;base64,%s"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48},
                  {"buffer": 0, "byteOffset": 48, "byteLength": 48},
                  {"buffer": 0, "byteOffset": 96, "byteLength": 12}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3",
     "min": [-15, %.9g, -15], "max": [15, %.9g, 15]},
    {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 6, "type": "SCALAR"}]
})",
                base64(bin).c_str(), static_cast<f64>(lo), static_cast<f64>(hi));
  return text;
}

// The flat terrain lies at y = 0, under the whole ramp; the grid's datum is that ground's.
constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "live-body-shore",
  "meshes": [{"name": "ramp", "path": "ramp.gltf"}],
  "instances": [{"mesh": 0, "translation": [0, 0, 0]}],
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "bank", "level_m": 2.0,
             "shape": {"grid": {"corner": [-3, 0, -3], "nx": 24, "nz": 24, "cell_m": 0.25}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";

struct Edge {
  u32 pairs = 0;    // water-to-ground pixel pairs measured
  f64 worst = 0.0;  // cells from the depth's zero
  f64 mean = 0.0;
  u32 water = 0;           // the body's pixels
  u32 water_dry_side = 0;  // ... whose point lies on the dry side by more than the tolerance
};

// Draws `bank` once on the device the case's profile gives and measures the drawn waterline.
// False with `why` where the renderer cannot run here.
bool measure(const Bank& bank, Edge& out, std::string& why) {
  const test::TempDir tmp("water_live_body_shore");
  {
    std::ofstream scene(tmp.file("scene.json"), std::ios::binary);
    scene << k_scene;
    std::ofstream ramp(tmp.file("ramp.gltf"), std::ios::binary);
    ramp << ramp_gltf(bank);
  }
  gfx::Device device;
  if (!device.create(renderer_test::device_options(), &why)) return false;
  if (!device.features().buffer_int64_atomics) {
    why = "no 64-bit buffer atomics here";
    device.destroy();
    return false;
  }
  std::string error;
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.raster = device.features().mesh_shader ? RasterMode::Hardware : RasterMode::Vertex;
  settings.shadows = ShadowMode::Off;  // the edge is geometry: ids alone
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    why = unavailable_reason(check_availability(resolved, device.features()), device);
    device.destroy();
    return false;
  }
  u32 water_instance = ~0u;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) water_instance = i;
  }
  REQUIRE(water_instance != ~0u);
  // The state: the bed is the ramp's plane at each cell's centre, over the datum; the depth the
  // surface less the bed where that is positive.
  std::vector<f32> bed(u64{k_cells} * k_cells);
  std::vector<f32> depth(bed.size(), 0.0f);
  for (u32 j = 0; j < k_cells; ++j) {
    for (u32 i = 0; i < k_cells; ++i) {
      const f64 x = k_corner + (static_cast<f64>(i) + 0.5) * k_cell_m;
      const f64 z = k_corner + (static_cast<f64>(j) + 0.5) * k_cell_m;
      const f64 g = ground_at(bank, x, z);
      bed[u64{j} * k_cells + i] = static_cast<f32>(g);
      depth[u64{j} * k_cells + i] = static_cast<f32>(std::max(surface_at(bank, x, z) - g, 0.0));
    }
  }
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  REQUIRE_MESSAGE(gfx::upload_buffer(device, depth.data(), depth.size() * sizeof(f32), k_usage,
                                     state_buffer, &error),
                  error);
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage, bed_buffer, &error),
      error);
  CapturedFrame frame;
  bool ok = false;
  Camera camera;
  camera.position = WorldPos{0.0, k_eye_height, 0.0};
  camera.target = WorldPos{0.0, 0.0, -0.01};  // straight down, the image's up towards -z
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.water_live_count() == 1);
    REQUIRE(scene.set_water_live_source(0, state_buffer.address, bed_buffer.address));
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_side;
    rd.height = k_side;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc desc_frame;
    desc_frame.camera = camera;
    desc_frame.lod_px = 0.0f;  // the finest clusters: the grid's own triangles
    CaptureChannels channels;
    channels.ids = true;
    channels.depth = true;
    ok = renderer.render_offscreen(desc_frame, &error);
    desc_frame.frame_index = 1;
    ok = ok && renderer.capture(desc_frame, channels, frame, &error);
  }
  gfx::destroy_buffer(device, bed_buffer);
  gfx::destroy_buffer(device, state_buffer);
  device.destroy();
  REQUIRE_MESSAGE(ok, error);

  // The eye's ray through a pixel position, as core/math's look_at and the reversed-Z perspective
  // make it (the viewport flipped: row 0 is the top), met with the water's surface.
  const f64 ex = camera.position.x;
  const f64 ey = camera.position.y;
  const f64 ez = camera.position.z;
  f64 f[3] = {camera.target.x - ex, camera.target.y - ey, camera.target.z - ez};
  const f64 fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
  for (f64& c : f)
    c /= fl;
  f64 s[3] = {-f[2], 0.0, f[0]};  // cross(f, +y)
  const f64 sl = std::sqrt(s[0] * s[0] + s[2] * s[2]);
  s[0] /= sl;
  s[2] /= sl;
  const f64 u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2],
                    s[0] * f[1] - s[1] * f[0]};
  const f64 t = std::tan(static_cast<f64>(camera.fov_y) * 0.5);
  const auto point = [&](f64 px, f64 py, f64& x, f64& z) {
    const f64 nx = 2.0 * px / k_side - 1.0;
    const f64 ny = 1.0 - 2.0 * py / k_side;
    const f64 d[3] = {f[0] + nx * t * s[0] + ny * t * u[0], f[1] + nx * t * s[1] + ny * t * u[1],
                      f[2] + nx * t * s[2] + ny * t * u[2]};
    x = ex;
    z = ez;
    for (u32 k = 0; k < 4; ++k) {  // the surface's height where the ray meets it
      const f64 reach = (surface_at(bank, x, z) - ey) / d[1];
      x = ex + d[0] * reach;
      z = ez + d[2] * reach;
    }
  };
  const f64 inner = 2.5;  // a cell and more inside the grid's outermost centres
  const auto is_water = [&](u32 p) { return frame.ids[u64{p} * k_id_words] == water_instance; };
  const auto covered = [&](u32 p) { return frame.depth[p] > 0.0f; };
  f64 sum = 0.0;
  for (u32 py = 0; py < k_side; ++py) {
    for (u32 px = 0; px < k_side; ++px) {
      const u32 p = py * k_side + px;
      if (!covered(p)) continue;
      if (is_water(p)) {
        f64 x = 0.0;
        f64 z = 0.0;
        point(px + 0.5, py + 0.5, x, z);
        ++out.water;
        if (along(bank, x, z) > k_tolerance * k_cell_m) ++out.water_dry_side;
      }
      for (u32 axis = 0; axis < 2; ++axis) {
        const u32 qx = px + (axis == 0 ? 1u : 0u);
        const u32 qy = py + (axis == 1 ? 1u : 0u);
        if (qx >= k_side || qy >= k_side) continue;
        const u32 q = qy * k_side + qx;
        if (!covered(q) || is_water(p) == is_water(q)) continue;
        f64 x = 0.0;
        f64 z = 0.0;
        point((px + qx) * 0.5 + 0.5, (py + qy) * 0.5 + 0.5, x, z);
        if (std::fabs(x) > inner || std::fabs(z) > inner) continue;
        const f64 cells = std::fabs(along(bank, x, z)) / k_cell_m;
        ++out.pairs;
        sum += cells;
        out.worst = std::max(out.worst, cells);
      }
    }
  }
  if (out.pairs > 0) out.mean = sum / out.pairs;
  return true;
}

void hold(const Bank& bank, const char* name) {
  Edge edge;
  std::string why;
  if (!measure(bank, edge, why)) {
    MESSAGE("renderer unavailable here: " << why);
    return;
  }
  MESSAGE(std::string(name) << ": " << edge.pairs << " pixel pairs on the waterline, " << edge.worst
                            << " cells from the depth's zero at worst, " << edge.mean
                            << " on average; " << edge.water << " water pixels, "
                            << edge.water_dry_side << " of them over the dry side");
  // The ray's mapping is the renderer's: the body's pixels lie on the wet side of the zero.
  CHECK(edge.water > k_side * k_side / 4u);
  CHECK(edge.water_dry_side * 1000u <= edge.water);
  // The whole line, about 5 m of it, is measured.
  CHECK(edge.pairs > 300u);
  CHECK(edge.worst <= k_tolerance);
}

}  // namespace

TEST_CASE("water live body: a 3 degree bank's waterline lies on the depth's zero along the grid") {
  hold(Bank{3.0, 0.0, 0.0}, "3 degrees along the grid");
}

TEST_CASE(
    "water live body: a 3 degree bank's waterline lies on the depth's zero across the "
    "mesh's diagonal") {
  hold(Bank{3.0, 135.0, 0.0}, "3 degrees turned 135");
}

TEST_CASE(
    "water live body: a 3 degree bank's waterline lies on the depth's zero under a surface "
    "falling to the shore") {
  hold(Bank{3.0, 20.0, 1.0 / 300.0}, "3 degrees turned 20 under a 1:300 fall");
}

#endif  // ENGINE_WATER_TESTS_DUNES
