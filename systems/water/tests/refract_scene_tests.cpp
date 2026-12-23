// What is under the water is seen, on a GPU (docs/subsystems/water.md, "What is under the water";
// roadmap S86): a pool filling a basin of the renderer's ground, drawn through the renderer's
// reader and the resolve's ray-traced water module with the refraction ray on and off
// (`renderer.water.refract`). A pool over bare ground draws the same bytes either way (the ground
// stays the depth map's answer); a log on the bed is seen through the surface, on the water's
// pixels only, and the same frame twice is the same bytes; a log the frustum's bottom edge leaves
// out is still seen, because the submerged caster volume builds it into the frame's structures
// (`renderer.water.refract_volume`), as a caster and never drawn; and the sun that reaches a hit
// under the water is dimmed by Beer–Lambert over its refracted path up to the surface, against
// the double-precision reference (`water_reference.h`'s `submerged_sun`).
//
// W369 (`renderer.water.refract_objects`, on since 2026-12-20): with the switch, what stands in
// the water is whole to its waterline — a stone lower than the old ground margin, a post in water
// shallower than the old 0.15 m of path, a plank under a live body's 10 cm — and the bare pool
// still draws what it drew, its ground now told by what it is, as does a pool with no shore record
// and no live grid, whose ground the block names (`ResolveParams::water_ground_mesh`). Off, the
// pipelines and the pictures are the ones before. Every case sets the switch for each shot and
// puts it back to its default.
#include <core/json/json.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_eye.h>
#include <systems/renderer/water_refract.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests
#include <wet_surface_reference.h>

using namespace engine;
using namespace engine::renderer;

TEST_CASE("water refract: the submerged volume is the frustum's water pushed out by the spread") {
  // A camera 2 m over a level at -2 m (the eye is the frame's origin), looking level along +z with
  // a 60-degree field of view: the frustum's bottom edge meets the level 3.46 m out.
  const Mat4 view_proj =
      perspective_reversed_z(60.0f * 3.14159265f / 180.0f, 1.5f, 0.1f) *
      look_at(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 1.0f}, Vec3{0.0f, 1.0f, 0.0f});
  const CasterBounds bounds{Vec3{0.0f, 0.0f, 0.0f}, 200.0f};
  CasterVolume volume;
  REQUIRE(fit_water_refract_volume(view_proj, -2.0f, -6.0f, 2.0f, 500.0f, bounds, volume));
  CHECK(volume.plane_count >= 5u);
  const auto inside = [&](Vec3 p) {
    for (u32 i = 0; i < volume.plane_count; ++i)
      if (volume.planes[i].distance(p) < 0.0f) return false;
    return true;
  };
  // Under the frame's bottom edge, a metre nearer than where it meets the level, 3 m down: inside
  // (the spread reaches it), though the frustum does not hold it.
  CHECK(inside(Vec3{0.0f, -5.0f, 2.5f}));
  // Above the level, under the floor, or far out to the side past the spread: outside.
  CHECK(!inside(Vec3{0.0f, -1.0f, 10.0f}));
  CHECK(!inside(Vec3{0.0f, -6.5f, 10.0f}));
  CHECK(!inside(Vec3{-200.0f, -4.0f, 10.0f}));
  // Behind the eye, farther than the spread: outside.
  CHECK(!inside(Vec3{0.0f, -4.0f, -3.0f}));
  // The eye under the level, or a floor not below it: no volume.
  CHECK(!fit_water_refract_volume(view_proj, 1.0f, -6.0f, 2.0f, 500.0f, bounds, volume));
  CHECK(!fit_water_refract_volume(view_proj, -2.0f, -2.0f, 2.0f, 500.0f, bounds, volume));
  // The reach: ln 255 over the clearest channel's extinction.
  CHECK(water_refract_path_m(Vec3{0.5f, 0.1f, 0.2f}) == doctest::Approx(55.413).epsilon(1e-4));
}

TEST_CASE("water refract: the frame record carries the water's fields") {
  FrameStats stats;
  stats.water_reflect = true;
  stats.water_reflect_views = 1;
  stats.water_reflect_level_m = -1.5f;
  stats.water_refract = true;
  stats.water_refract_views = 1;
  stats.water_refract_floor_m = -6.25f;
  const scene::FrameRecord record = frame_record(stats, 0, 3, 0.1);
  std::string text;
  REQUIRE(write_json(schema::to_json(record), text, JsonWriteOptions{.pretty = false}));
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord back;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(back, json, ctx));
  REQUIRE(ctx.ok());
  CHECK(back.water_reflect);
  CHECK(back.water_reflect_views == 1u);
  CHECK(back.water_reflect_level_m == -1.5f);
  CHECK(back.water_refract);
  CHECK(back.water_refract_views == 1u);
  CHECK(back.water_refract_floor_m == -6.25f);
  CHECK(text.find("\"water_refract_floor_m\"") != std::string::npos);
}

namespace {

// The value `id` has in `spec`, or `none` where it is not set.
u32 spec_value(const gfx::Specialization& spec, u32 id, u32 none) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return none;
}

}  // namespace

