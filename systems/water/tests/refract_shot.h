#pragma once

// The pool the cases of what is under the water draw, and how they draw it
// (refract_scene_tests.cpp, water_eye_scene_tests.cpp, vertex_colour_bed_tests.cpp,
// wet_slab_tests.cpp, decal_bed_tests.cpp;
// docs/subsystems/water.md, "What is under the water"): a basin of the renderer's ground filled
// with a body of water, two meshes of one colour, a live body over flat ground, a shot of any of
// them through the resolve's ray-traced water module with each switch as the shot names it, and two
// pictures compared. A file each and not one because the eye under the water, the vertex colours,
// the wet slab and a decal are pipelines of their own, minutes of a card that has not met them, and
// a file is what a part of the suite is dealt (T454; docs/ci/what-to-run.md, "Parts dealt by
// cost").

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_eye.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace engine::refract_test {

using namespace engine::renderer;

inline std::string base64(const std::vector<u8>& bytes) {
  static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const u32 a = bytes[i];
    const u32 b = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
    const u32 c = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
    const u32 w = (a << 16) | (b << 8) | c;
    out += k[(w >> 18) & 63];
    out += k[(w >> 12) & 63];
    out += i + 1 < bytes.size() ? k[(w >> 6) & 63] : '=';
    out += i + 2 < bytes.size() ? k[w & 63] : '=';
  }
  return out;
}

template <typename T>
void put(std::vector<u8>& out, T value) {
  u8 raw[sizeof(T)];
  std::memcpy(raw, &value, sizeof(T));
  out.insert(out.end(), raw, raw + sizeof(T));
}

// A closed box from (-hx, 0, -hz) to (hx, h, hz) of one colour, as a glTF with its buffer inline.
// R244: with `vertex_color`, every vertex carries it as `COLOR_0`.
inline std::string box_gltf(f32 hx, f32 h, f32 hz, const char* color,
                            const Vec3* vertex_color = nullptr) {
  const f32 x0 = -hx, x1 = hx, y0 = 0.0f, y1 = h, z0 = -hz, z1 = hz;
  struct Face {
    f32 n[3];
    f32 p[4][3];
  };
  const Face faces[6] = {
      {{1, 0, 0}, {{x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}}},
      {{-1, 0, 0}, {{x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {x0, y0, z0}}},
      {{0, 1, 0}, {{x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}}},
      {{0, -1, 0}, {{x0, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}}},
      {{0, 0, 1}, {{x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {x0, y0, z1}}},
      {{0, 0, -1}, {{x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}}},
  };
  std::vector<u8> bin;
  for (const Face& f : faces)
    for (const auto& p : f.p)
      for (const f32 v : p)
        put(bin, v);
  for (const Face& f : faces)
    for (u32 c = 0; c < 4; ++c)
      for (const f32 v : f.n)
        put(bin, v);
  for (u16 f = 0; f < 6; ++f) {
    const u16 b = static_cast<u16>(f * 4);
    const u16 tri[6] = {b, static_cast<u16>(b + 2), static_cast<u16>(b + 1),
                        b, static_cast<u16>(b + 3), static_cast<u16>(b + 2)};
    for (const u16 i : tri)
      put(bin, i);
  }
  const bool colored = vertex_color != nullptr;
  for (u32 v = 0; colored && v < 24; ++v) {  // from byte 648, on a 4-byte boundary
    put(bin, vertex_color->x);
    put(bin, vertex_color->y);
    put(bin, vertex_color->z);
  }
  char text[4096];
  std::snprintf(text, sizeof(text), R"({
  "asset": {"version": "2.0"},
  "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
  "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [%s, 1],
                 "metallicFactor": 0, "roughnessFactor": 1}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1%s}, "indices": 2,
                              "material": 0}]}],
  "buffers": [{"byteLength": %u, "uri": "data:application/octet-stream;base64,%s"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 288, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 576, "byteLength": 72}%s],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3",
     "min": [%g, 0, %g], "max": [%g, %g, %g]},
    {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 36, "type": "SCALAR"}%s]
})",
                color, colored ? R"(, "COLOR_0": 3)" : "", static_cast<u32>(bin.size()),
                base64(bin).c_str(),
                colored ? R"(, {"buffer": 0, "byteOffset": 648, "byteLength": 288})" : "",
                static_cast<f64>(x0), static_cast<f64>(z0), static_cast<f64>(x1),
                static_cast<f64>(y1), static_cast<f64>(z1),
                colored ? R"(, {"bufferView": 3, "componentType": 5126, "count": 24, "type": "VEC3"})"
                        : "");
  return text;
}