TEST_CASE("water refract: the objects switch is on, and moves no pipeline while it is off") {
  struct Reset {
    ~Reset() { (void)tunables::apply_overrides("renderer.water.refract_objects=true"); }
  } reset;
  ScenePipelineFacts facts;
  facts.water = true;
  CHECK(water_refract_objects_tunable());  // the default (W369, 2026-12-20)
  REQUIRE(tunables::apply_overrides("renderer.water.refract_objects=false"));
  CHECK(!water_refract_objects_tunable());
  const ResolvePipelineChoice off = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(off.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  REQUIRE(tunables::apply_overrides("renderer.water.refract_objects=true"));
  const ResolvePipelineChoice on = resolve_pipeline_choice(facts, true, 0);
  CHECK(spec_value(on.specialization, gfx::k_spec_water_refract_objects, ~0u) == 1u);
  CHECK(on.specialization.count == off.specialization.count + 1u);
  CHECK(std::string(on.module) == std::string(off.module));  // one SPIR-V, folded by the driver
  // Untraced, or a scene with no water: no module that declares it, so no pipeline carries it.
  const ResolvePipelineChoice untraced = resolve_pipeline_choice(facts, false, 0);
  CHECK(spec_value(untraced.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  const ScenePipelineFacts dry;
  const ResolvePipelineChoice no_water = resolve_pipeline_choice(dry, true, 0);
  CHECK(spec_value(no_water.specialization, gfx::k_spec_water_refract_objects, ~0u) == ~0u);
  // The word with this switch beside six scene facts set away from their defaults, the diagnostic
  // word and the lamps' webs: nine, inside the room (eight before W369, where this case would stop
  // at the specialization's own check). The later switches (W373, R330, R380) are off here; the
  // fullest word, with them, is wet_reach_tests.cpp's.
  ScenePipelineFacts full;
  full.water = true;
  full.foliage = false;
  full.light_cap = false;
  full.specular = false;
  full.reflect = true;
  full.transmit = true;
  full.projection = false;
  const ResolvePipelineChoice most =
      resolve_pipeline_choice(full, true, gfx::k_resolve_diagnose_webs);
  CHECK(most.specialization.count == 9u);
  CHECK(most.specialization.count <= gfx::k_max_specialization);
}

// W369: the block's word for the scene's ground. Zeros say no ground, so a block a host never
// filled tells no mesh; mesh 0 is a mesh like any other and is told as 1; the word is the row's
// last, where the water modules' declaration of the block ends (visibility_resolve.slang).
TEST_CASE("water refract: the block names the scene's ground by its mesh plus one") {
  CHECK(gfx::water_ground_word(0xffffffffu) == 0u);
  CHECK(gfx::water_ground_word(0u) == 1u);
  CHECK(gfx::water_ground_word(7u) == 8u);
  const gfx::ResolveParams block{};
  CHECK(block.water_ground_mesh == 0u);
  const auto* base = reinterpret_cast<const u8*>(&block);
  const auto* word = reinterpret_cast<const u8*>(&block.water_ground_mesh);
  const usize at = static_cast<usize>(word - base);
  CHECK(at + sizeof(u32) == sizeof(gfx::ResolveParams));
}

// W370 (water_eye.h): the host's answer at the eye, from the query's and the eye's height. In
// where wet and under the level by more than the band, out where dry or over it by more, and
// between the last frame's answer, so a view at the waterline does not flicker.
TEST_CASE("water eye: in under the band, out over it, the last answer between") {
  const f64 level = -2.0;
  const f64 band = k_eye_water_band_m;
  const EyeWater dry{};
  const EyeWater under = eye_water_next(dry, true, level, false, level - 0.7);
  CHECK(under.in_water);
  CHECK(!under.open);
  CHECK(under.level == level);
  CHECK(!eye_water_next(dry, false, level, false, level - 0.7).in_water);  // dry column: out
  CHECK(!eye_water_next(under, true, level, false, level + band + 0.01).in_water);
  // Inside the band either side of the level: the last frame's answer, in or out.
  CHECK(eye_water_next(under, true, level, false, level + 0.5 * band).in_water);
  CHECK(eye_water_next(under, true, level, false, level - 0.5 * band).in_water);
  CHECK(!eye_water_next(dry, true, level, false, level - 0.5 * band).in_water);
  CHECK(eye_water_next(dry, true, level, true, level - 1.0).open);  // the open sea says so
  // As the resolve reads it: dry writes the block's zeros; in, the flag and the depth over the eye.
  gfx::ResolveParams block;
  eye_water_resolve(dry, level - 0.7, block);
  CHECK(block.eye_water_flags == 0u);
  eye_water_resolve(under, level - 0.7, block);
  CHECK(block.eye_water_flags == gfx::k_eye_water_in);
  CHECK(std::fabs(block.eye_water_depth_m - 0.7f) < 1e-5f);
}

#if ENGINE_WATER_TESTS_DUNES

namespace {

std::string base64(const std::vector<u8>& bytes) {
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
std::string box_gltf(f32 hx, f32 h, f32 hz, const char* color, const Vec3* vertex_color = nullptr) {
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
std::string pool_scene(const char* instances, bool flat, const char* water_extra = "",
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
std::string live_scene(const char* instances) {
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
constexpr u32 k_live_nx = 64;
constexpr u32 k_live_nz = 48;

bool gpu_here() {
  gfx::Device probe;
  std::string why;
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
  bool linear = false;  // capture the linear radiance (`DisplayEncoding::Linear`)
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

void shoot_scene(const gfx::Device& device, const ShotDesc& d, const SceneData& data,
                 const ResolvedSettings& resolved, u64 state, u64 bed, u32 shots, Shot* out);

// Writes the shot's meshes and scene under `tmp` and loads them, with no device.
void load_shot(const test::TempDir& tmp, const ShotDesc& d, SceneData& data) {
  REQUIRE(tunables::apply_overrides(d.vertex_color ? "renderer.material.vertex_color=true"
                                                   : "renderer.material.vertex_color=false"));
  {
    std::ofstream file(tmp.file("log.gltf"), std::ios::binary);
    file << box_gltf(d.log_hx, d.log_h, d.log_hz, d.log_color, d.log_vertex_color);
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

// Draws `desc.scene` `shots` times, each after a frame that fills the one-frame-late counts.
void shoot(const gfx::Device& device, const test::TempDir& tmp, const ShotDesc& d, u32 shots,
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

// The renderer's half of `shoot`, in a scope of its own so the scene and the renderer are gone
// before a live body's buffers are (`state` and `bed` 0 where the scene has none).
void shoot_scene(const gfx::Device& device, const ShotDesc& d, const SceneData& data,
                 const ResolvedSettings& resolved, u64 state, u64 bed, u32 shots, Shot* out) {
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
  }
}

bool is_water(const CapturedFrame& f, u32 p, u32 water_instance) {
  return f.ids[p * k_id_words] == water_instance;
}

// Water pixels whose colour moved from `a` to `b` towards the log's yellow: red and green each up
// by at least three codes more than blue.
u32 yellower(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  u32 n = 0;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (!is_water(a, p, water_instance)) continue;
    const i32 dr = i32{b.color[p * 4]} - i32{a.color[p * 4]};
    const i32 dg = i32{b.color[p * 4 + 1]} - i32{a.color[p * 4 + 1]};
    const i32 db = i32{b.color[p * 4 + 2]} - i32{a.color[p * 4 + 2]};
    if (dr - db >= 3 && dg - db >= 3) ++n;
  }
  return n;
}

struct Changes {
  u32 changed = 0;
  u32 off_water = 0;
};

Changes changes(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  Changes c;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (std::memcmp(&a.color[p * 4], &b.color[p * 4], 3) == 0) continue;
    ++c.changed;
    if (!is_water(a, p, water_instance)) ++c.off_water;
  }
  return c;
}

// W369: water pixels whose colour moved from `a` to `b` towards the post's red: red up by at least
// three codes more than green and than blue (the bound `yellower` takes for its two channels).
u32 redder(const CapturedFrame& a, const CapturedFrame& b, u32 water_instance) {
  u32 n = 0;
  for (u32 p = 0; p < a.width * a.height; ++p) {
    if (!is_water(a, p, water_instance)) continue;
    const i32 dr = i32{b.color[p * 4]} - i32{a.color[p * 4]};
    const i32 dg = i32{b.color[p * 4 + 1]} - i32{a.color[p * 4 + 1]};
    const i32 db = i32{b.color[p * 4 + 2]} - i32{a.color[p * 4 + 2]};
    if (dr - dg >= 3 && dr - db >= 3) ++n;
  }
  return n;
}

// W369: the pixels whose id names `instance`.
u32 pixels_of(const CapturedFrame& f, u32 instance) {
  u32 n = 0;
  for (u32 p = 0; p < f.width * f.height; ++p)
    n += f.ids[p * k_id_words] == instance ? 1u : 0u;
  return n;
}

}  // namespace

TEST_CASE("water refract: a pool over bare ground draws what it drew") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_bare");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene("", false);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-6.0, -0.5, -6.0};
  d.target = WorldPos{6.0, -5.0, 6.0};
  Shot off[1], on[1], objects[1];
  d.refract = false;
  shoot(device, tmp, d, 1, off);
  d.refract = true;
  shoot(device, tmp, d, 1, on);
  // W369: with the switch the ground is told by what it is, not by the margin: every ray that
  // meets the ground's mesh must still be rejected, or the ground is shaded as a hit here.
  d.objects = true;
  shoot(device, tmp, d, 1, objects);
  device.destroy();
  CHECK(off[0].frame.ids == objects[0].frame.ids);
  CHECK(off[0].frame.color == objects[0].frame.color);
  REQUIRE(off[0].water_instance != ~0u);
  u32 water = 0;
  for (u32 p = 0; p < off[0].frame.width * off[0].frame.height; ++p)
    water += is_water(off[0].frame, p, off[0].water_instance) ? 1u : 0u;
  const Changes c = changes(off[0].frame, on[0].frame, off[0].water_instance);
  MESSAGE("bare pool: " << water << " water pixels, " << c.changed
                        << " changed by the refraction ray; casters " << off[0].stats.shadow_casters
                        << " -> " << on[0].stats.shadow_casters);
  CHECK(!off[0].stats.water_refract);
  CHECK(on[0].stats.water_refract);
  CHECK(water > 20000u);
  CHECK(off[0].frame.ids == on[0].frame.ids);
  CHECK(off[0].frame.color == on[0].frame.color);  // the ground stays the depth map's, to the bit
}

// W369, the ground told in every scene. The bare pool with no shore band (`wet_m` 0), no wind and
// no tide, so the scene writes no shore record, and no live grid: until the block named the
// scene's terrain mesh (`ResolveParams::water_ground_mesh`) the refraction found it only through
// those records, so with the switch on every ray that met the plain ground under this pool (whose
// material carries no ground bit: no `detail` block, no layers) took it for something standing in
// the water and shaded it as one. The premise is asserted first: no record of either kind, the
// traced refraction on in both shots, and the pool in the picture. Then the switch on draws the
// switch off's bytes: every ground hit rejected as the ground, as the bare pool above with its
// record. Taking the block's word out of `water_refract_is_ground` makes the colour check fail.
TEST_CASE("water refract: a pool with no shore record still has its ground told") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_unrecorded");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene("", false, R"(, "wet_m": 0)");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-6.0, -0.5, -6.0};
  d.target = WorldPos{6.0, -5.0, 6.0};
  Shot off[1], objects[1];
  shoot(device, tmp, d, 1, off);
  d.objects = true;
  shoot(device, tmp, d, 1, objects);
  device.destroy();
  REQUIRE(off[0].water_instance != ~0u);
  MESSAGE("the unrecorded pool: " << off[0].shores << " shore records, " << off[0].live
                                  << " live grids");
  REQUIRE(off[0].shores == 0u);
  REQUIRE(off[0].live == 0u);
  REQUIRE(objects[0].shores == 0u);
  REQUIRE(off[0].ground != 0u);  // the block names the terrain: a red below is its reader
  REQUIRE(off[0].stats.water_refract);
  REQUIRE(objects[0].stats.water_refract);
  u32 water = 0;
  for (u32 p = 0; p < off[0].frame.width * off[0].frame.height; ++p)
    water += is_water(off[0].frame, p, off[0].water_instance) ? 1u : 0u;
  const Changes c = changes(off[0].frame, objects[0].frame, off[0].water_instance);
  MESSAGE("the unrecorded pool: " << water << " water pixels, " << c.changed
                                  << " changed by the switch (" << c.off_water
                                  << " off the water)");
  REQUIRE(water > 20000u);
  CHECK(off[0].frame.ids == objects[0].frame.ids);
  CHECK(off[0].frame.color == objects[0].frame.color);
}

TEST_CASE("water refract: a log on the bed is seen through the surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_log");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The log on the bed in the pool's middle, 4 m down; the eye 1.5 m over the water at the
  // south-west, looking down at it.
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  Shot off[1], on[2];
  d.refract = false;
  shoot(device, tmp, d, 1, off);
  d.refract = true;
  shoot(device, tmp, d, 2, on);
  device.destroy();
  const Changes c = changes(off[0].frame, on[0].frame, off[0].water_instance);
  const u32 yellow = yellower(off[0].frame, on[0].frame, off[0].water_instance);
  MESSAGE("the log on the bed: the refraction ray changes " << c.changed << " pixels, " << yellow
                                                            << " of them towards its yellow");
  CHECK(off[0].frame.ids == on[0].frame.ids);     // shading: no surface moves
  CHECK(on[0].frame.color == on[1].frame.color);  // the same frame twice, the same bytes
  CHECK(c.off_water == 0u);                       // only the water's pixels change
  CHECK(yellow > 100u);
}

// W369, the margin. A stone 1.2 m square and 6 cm tall on the bed in the pool's middle, under 4 m
// of water, seen as the log above is. The view to it meets the surface about 3.3 m out from the
// eye (Snell at 1.33 over a 1.5 m drop and 7.07 m across), so the old margin there is 8 cm plus
// 0.5 % of 3.62 m, 9.8 cm: every hit on the stone, 6 cm at most over the bed, is within it and is
// taken for the ground, so today the stone is not seen at all — the switch off draws the bytes the
// ray off does. With the switch its top is seen: more than 100 water pixels move towards its
// yellow (the log above, a quarter of its top's area, moves more than 100), where off moves none.
TEST_CASE("water refract: a stone 6 cm tall on the bed is seen through the surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_stone");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.log_hx = 0.6f;
  d.log_h = 0.06f;
  d.log_hz = 0.6f;
  Shot no_ray[1], today[1], whole[1];
  d.refract = false;
  shoot(device, tmp, d, 1, no_ray);
  d.refract = true;
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  device.destroy();
  const u32 seen_today = yellower(no_ray[0].frame, today[0].frame, today[0].water_instance);
  const u32 seen = yellower(today[0].frame, whole[0].frame, today[0].water_instance);
  const Changes c = changes(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the stone on the bed: " << seen_today << " pixels towards its yellow today, " << seen
                                   << " with the switch; " << c.changed << " changed");
  CHECK(no_ray[0].frame.color == today[0].frame.color);  // off: the margin hides it, as before
  CHECK(today[0].frame.ids == whole[0].frame.ids);       // shading: no surface moves
  CHECK(c.off_water == 0u);
  CHECK(seen > 100u);
}

// R244, the hit under the water. A bed of slabs 3 m square and 0.3 m thick stands in for the pool's
// bed under 4 m of still water, seen as the log above is: one whose mesh carries a colour, one
// whose base colour is the product, and one with neither. The ray through the surface shades the
// first as the second, to the byte's rounding the renderer's own cases allow (the two base colours
// are about 1e-6 apart), and the third is another picture. Its floor is by arithmetic: the slab's
// top is seen through the surface 66 degrees from the vertical over 9 m^2 x 0.129 x 0.085 rad^2 a
// square metre, about 7,500 of the picture's pixels at 277 pixels a radian, and a quarter is asked.
TEST_CASE("vertex colour: a coloured bed under still water is the product's bed") {
  const test::TempDir tmp("water_refract_vertex_color");
  Restore restore;
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  // Bytes hold it exactly, so the product below is the file's to the float's rounding.
  const Vec3 tint{1.0f, 128.0f / 255.0f, 64.0f / 255.0f};
  char product[96];
  std::snprintf(product, sizeof(product), "0.8, %.9g, %.9g", 0.8 * 128.0 / 255.0,
                0.8 * 64.0 / 255.0);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-5.0, -0.5, -5.0};
  d.target = WorldPos{0.0, -5.8, 0.0};
  d.objects = true;  // the default
  d.vertex_color = true;
  d.log_hx = 1.5f;
  d.log_h = 0.3f;
  d.log_hz = 1.5f;
  d.log_color = "0.8, 0.8, 0.8";
  d.log_vertex_color = &tint;
  {
    SceneData data;  // no device: the load holds the slab's colours, and nothing for the rest
    load_shot(tmp, d, data);
    REQUIRE(data.vertex_colors.any());
    CHECK(data.vertex_colors.runs[0].vertex_count >= 24u);
    CHECK(data.vertex_colors.colors.size() == data.vertex_colors.runs[0].vertex_count);
  }
  if (!gpu_here()) return;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  Shot colored[1], baked[1], white[1];
  shoot(device, tmp, d, 1, colored);
  d.log_vertex_color = nullptr;
  shoot(device, tmp, d, 1, white);
  d.log_color = product;
  shoot(device, tmp, d, 1, baked);
  device.destroy();
  REQUIRE(colored[0].stats.water_refract);
  REQUIRE(colored[0].water_instance != ~0u);
  CHECK(colored[0].frame.ids == baked[0].frame.ids);
  CHECK(colored[0].frame.ids == white[0].frame.ids);
  const auto apart = [](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
    i32 most = 0;
    for (u32 c = 0; c < 3; ++c) {
      const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
      most = std::max(most, step < 0 ? -step : step);
    }
    return most;
  };
  u32 seen = 0;  // water pixels the slab's colour is plain in
  i32 worst = 0;
  for (u32 p = 0; p < d.width * d.height; ++p) {
    if (!is_water(colored[0].frame, p, colored[0].water_instance)) continue;
    if (apart(baked[0].frame, white[0].frame, p) >= 8) ++seen;
    worst = std::max(worst, apart(colored[0].frame, baked[0].frame, p));
  }
  MESSAGE("the coloured bed: " << seen << " water pixels show its colour, worst " << worst
                               << " of 255 from the product's");
  REQUIRE(seen > 1900u);
  CHECK(worst <= 1);
}

// W408, a wet surface under water (`wet_surface_under_water`; materials.md, "A wet surface"). The
// slab above in grey brick, in a scene whose rain has filled its pores, seen through the pool's
// surface and by an eye in the pool: both draw it as a dry slab of the colour the double mirror
// gives, darkened by its pores with the film's top taken back out, and as rough as it was. The
// third slab is the grey one dry: 0.4 becomes 0.278, so a lit pixel falls by 15 % of its code (the
// 1 / 2.2 power of 0.695), and 4 codes are asked. Through the surface the slab's top is about 7,500
// pixels (above); from the eye 5.8 m off, 59 degrees from its vertical, 9 m^2 x 0.51 / 34 m^2 is
// 0.136 sr, about 10,400. A quarter of the fewer is asked of each.
// Red with `wet_ground_untop` taken out of `wet_surface_under_water` (both views); the eye's alone
// with the resolve's `if (eye_wet)` line taken out, which leaves the film's top and its gloss on.
TEST_CASE("wet surface: a wet slab under still water keeps its darkening and has no film") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_wet");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  namespace wet_ref = gfx::wet_surface_reference;
  constexpr f64 k_grey[3] = {0.4, 0.4, 0.4};
  constexpr f32 k_brick = 0.326f;
  const wet_ref::Wet seen_as = wet_ref::under_water(
      wet_ref::term(k_grey, 1.0, 0.0, 1.0, static_cast<f64>(k_brick)), 1.0);  // box_gltf: rough 1
  char twin_color[96];
  std::snprintf(twin_color, sizeof(twin_color), "%.9g, %.9g, %.9g", seen_as.albedo[0],
                seen_as.albedo[1], seen_as.albedo[2]);
  for (const bool in_water : {false, true}) {
    CAPTURE(in_water);
    ShotDesc d;
    d.scene = scene.c_str();
    d.eye = in_water ? WorldPos{0.0, -2.7, -5.0} : WorldPos{-5.0, -0.5, -5.0};
    d.target = in_water ? WorldPos{0.0, -5.7, 0.0} : WorldPos{0.0, -5.8, 0.0};
    d.objects = true;  // the default
    d.underwater = in_water;
    d.name_body = in_water;
    d.eye_water.in_water = in_water;
    d.eye_water.level = -2.0;
    d.log_hx = 1.5f;
    d.log_h = 0.3f;
    d.log_hz = 1.5f;
    d.log_color = "0.4, 0.4, 0.4";
    Shot dry[1], wet[1], twin[1];
    shoot(device, tmp, d, 1, dry);
    d.log_porosity = k_brick;
    d.surface_wetness = 1.0f;
    shoot(device, tmp, d, 1, wet);
    d.log_porosity = -1.0f;
    d.surface_wetness = 0.0f;
    d.log_color = twin_color;
    shoot(device, tmp, d, 1, twin);
    REQUIRE(wet[0].water_instance != ~0u);
    REQUIRE(wet[0].log_instance != ~0u);
    if (!in_water) REQUIRE(wet[0].stats.water_refract);
    CHECK(wet[0].frame.ids == dry[0].frame.ids);
    CHECK(wet[0].frame.ids == twin[0].frame.ids);
    // The slab's own pixels from the water, the pool's from over it.
    const u32 shown = in_water ? wet[0].log_instance : wet[0].water_instance;
    const auto apart = [](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
      i32 most = 0;
      for (u32 c = 0; c < 3; ++c) {
        const i32 step = i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]};
        most = std::max(most, step < 0 ? -step : step);
      }
      return most;
    };
    u32 darker = 0;
    i32 worst = 0;
    for (u32 p = 0; p < d.width * d.height; ++p) {
      if (wet[0].frame.ids[p * k_id_words] != shown) continue;
      if (apart(twin[0].frame, dry[0].frame, p) >= 4) ++darker;
      worst = std::max(worst, apart(wet[0].frame, twin[0].frame, p));
    }
    MESSAGE("a wet slab, the eye in the water " << in_water << ": " << darker
                                                << " pixels show the water in its pores, worst "
                                                << worst << " of 255 from its twin's");
    CHECK(darker > 1900u);
    CHECK(worst <= 1);
  }
  device.destroy();
}