// The pool: a basin of the renderer's ground (a bowl 6 m deep, 30 m in radius, in a plain), a body
// that fills it from its middle at 2 m below the plain, its water clear and calm. `objects` are
// the scene's instances after the meshes `log` (a yellow log 1.2 m by 0.3 m by 0.3 m) and `plate`
// (a white plate 6 m square, 0.2 m thick). W369: `basin_depth` deepens or shallows the bowl, so
// the water over its middle is `basin_depth - 2` metres.
inline std::string pool_scene(const char* instances, bool flat, const char* water_extra = "",
                              f64 basin_depth = 6.0) {
  char text[4096];
  std::snprintf(text, sizeof(text), R"({
  "format": "engine.scene.v1",
  "name": "refract-test",
  "meshes": [{"name": "log", "path": "log.gltf"}, {"name": "plate", "path": "plate.gltf"}],
  "instances": [%s],
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 30, "depth": %g}]},
  "water": [{"name": "pool", "level_m": -2,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 60}},
             "wind_follow": false, "wave_amplitude_m": %s, "wave_length_m": 2.0%s}]
})",
                instances, basin_depth, flat ? "0" : "0.01", water_extra);
  return text;
}

// W369: a live body over flat ground, the grid body of live_body_scene_tests.cpp (16 m by 12 m,
// its datum the ground at y = 0, no wet band) with the same two meshes; its depths come from the
// shot (`ShotDesc::live_depths`).
inline std::string live_scene(const char* instances) {
  char text[4096];
  std::snprintf(text, sizeof(text), R"({
  "format": "engine.scene.v1",
  "name": "refract-live",
  "meshes": [{"name": "log", "path": "log.gltf"}, {"name": "plate", "path": "plate.gltf"}],
  "instances": [%s],
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "basin", "level_m": 0.4,
             "shape": {"grid": {"corner": [-8, 0, -6], "nx": 64, "nz": 48, "cell_m": 0.25}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})",
                instances);
  return text;
}
inline constexpr u32 k_live_nx = 64;
inline constexpr u32 k_live_nz = 48;