// W369, the skip. A red post 0.6 m square and 3 m tall standing through the middle of a bowl only
// 8 cm deep there (the basin 2.08 m under a plain whose pool stands at -2 m), seen from 3 m over
// the water and 4 m off: the view comes down at 36.9 degrees and is refracted to 36.9 degrees from
// the vertical (sin 53.1 / 1.33 = 0.60), so its path to the ground is 0.08 / 0.80 = 0.10 m, under
// the old 0.15 m everywhere in the pool: today no water pixel asks a ray, and the switch off draws
// the bytes the ray off does. With the switch the post's submerged faces are seen under its
// waterline: a strip of surface 0.08 x tan 36.9 = 6 cm in front of each of the two faces seen,
// about 2 rows at this distance across about 26 columns each, so of the order of 100 water pixels
// turn towards its red; the bound is a fifth of that, where off turns none.
TEST_CASE("water refract: a post standing in shallow water is whole at its waterline") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_post");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const char* optics = R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])";
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true, optics, 2.08);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-2.83, 1.0, -2.83};
  d.target = WorldPos{0.0, -2.0, 0.0};
  d.log_color = "0.8, 0.1, 0.1";
  d.log_hx = 0.3f;
  d.log_h = 3.0f;
  d.log_hz = 0.3f;
  Shot no_ray[1], today[1], whole[1];
  d.refract = false;
  shoot(device, tmp, d, 1, no_ray);
  d.refract = true;
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  device.destroy();
  const u32 red = redder(today[0].frame, whole[0].frame, today[0].water_instance);
  const Changes c = changes(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the post in 8 cm of water: " << red << " water pixels towards its red with the switch, "
                                        << c.changed << " changed");
  CHECK(no_ray[0].frame.color == today[0].frame.color);  // off: no ray under 0.15 m, as before
  CHECK(today[0].frame.ids == whole[0].frame.ids);
  CHECK(c.off_water == 0u);
  CHECK(red > 20u);
}

// W369 on a live body, and W368's visibility held. A yellow plank 2 m by 1 m and 3 cm thick on the
// flat bed under a live body's 10 cm of state water, seen from 1.6 m up and 5 m off: the view's
// path to the ground is under 0.15 m (0.10 / cos of the refracted angle, at most 0.13 m), so today
// no ray is asked and the plank is not seen, and the baked rule and the live one are one rule
// with the switch: more than 200 water pixels move towards its yellow (its top is of the order of
// 2,000 pixels here), where off moves none. Then a plank 15 cm thick, its top 5 cm over the state's
// surface: its own pixels over its top are its own on the mesh path, the vertex path and the ray
// path, each more than 1,000 and the three within 15 % of each other (silhouettes; the top is
// about 2,000 pixels and its outline about 300). That half passes today; it holds the visibility
// W368's log is about, so a change that draws the water over a thing above it goes red here.
TEST_CASE("water refract: what lies under a live body's shallow water is seen, what stands above "
          "it is its own") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_live");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::vector<f32> depths(u64{k_live_nx} * k_live_nz, 0.10f);
  const std::string scene = live_scene(R"({"mesh": 0, "translation": [0, 0, 0]})");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{-4.0, 1.6, -3.0};
  d.target = WorldPos{0.0, 0.0, 0.0};
  d.live_depths = &depths;
  d.log_hx = 1.0f;
  d.log_h = 0.03f;
  d.log_hz = 0.5f;
  Shot today[1], whole[1];
  shoot(device, tmp, d, 1, today);
  d.objects = true;
  shoot(device, tmp, d, 1, whole);
  const u32 seen = yellower(today[0].frame, whole[0].frame, today[0].water_instance);
  MESSAGE("the plank under 10 cm of live water: " << seen << " water pixels towards its yellow");
  CHECK(today[0].frame.ids == whole[0].frame.ids);
  CHECK(seen > 200u);

  // The plank above the surface, on the three paths (the switch off: it is not what this holds).
  d.objects = false;
  d.log_h = 0.15f;
  d.set_raster = true;
  const RasterMode paths[3] = {RasterMode::Hardware, RasterMode::Vertex, RasterMode::RayTrace};
  u32 own[3] = {0, 0, 0};
  for (u32 k = 0; k < 3; ++k) {
    d.raster = paths[k];
    Shot above[1];
    shoot(device, tmp, d, 1, above);
    REQUIRE(above[0].log_instance != ~0u);
    own[k] = pixels_of(above[0].frame, above[0].log_instance);
  }
  device.destroy();
  MESSAGE("the plank above the surface, its own pixels: mesh " << own[0] << ", vertex " << own[1]
                                                               << ", ray " << own[2]);
  for (u32 k = 0; k < 3; ++k) {
    CHECK(own[k] > 1000u);
    const bool close = own[k] * 100u <= own[0] * 115u && own[0] * 100u <= own[k] * 115u;
    CHECK(close);
  }
}