inline bool gpu_here() {
  gfx::Device probe;
  std::string why;
  // engine-lint: allow-test-device-profile what the callers' cases draw is traced
  if (!probe.create(gfx::DeviceOptions{}, &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return false;
  }
  const bool ok = probe.features().buffer_int64_atomics && probe.features().ray_query &&
                  probe.features().acceleration_structure;
  probe.destroy();
  if (!ok) MESSAGE("no 64-bit atomics or ray queries here: nothing under the water is traced");
  return ok;
}

struct Shot {
  CapturedFrame frame;
  u32 water_instance = ~0u;
  u32 log_instance = ~0u;  // W369: the first instance of the `log` mesh (mesh 0)
  Stats stats;
  u32 shores = 0;  // W369: the scene's shore records (`GpuScene::water_shore_count`)
  u32 live = 0;    // and its live grids
  u32 ground = 0;  // and the block's ground word (`GpuScene::water_ground_mesh`)
  // W445: how many textures the bound holds by level and its late count, 0 with the bound off, and
  // the level the `log` mesh's own texture is resident from (`log_texture_top`).
  u32 texture_managed = 0;
  u64 texture_late = 0;
  u32 log_texture_top = ~0u;
};

struct Restore {
  ~Restore() {
    (void)tunables::apply_overrides("renderer.water.refract=1");
    (void)tunables::apply_overrides("renderer.water.refract_volume=true");
    (void)tunables::apply_overrides("renderer.water.refract_objects=true");  // the default
    (void)tunables::apply_overrides("renderer.resolve.diagnose=0");
    (void)tunables::apply_overrides("renderer.water.underwater=false");  // W370, the default
    (void)tunables::apply_overrides("renderer.material.vertex_color=false");  // R244, the default
  }
};

struct ShotDesc {
  const char* scene = nullptr;
  WorldPos eye{};
  WorldPos target{};
  bool refract = true;
  bool volume = true;
  bool objects = false;  // W369: `renderer.water.refract_objects`
  bool light_volumes = true;
  bool linear = false;                    // capture the linear radiance (`DisplayEncoding::Linear`)
  const std::string* log_gltf = nullptr;  // W445: the `log` mesh's whole file, null for the box
  const char* log_color = "0.85, 0.8, 0.2";
  // The `log` mesh's half width, height and half depth (W369's stone, post and plank use the slot).
  f32 log_hx = 0.6f;
  f32 log_h = 0.3f;
  f32 log_hz = 0.15f;
  bool set_raster = false;  // W369: draw by `raster` rather than the settings' default
  RasterMode raster = RasterMode::Hardware;
  // W369: a live body's depths, cell (i, j) at j * 64 + i over a bed at the datum; null for none.
  const std::vector<f32>* live_depths = nullptr;
  EyeWater eye_water{};     // W370: the host's answer at the eye (`FrameDesc::eye_water`)
  u32 diagnose = 0;         // W370: `renderer.resolve.diagnose`, a measurement's word
  bool underwater = false;  // W370: `renderer.water.underwater`
  bool name_body = false;   // W370: and the body's instance in `eye_water`, the scene's one body
  bool low = false;         // W370: the water's low tier (`WaterQuality::Low`)
  // R244: the `log` mesh's `COLOR_0`, null for none, and `renderer.material.vertex_color`.
  const Vec3* log_vertex_color = nullptr;
  bool vertex_color = false;
  // W408: the open porosity the scene states for the `log` mesh, below 0 for none, and the rain's
  // wetness (`Mesh.wetting`, `Sky.surface_wetness`).
  f32 log_porosity = -1.0f;
  f32 surface_wetness = 0.0f;
  u32 width = 480;
  u32 height = 320;
};

// Writes the shot's meshes and scene under `tmp` and loads them, with no device.
inline void load_shot(const test::TempDir& tmp, const ShotDesc& d, SceneData& data) {
  REQUIRE(tunables::apply_overrides(d.vertex_color ? "renderer.material.vertex_color=true"
                                                   : "renderer.material.vertex_color=false"));
  {
    std::ofstream file(tmp.file("log.gltf"), std::ios::binary);
    file << (d.log_gltf != nullptr
                 ? *d.log_gltf
                 : box_gltf(d.log_hx, d.log_h, d.log_hz, d.log_color, d.log_vertex_color));
  }
  {
    std::ofstream file(tmp.file("plate.gltf"), std::ios::binary);
    file << box_gltf(3.0f, 0.2f, 3.0f, "0.8, 0.8, 0.8");
  }
  const std::string path = tmp.file("pool.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << d.scene;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  if (d.log_porosity >= 0.0f) {
    REQUIRE(!desc.mesh_info.empty());
    desc.mesh_info[0].wetting.push_back(SceneMeshInfo::MaterialWetting{-1, d.log_porosity});
  }
  desc.surface_wetness = d.surface_wetness;
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
}

// W445: the file a mesh's texture was built into, found by its key.
inline bool read_built_texture(const SourceMesh& mesh, u32 image, texture::TextureData& out) {
  return texture::read_texture_file(
      texture::texture_cache_path(mesh.texture_ddc, mesh.textures[image].key), out);
}

// W445: the level the one texture of the `log` mesh (mesh 0) is resident from; ~0u where that mesh
// has none or several, or where its record cannot be told. The scene's records hold **every**
// texture, the ground's two beside the mesh's and held by level or not, and name neither a mesh nor
// a key: so the record is the one of the extent and the levels the file of the mesh's key has, and
// it has to be the only one.
inline u32 log_texture_top(const GpuScene& scene, const SceneData& data) {
  if (data.sources.empty() || data.sources[0].textures.size() != 1) return ~0u;
  texture::TextureData built;
  if (!read_built_texture(data.sources[0], 0, built)) return ~0u;
  Vector<GpuScene::TextureRecord> records;
  scene.texture_records(records);
  u32 found = 0;
  u32 top = ~0u;
  for (const GpuScene::TextureRecord& record : records) {
    if (record.width != built.width || record.height != built.height ||
        record.levels != built.levels.size())
      continue;
    ++found;
    top = record.top;
  }
  return found == 1 ? top : ~0u;
}

// The renderer's half of `shoot`, in a scope of its own so the scene and the renderer are gone
// before a live body's buffers are (`state` and `bed` 0 where the scene has none).
inline void shoot_scene(const gfx::Device& device, const ShotDesc& d, const SceneData& data,
                        const ResolvedSettings& resolved, u64 state, u64 bed, u32 shots,
                        Shot* out) {
  std::string error;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.has_water());
  if (d.live_depths != nullptr) {
    REQUIRE(scene.water_live_count() == 1);
    REQUIRE(scene.set_water_live_source(0, state, bed));
  }
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = d.width;
  rd.height = d.height;
  if (d.linear) {
    rd.display = gfx::DisplayEncoding::Linear;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
  }
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = d.eye;
  frame.camera.target = d.target;
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  frame.eye_water = d.eye_water;
  CaptureChannels channels;
  channels.ids = true;
  channels.light = d.linear;
  channels.color = !d.linear;  // a linear target has no 8-bit picture, only its light
  u32 water_instance = ~0u;
  u32 log_instance = ~0u;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) water_instance = i;
    if (mesh == 0u && log_instance == ~0u) log_instance = i;
  }
  if (d.name_body) frame.eye_water.instance = water_instance;
  CapturedFrame warm;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, warm, &error), error);
  for (u32 s = 0; s < shots; ++s) {
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out[s].frame, &error), error);
    out[s].water_instance = water_instance;
    out[s].log_instance = log_instance;
    out[s].stats = renderer.stats();
    out[s].shores = scene.water_shore_count();
    out[s].live = scene.water_live_count();
    out[s].ground = scene.water_ground_mesh();
    out[s].texture_managed = scene.texture_bound_use().managed;
    out[s].texture_late = scene.texture_bound_use().late;
    out[s].log_texture_top = log_texture_top(scene, data);
  }
}

// Draws `desc.scene` `shots` times, each after a frame that fills the one-frame-late counts.
inline void shoot(const gfx::Device& device, const test::TempDir& tmp, const ShotDesc& d, u32 shots,
                  Shot* out) {
  REQUIRE(tunables::apply_overrides(d.refract ? "renderer.water.refract=1"
                                              : "renderer.water.refract=0"));
  REQUIRE(tunables::apply_overrides(d.volume ? "renderer.water.refract_volume=true"
                                             : "renderer.water.refract_volume=false"));
  REQUIRE(tunables::apply_overrides(d.objects ? "renderer.water.refract_objects=true"
                                              : "renderer.water.refract_objects=false"));
  const std::string diagnose = "renderer.resolve.diagnose=" + std::to_string(d.diagnose);
  REQUIRE(tunables::apply_overrides(diagnose));
  REQUIRE(tunables::apply_overrides(d.underwater ? "renderer.water.underwater=true"
                                                 : "renderer.water.underwater=false"));
  std::string error;
  SceneData data;
  load_shot(tmp, d, data);
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.off_frustum_casters = d.light_volumes;
  if (d.set_raster) settings.raster = d.raster;
  if (d.low) settings.water_quality = WaterQuality::Low;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE(resolved.casters);
  // W369: a live body's state and bed, alive until the last capture (live_body_scene_tests.cpp).
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  if (d.live_depths != nullptr) {
    REQUIRE(d.live_depths->size() == u64{k_live_nx} * k_live_nz);
    const std::vector<f32> bed(d.live_depths->size(), 0.0f);
    constexpr gfx::BufferUsage k_usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    REQUIRE_MESSAGE(gfx::upload_buffer(device, d.live_depths->data(),
                                       d.live_depths->size() * sizeof(f32), k_usage, state_buffer,
                                       &error),
                    error);
    REQUIRE_MESSAGE(gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage,
                                       bed_buffer, &error),
                    error);
  }
  shoot_scene(device, d, data, resolved, state_buffer.address, bed_buffer.address, shots, out);
  if (d.live_depths != nullptr) {
    gfx::destroy_buffer(device, bed_buffer);
    gfx::destroy_buffer(device, state_buffer);
  }
}

inline bool is_water(const CapturedFrame& f, u32 p, u32 water_instance) {
  return f.ids[p * k_id_words] == water_instance;
}

struct Changes {
  u32 changed = 0;
  u32 off_water = 0;
};

inline Changes changes(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  Changes c;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (std::memcmp(&a.color[p * 4], &b.color[p * 4], 3) == 0) continue;
    ++c.changed;
    if (!is_water(a, p, water_instance)) ++c.off_water;
  }
  return c;
}

}  // namespace engine::refract_test