// W370, the stray lower surface (docs/experiments/underwater-view-grounding.md, "The mend, and the
// case that holds it gone"). A pond filling a basin 8 m deep at -1.5 m, and an open sea at -3 m
// laid over dry ground off in a corner; the eye 0.7 m under the pond, looking down across its
// floor. The open sea's plane is drawn wherever a pixel's ray meets its level before the pixel's
// surface and the eye is above that level, so the pond's floor below -3 m was drawn as the sea, a
// surface with a shore of its own lower than the eye. With the host's answer that the eye is in
// the pond's water the frame is the frame with the sea's test taken out (R319's measurement bit),
// to the byte: no pixel is the sea's. Without the answer the two differ on the floor.
TEST_CASE("water eye: an eye in a closed body's water sees no open sea's plane") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_sea");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = R"({
  "format": "engine.scene.v1",
  "name": "w370-under",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 8}]},
  "water": [
    {"name": "pond", "level_m": -1.5, "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
     "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5, "wet_m": 1.0,
     "foam_m": 0},
    {"name": "sea", "level_m": -3.0, "open": true,
     "shape": {"polygon": [[20, 0, 20], [28, 0, 20], [28, 0, 28], [20, 0, 28]]}}
  ]
})";
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{4.0, -2.2, 0.0};
  d.target = WorldPos{-6.0, -6.5, 0.0};
  Shot today[1], in_water[1], no_sea[1];
  shoot(device, tmp, d, 1, today);  // no answer from the host: the eye taken for dry
  d.eye_water.in_water = true;
  d.eye_water.level = -1.5;
  shoot(device, tmp, d, 1, in_water);
  d.eye_water = EyeWater{};
  d.diagnose = gfx::k_resolve_diagnose_open_sea;
  shoot(device, tmp, d, 1, no_sea);
  // From over the pond the pond's own surface is each floor pixel's surface, so the sea's test
  // never reached it: the same pair the same bytes, with the mend as without it.
  Shot above[1], above_no_sea[1];
  d.eye = WorldPos{4.0, 1.5, 0.0};
  d.target = WorldPos{-6.0, -5.0, 0.0};
  shoot(device, tmp, d, 1, above_no_sea);
  d.diagnose = 0;
  shoot(device, tmp, d, 1, above);
  device.destroy();
  CHECK(above[0].frame.color == above_no_sea[0].frame.color);
  const Changes sea = changes(no_sea[0].frame, today[0].frame, ~0u);
  const Changes mended = changes(no_sea[0].frame, in_water[0].frame, ~0u);
  MESSAGE("under the pond: the sea's plane drawn on " << sea.changed << " pixels without the eye's "
                                                      << "answer, " << mended.changed
                                                      << " with it");
  CHECK(today[0].frame.ids == no_sea[0].frame.ids);  // the plane is shading: no surface moves
  CHECK(sea.changed > 1000u);  // the floor below -3 m, drawn as the sea before the mend
  CHECK(in_water[0].frame.color == no_sea[0].frame.color);
}

// W370, the medium's switch. Off, naming the eye's body moves nothing: under the pool the frame is
// the frame whose host says the eye is dry. On, an eye over the pool, which the host answers dry,
// draws the frame the switch off draws, and an eye under it another picture.
TEST_CASE("water eye: the medium's switch moves the eye under the water and nothing else") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_switch");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{0.0, -2.7, -5.0};
  d.target = WorldPos{0.0, -5.0, 0.0};
  Shot dry[1], named[1], through[1], over_off[1], over_on[1];
  shoot(device, tmp, d, 1, dry);
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  shoot(device, tmp, d, 1, named);
  d.underwater = true;
  shoot(device, tmp, d, 1, through);
  d.eye_water = EyeWater{};
  d.name_body = false;
  d.eye = WorldPos{0.0, 1.0, -8.0};
  shoot(device, tmp, d, 1, over_on);
  d.underwater = false;
  shoot(device, tmp, d, 1, over_off);
  device.destroy();
  CHECK(named[0].frame.color == dry[0].frame.color);
  CHECK(over_on[0].frame.color == over_off[0].frame.color);
  const Changes moved = changes(named[0].frame, through[0].frame, ~0u);
  MESSAGE("under the pool the medium moves " << moved.changed << " pixels of "
                                             << through[0].frame.width * through[0].frame.height);
  CHECK(through[0].frame.ids == named[0].frame.ids);  // shading: no surface moves
  CHECK(moved.changed > through[0].frame.width * through[0].frame.height / 2u);
}

namespace {

// **How near the reference a pixel of a level water's surface from below is**, derived and not
// tuned (W370). The target is a half: ten bits of mantissa, and a store may take either neighbour,
// so one value is within 2^-10 of what the shader wrote (`k_eye_half`) and a ratio of two within
// twice that. What the shader wrote differs from the reference at the pixel's own ray by
// (`k_eye_drawn`, the sum rounded up):
//   - the ray, whose floats are out by 5e-6 radian at most, over the window's slope: half a degree
//     inside the edge the share, 0.474, changes by 43 of itself a radian (cos of the air side by
//     7.15 a radian of the ray, the share by 2.89 of that), so 2.2e-4. Nearer the edge the slope
//     has no bound, which is why no pixel is compared there. Outside, the path's own slope
//     (sigma t tan, 5 a radian at 78 degrees) is far less;
//   - the surface's height: none where the pixel is empty and the level's own point is taken, as
//     in this pool, whose windless clusters the cone test drops; half a step of the mesh's 16-bit
//     grid, 0.46 mm over 60 m, were they drawn: 2.1e-4 in red at the window's edge;
//   - the exponentials and their differences: 2e-5.
// A pixel is compared at its centre, so its size is no term.
constexpr f64 k_eye_half = 1.0 / 1024.0;
constexpr f64 k_eye_drawn = 5e-4;
constexpr f64 k_eye_inside = 0.5 * brdf_ref::k_pi / 180.0;  // from the edge, inside
constexpr f64 k_eye_outside = 1e-5;                         // and outside: twice the ray's error

// How far the ray of pixel (x, y) rises a metre, its cosine to the vertical: the eye 45 degrees up
// along +x, `ShotDesc`'s 60 degrees from the frame's top to its bottom.
f64 eye_ray_rise(u32 width, u32 height, u32 x, u32 y) {
  const f64 half = std::tan(brdf_ref::k_pi / 6.0);
  const f64 nx = (static_cast<f64>(x) + 0.5) / static_cast<f64>(width) * 2.0 - 1.0;
  const f64 ny = 1.0 - (static_cast<f64>(y) + 0.5) / static_cast<f64>(height) * 2.0;
  const f64 aspect = static_cast<f64>(width) / static_cast<f64>(height);
  const water_ref::Dvec3 forward = brdf_ref::normalize({1.0, 1.0, 0.0});
  const water_ref::Dvec3 right = brdf_ref::normalize(brdf_ref::cross(forward, {0.0, 1.0, 0.0}));
  const water_ref::Dvec3 up = brdf_ref::cross(right, forward);
  return brdf_ref::normalize(forward + right * (nx * half * aspect) + up * (ny * half)).y;
}

}  // namespace

// W370, **Snell's window**. Under a level pool that absorbs and scatters nothing back, with no sky
// in the scene (its stand-in is one colour), a ray up to the surface is that colour times 1 - R,
// dimmed over its path: nothing past the critical angle, 48.75 degrees, where the water's own light
// is all there is and this water has none. Every pixel's light over the brightest one's, against
// the double-precision reference at the pixel's own ray: a ratio of two halves, so within
// 2 * 2^-10 + 5e-4 = 2.5e-3 (above) up to half a degree inside the edge, and nothing at all outside
// it, where every term is a product with the water's scattering, 0. On the three primary paths. No
// pixel is brighter than the sky it shows: the ratio is the reference's and the window's share is
// at most 1 - F0.
TEST_CASE("water eye: the sky is seen inside the critical angle and nothing past it") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_window");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene("", true, R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])");
  const f64 depth = 0.7;
  ShotDesc d;
  d.scene = scene.c_str();
  d.linear = true;
  d.eye = WorldPos{0.0, -2.0 - depth, 0.0};
  d.target = WorldPos{10.0, -2.0 - depth + 10.0, 0.0};  // 45 degrees up: 15 to 75 up the middle
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  d.underwater = true;
  d.set_raster = true;
  const RasterMode paths[3] = {RasterMode::Hardware, RasterMode::Vertex, RasterMode::RayTrace};
  Shot shots[3];
  for (u32 k = 0; k < 3; ++k) {
    d.raster = paths[k];
    shoot(device, tmp, d, 1, &shots[k]);
  }
  device.destroy();
  const f64 sigma[3] = {0.3, 0.1, 0.05};
  const f64 critical = std::asin(1.0 / water_ref::k_ior);
  constexpr f64 k_bound = 2.0 * k_eye_half + k_eye_drawn;
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    const CapturedFrame& f = shots[k].frame;
    REQUIRE(!f.light.empty());
    // Each pixel's angle off the vertical and the reference's share of the sky in each channel.
    struct Seen {
      f64 angle = 0.0;
      f64 share[3] = {0.0, 0.0, 0.0};
    };
    std::vector<Seen> seen(u64{f.width} * f.height);
    u32 best = 0;
    for (u32 y = 0; y < f.height; ++y) {
      for (u32 x = 0; x < f.width; ++x) {
        const f64 rise = eye_ray_rise(f.width, f.height, x, y);
        Seen& s = seen[u64{y} * f.width + x];
        s.angle = std::acos(rise);
        const f64 window = water_ref::eye_window(rise);
        for (u32 c = 0; c < 3; ++c)
          s.share[c] = window * std::exp(-sigma[c] * depth / rise);
        if (s.share[1] > seen[best].share[1]) best = y * f.width + x;
      }
    }
    f64 sky[3] = {0.0, 0.0, 0.0};  // what the brightest pixel says the sky is
    for (u32 c = 0; c < 3; ++c) {
      sky[c] = static_cast<f64>(f.light[u64{best} * 3 + c]) / seen[best].share[c];
      REQUIRE(sky[c] > 0.0);
    }
    u32 inside = 0, outside = 0, wrong = 0, lit = 0, worst_at = 0;
    f64 worst = 0.0;
    for (u32 p = 0; p < f.width * f.height; ++p) {
      const Seen& s = seen[p];
      if (s.angle < critical - k_eye_inside) {
        ++inside;
        bool off = false;
        for (u32 c = 0; c < 3; ++c) {
          const f64 got = static_cast<f64>(f.light[u64{p} * 3 + c]) / sky[c];
          const f64 miss = std::fabs(got / s.share[c] - 1.0);
          if (miss > worst) {
            worst = miss;
            worst_at = p;
          }
          off = off || !(miss <= k_bound);
        }
        wrong += off ? 1u : 0u;
      } else if (s.angle > critical + k_eye_outside) {
        ++outside;
        bool any = false;
        for (u32 c = 0; c < 3; ++c)
          any = any || f.light[u64{p} * 3 + c] > 0.0f;
        lit += any ? 1u : 0u;
      }
    }
    MESSAGE("path " << k << ": " << inside << " pixels inside the window, at most " << worst
                    << " off the reference (pixel " << worst_at % f.width << ", "
                    << worst_at / f.width << "), " << wrong << " past " << k_bound << "; "
                    << outside << " outside it, " << lit << " lit");
    CHECK(inside > 20000u);
    CHECK(outside > 20000u);
    CHECK(wrong == 0u);
    CHECK(lit == 0u);
  }
}

// W370, **the water's own light**, which outside the window is all an eye sees: the window's pool
// and its eye with water that scatters, every pixel's radiance (no ratio, no scale taken from the
// picture) against the reference's composition (`eye_ceiling`), sky by 1 - R, the glow along the
// mirrored ray by R, and the eye's path over both with what that path scatters in. Outside the
// window the sky has no part, so the pixel is the glow and the path's light alone: by the
// reference, a depth or a sign wrong in either, or either left out, moves red at 78 degrees by 3
// to 68 hundredths of itself, against a bound of one half and what the shader draws,
// 2^-10 + 5e-4 = 1.5e-3 (above). Then the low tier, which fogs to the body's `deep` in place of
// scattering, against its own (`eye_ceiling_low`). The light is the scene's stand-in: a sun of 1 at
// the default direction, and the ambient of a level surface under the one-colour sky, 0.35 of it.
TEST_CASE("water eye: outside the window the surface shows the water's own light") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_glow");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene(
      "", true,
      R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0.03, 0.035, 0.045],
             "deep": [0.02, 0.1, 0.12], "depth_fade_m": 4)");
  const f64 depth = 0.7;
  ShotDesc d;
  d.scene = scene.c_str();
  d.linear = true;
  d.eye = WorldPos{0.0, -2.0 - depth, 0.0};
  d.target = WorldPos{10.0, -2.0 - depth + 10.0, 0.0};
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  d.underwater = true;
  d.set_raster = true;
  Shot shots[2];  // the volume tier's, the low tier's
  shoot(device, tmp, d, 1, &shots[0]);
  d.low = true;
  shoot(device, tmp, d, 1, &shots[1]);
  device.destroy();
  water_ref::Optics o;
  o.extinction = {0.33, 0.135, 0.095};
  o.scattering = {0.03, 0.035, 0.045};
  const water_ref::Dvec3 deep{0.02, 0.1, 0.12};
  const water_ref::Dvec3 sun_dir =
      brdf_ref::dvec3(sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg));
  const water_ref::Dvec3 sun{1.0, 1.0, 1.0};
  const water_ref::Dvec3 sky = brdf_ref::dvec3(k_sky);
  const water_ref::Dvec3 ambient = brdf_ref::sky_radiance(sky);
  const f64 critical = std::asin(1.0 / water_ref::k_ior);
  constexpr f64 k_bound = k_eye_half + k_eye_drawn;
  for (u32 tier = 0; tier < 2; ++tier) {
    CAPTURE(tier);
    const CapturedFrame& f = shots[tier].frame;
    REQUIRE(!f.light.empty());
    u32 inside = 0, outside = 0, wrong_in = 0, wrong_out = 0;
    f64 worst_in = 0.0, worst_out = 0.0;
    for (u32 y = 0; y < f.height; ++y) {
      for (u32 x = 0; x < f.width; ++x) {
        const f64 rise = eye_ray_rise(f.width, f.height, x, y);
        const f64 angle = std::acos(rise);
        const bool in = angle < critical - k_eye_inside;
        if (!in && !(angle > critical + k_eye_outside)) continue;
        const water_ref::Dvec3 v =
            tier == 0 ? water_ref::eye_ceiling(o, sun_dir, sun, ambient, sky, rise, depth)
                      : water_ref::eye_ceiling_low(deep, 4.0, sun_dir, sun, ambient, sky, rise,
                                                   depth);
        const f64 want[3] = {v.x, v.y, v.z};
        f64& worst = in ? worst_in : worst_out;
        bool off = false;
        for (u32 c = 0; c < 3; ++c) {
          const f64 got = static_cast<f64>(f.light[(u64{y} * f.width + x) * 3 + c]);
          const f64 miss = std::fabs(got / want[c] - 1.0);
          worst = miss > worst ? miss : worst;
          off = off || !(miss <= k_bound);  // a value that is no number is off too
        }
        (in ? inside : outside) += 1u;
        if (off) (in ? wrong_in : wrong_out) += 1u;
      }
    }
    MESSAGE(std::string(tier == 0 ? "the volume tier" : "the low tier")
            << ": " << outside << " pixels outside the window at most " << worst_out
            << " off the reference, " << wrong_out << " past " << k_bound << "; " << inside
            << " inside it at most " << worst_in << ", " << wrong_in << " past");
    CHECK(inside > 20000u);
    CHECK(outside > 20000u);
    CHECK(wrong_out == 0u);
    CHECK(wrong_in == 0u);
  }
}

// W370, **a thing in the water with the eye**: the log's top 3 m under the level, the eye 1 m under
// it straight above, so 2 m of water between them. As the case of the sun under the water below,
// with and without a plate over the water where the refracted beam to the log enters it: the
// difference is the sun's share, and its channels' ratios are Beer-Lambert's over the beam's path
// down, d / cos l, and the eye's to it, 2 m, and nothing of the air between.
//
// The tolerance is the halves', from the values themselves: a channel's sum over the block is
// within 2^-10 of itself in each picture, so its difference, lit less dark, within
// 2^-10 (lit + dark) / (lit - dark) of itself, and a ratio of two channels within the two's sum.
// Beside it 5e-5: the block's corner, 2.5 pixels off the axis each way, looks through 0.16 mm more
// water, 3.3e-5 in the ratio of two channels 0.2 a metre apart; and the exponentials' floats.
TEST_CASE("water eye: what stands in the water is dimmed over the light's path and the eye's") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_path");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const f64 level = -2.0;
  const f64 top = level - 3.0;
  const Vec3 sun = sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg);
  const water_ref::Dvec3 sun_dir{static_cast<f64>(sun.x), static_cast<f64>(sun.y),
                                 static_cast<f64>(sun.z)};
  f64 cos_l = 1.0;
  const water_ref::Dvec3 l = water_ref::sun_under(sun_dir, cos_l);
  const f64 run = 3.0 / cos_l;
  const f64 px = l.x * run + sun_dir.x * (8.0 / sun_dir.y);
  const f64 pz = l.z * run + sun_dir.z * (8.0 / sun_dir.y);
  char log_only[256];
  std::snprintf(log_only, sizeof(log_only), R"({"mesh": 0, "translation": [0, %.3f, 0]})",
                top - 0.3);
  char with_plate[512];
  std::snprintf(
      with_plate, sizeof(with_plate),
      R"({"mesh": 0, "translation": [0, %.3f, 0]}, {"mesh": 1, "translation": [%.3f, %.3f, %.3f]})",
      top - 0.3, px, level + 8.0, pz);
  const char* optics = R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])";
  const std::string bright = pool_scene(log_only, true, optics);
  const std::string shaded = pool_scene(with_plate, true, optics);
  ShotDesc d;
  d.linear = true;
  d.log_color = "0.6, 0.6, 0.6";
  d.eye = WorldPos{0.0, level - 1.0, 0.0};
  d.target = WorldPos{0.0, level - 10.0, 0.001};
  d.eye_water.in_water = true;
  d.eye_water.level = level;
  d.name_body = true;
  d.underwater = true;
  Shot lit[1], dark[1];
  d.scene = bright.c_str();
  shoot(device, tmp, d, 1, lit);
  d.scene = shaded.c_str();
  shoot(device, tmp, d, 1, dark);
  device.destroy();
  REQUIRE(!lit[0].frame.light.empty());
  const u32 w = lit[0].frame.width, h = lit[0].frame.height;
  f64 with_sun[3] = {0.0, 0.0, 0.0}, without[3] = {0.0, 0.0, 0.0};
  for (u32 y = h / 2 - 2; y <= h / 2 + 2; ++y) {
    for (u32 x = w / 2 - 2; x <= w / 2 + 2; ++x) {
      const u32 p = y * w + x;
      REQUIRE(lit[0].frame.ids[p * k_id_words] == lit[0].log_instance);
      for (u32 c = 0; c < 3; ++c) {
        with_sun[c] += static_cast<f64>(lit[0].frame.light[p * 3 + c]);
        without[c] += static_cast<f64>(dark[0].frame.light[p * 3 + c]);
      }
    }
  }
  f64 diff[3] = {0.0, 0.0, 0.0}, half[3] = {0.0, 0.0, 0.0};
  for (u32 c = 0; c < 3; ++c) {
    diff[c] = with_sun[c] - without[c];
    REQUIRE(diff[c] > 0.0);
    half[c] = k_eye_half * (with_sun[c] + without[c]) / diff[c];
  }
  const f64 bound_rg = half[0] + half[1] + 5e-5, bound_bg = half[2] + half[1] + 5e-5;
  const f64 path = 3.0 / cos_l + 2.0;
  const f64 want_rg = std::exp(-(0.3 - 0.1) * path), want_bg = std::exp(-(0.05 - 0.1) * path);
  const f64 got_rg = diff[0] / diff[1], got_bg = diff[2] / diff[1];
  MESSAGE("the sun's share at the log's top from 2 m over it: red/green "
          << got_rg << " (reference " << want_rg << ", within " << bound_rg << " of it), blue/green "
          << got_bg << " (reference " << want_bg << ", within " << bound_bg << ")");
  CHECK(std::fabs(got_rg / want_rg - 1.0) <= bound_rg);
  CHECK(std::fabs(got_bg / want_bg - 1.0) <= bound_bg);
}

TEST_CASE("water refract: the submerged volume puts what is under the frame in the water") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_volume");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The eye 2 m over the water, 7 m from the log in the pool's middle, looking level at a 60-degree
  // field of view: the frame's bottom edge meets the log's depth 9.7 m out and the log, 3.6 m under
  // the surface 7 m out, is wholly below it (its sphere 1.3 m from the bottom plane), while the
  // view refracted at the bottom rows lands on the bed 6.5 to 7.6 m out.
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", true,
                 R"(, "absorption": [0.12, 0.05, 0.04], "scattering": [0.01, 0.012, 0.015])");
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{0.0, 0.0, -7.0};
  d.target = WorldPos{0.0, 0.0, 10.0};
  d.light_volumes = false;  // the sun's sweep would build the log as a caster anyway
  Shot cut[1], submerged[1];
  d.volume = false;
  shoot(device, tmp, d, 1, cut);
  d.volume = true;
  shoot(device, tmp, d, 1, submerged);
  device.destroy();
  const Changes c = changes(cut[0].frame, submerged[0].frame, cut[0].water_instance);
  const u32 yellow = yellower(cut[0].frame, submerged[0].frame, cut[0].water_instance);
  MESSAGE("the log under the frame: the volume changes "
          << c.changed << " pixels, " << yellow << " towards its yellow; casters "
          << cut[0].stats.shadow_casters << " -> " << submerged[0].stats.shadow_casters
          << ", drawn " << cut[0].stats.visible_pairs() << " -> "
          << submerged[0].stats.visible_pairs());
  CHECK(cut[0].stats.water_refract_views == 0u);
  CHECK(submerged[0].stats.water_refract_views == 1u);
  CHECK(submerged[0].stats.water_refract_floor_m < -2.0f);
  CHECK(cut[0].frame.ids == submerged[0].frame.ids);
  CHECK(c.off_water == 0u);
  CHECK(yellow > 20u);
  CHECK(submerged[0].stats.shadow_casters > cut[0].stats.shadow_casters);
  CHECK(submerged[0].stats.visible_pairs() == cut[0].stats.visible_pairs());
}

TEST_CASE("water refract: the sun under the water is dimmed as the reference says") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_refract_sun");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // The log's top, 3 m under a flat, clear, unscattering surface, seen straight
  // down in linear light, with and without a plate high in the sun's direction shadowing where its
  // refracted beam leaves the surface. The difference is the sun's share alone, and its channels'
  // ratios are e^(-(sigma_c - sigma_g) (t + d / cos l)): the BSDF, the Fresnel terms, the sun's
  // strength and the exposure all cancel (the log's colour is in both captures and divided out by
  // the same ratio of the sky's light, which the plate does not touch).
  const f64 level = -2.0;
  const f64 top = level - 3.0;
  // The stand-in's sun (lighting.h), which a scene with no sky has at its own hour.
  const Vec3 sun = sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg);
  const water_ref::Dvec3 sun_dir{static_cast<f64>(sun.x), static_cast<f64>(sun.y),
                                 static_cast<f64>(sun.z)};
  f64 cos_l = 1.0;
  const water_ref::Dvec3 l = water_ref::sun_under(sun_dir, cos_l);
  // Where the beam to the log's top leaves the surface, and the plate 8 m up the sun from there.
  const f64 run = 3.0 / cos_l;
  const f64 ex = l.x * run, ez = l.z * run;
  const f64 px = ex + sun_dir.x * (8.0 / sun_dir.y), pz = ez + sun_dir.z * (8.0 / sun_dir.y);
  char log_only[256];
  std::snprintf(log_only, sizeof(log_only), R"({"mesh": 0, "translation": [0, %.3f, 0]})",
                top - 0.3);
  char with_plate[512];
  std::snprintf(
      with_plate, sizeof(with_plate),
      R"({"mesh": 0, "translation": [0, %.3f, 0]}, {"mesh": 1, "translation": [%.3f, %.3f, %.3f]})",
      top - 0.3, px, level + 8.0, pz);
  const char* optics = R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])";
  const std::string bright = pool_scene(log_only, true, optics);
  const std::string shaded = pool_scene(with_plate, true, optics);
  ShotDesc d;
  d.linear = true;
  d.log_color = "0.6, 0.6, 0.6";  // grey: the BSDF's two lobes the same in every channel
  d.eye = WorldPos{0.0, level + 3.0, 0.0};
  d.target = WorldPos{0.0, level - 10.0, 0.001};
  Shot lit[1], dark[1];
  d.scene = bright.c_str();
  shoot(device, tmp, d, 1, lit);
  d.scene = shaded.c_str();
  shoot(device, tmp, d, 1, dark);
  device.destroy();
  REQUIRE(!lit[0].frame.light.empty());
  // The middle 5 x 5 pixels: the log's top, seen through the water.
  const u32 w = lit[0].frame.width, h = lit[0].frame.height;
  f64 diff[3] = {0.0, 0.0, 0.0};
  for (u32 y = h / 2 - 2; y <= h / 2 + 2; ++y) {
    for (u32 x = w / 2 - 2; x <= w / 2 + 2; ++x) {
      const u32 p = y * w + x;
      REQUIRE(is_water(lit[0].frame, p, lit[0].water_instance));
      for (u32 c = 0; c < 3; ++c)
        diff[c] += static_cast<f64>(lit[0].frame.light[p * 3 + c]) -
                   static_cast<f64>(dark[0].frame.light[p * 3 + c]);
    }
  }
  REQUIRE(diff[1] > 0.0);
  // The eye's path to the top is the depth, straight down; the sun's beam has come d / cos l.
  const water_ref::Dvec3 extinction{0.3, 0.1, 0.05};
  const water_ref::Dvec3 beam =
      water_ref::submerged_sun(extinction, sun_dir, water_ref::Dvec3{1.0, 1.0, 1.0}, 3.0, cos_l);
  const water_ref::Dvec3 seen{beam.x * std::exp(-0.3 * 3.0), beam.y * std::exp(-0.1 * 3.0),
                              beam.z * std::exp(-0.05 * 3.0)};
  const f64 want_rg = seen.x / seen.y, want_bg = seen.z / seen.y;
  const f64 got_rg = diff[0] / diff[1];
  const f64 got_bg = diff[2] / diff[1];
  MESSAGE("the sun's share at the log's top, 3 m down: red/green "
          << got_rg << " (reference " << want_rg << "), blue/green " << got_bg << " (reference "
          << want_bg << ")");
  CHECK(got_rg == doctest::Approx(want_rg).epsilon(0.01));
  CHECK(got_bg == doctest::Approx(want_bg).epsilon(0.01));
}

#endif
