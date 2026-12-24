// The water's reflection through the frame's own depth, where nothing is traced (roadmap R462;
// docs/subsystems/water.md, "Reflections without rays"; `renderer.water.march_steps`, off). With no
// device: the switch moves the pipelines of a scene with water whose resolve traces nothing, and no
// other. On one with 64-bit buffer atomics, with the cascaded maps and no ray: a red box on a
// pool's far shore is in the water with the switch on, no pixel off the water moves, and a frame is
// the same bytes twice; and where the resolve traces, the switch changes no byte.
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/depth_march.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_march.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// The two tunables put back whatever a case does.
struct Switch {
  void set(const char* steps) const {
    REQUIRE(tunables::apply_overrides(std::string("renderer.water.march_steps=") + steps));
  }
  ~Switch() {
    (void)tunables::apply_overrides(
        "renderer.water.march_steps=0,renderer.water.march_thickness_m=0.1");
  }
};

// The value `spec` gives constant `id`, or all ones where it gives none.
u32 spec_value(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;
}

}  // namespace

TEST_CASE("water march: the switch is off and moves only the water that nothing traces") {
  const Switch held{};
  CHECK(water_march_word() == 0u);  // the default
  for (u32 bits = 0; bits < 16; ++bits) {
    CAPTURE(bits);
    ScenePipelineFacts facts;
    facts.water = (bits & 1u) != 0u;
    facts.terrain = (bits & 2u) != 0u;
    facts.stochastic = (bits & 4u) != 0u;
    const bool traced = (bits & 8u) != 0u;
    held.set("0");
    const ResolvePipelineChoice off = resolve_pipeline_choice(facts, traced, 0);
    CHECK(spec_value(off.specialization, gfx::k_spec_water_march) == ~0u);
    held.set("32");
    const ResolvePipelineChoice on = resolve_pipeline_choice(facts, traced, 0);
    const bool marches = facts.water && !traced;
    CHECK(spec_value(on.specialization, gfx::k_spec_water_march) ==
          (marches ? gfx::pack_water_march(32u, 0.1f) : ~0u));
    // Off, the module without the walk; on, the same module's `_march` twin and nothing else's.
    const std::string plain = std::string("visibility_resolve") + (traced ? "_rt" : "") +
                              (facts.water ? "_water" : "") + (facts.terrain ? "_terrain" : "") +
                              (facts.stochastic ? "_stochastic" : "");
    CHECK(std::string(off.module) == plain);
    CHECK(std::string(on.module) == plain + (marches ? "_march" : ""));
    // Nothing else of the choice moves: every other constant is at its value.
    CHECK(on.specialization.count == off.specialization.count + (marches ? 1u : 0u));
    for (u32 i = 0; i < off.specialization.count; ++i)
      CHECK(spec_value(on.specialization, off.specialization.ids[i]) ==
            off.specialization.values[i]);
    CHECK(on.specialization.count <= gfx::k_max_specialization);
  }
}

#if ENGINE_WATER_TESTS_DUNES

namespace {

std::string base64(const std::vector<u8>& bytes) {
  static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (usize i = 0; i < bytes.size(); i += 3) {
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

// reflect_scene_tests.cpp's box: closed, red, 2 m by 8 m tall by 2 m, on its base at the origin.
std::string box_gltf() {
  const f32 x0 = -1.0f, x1 = 1.0f, y0 = 0.0f, y1 = 8.0f, z0 = -1.0f, z1 = 1.0f;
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
  char text[4096];
  std::snprintf(text, sizeof(text), R"({
  "asset": {"version": "2.0"},
  "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
  "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [0.9, 0.05, 0.03, 1],
                 "metallicFactor": 0, "roughnessFactor": 0.8}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2,
                              "material": 0}]}],
  "buffers": [{"byteLength": %u, "uri": "data:application/octet-stream;base64,%s"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 288, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 576, "byteLength": 72}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3",
     "min": [-1, 0, -1], "max": [1, 8, 1]},
    {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 36, "type": "SCALAR"}]
})",
                static_cast<u32>(bin.size()), base64(bin).c_str());
  return text;
}

// reflect_scene_tests.cpp's pool, with its wet band: the filmed ground beside the water has a
// mirror of its own, which this stage leaves to the sky.
constexpr const char* k_pool = R"({
  "format": "engine.scene.v1",
  "name": "march-test",
  "meshes": [{"name": "box", "path": "box.gltf"}],
  "instances": [{"mesh": 0, "translation": [14, 0, 14], "ground": true}],
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 30, "depth": 6}]},
  "water": [{"name": "pool", "level_m": -2,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 60}},
             "wind_follow": false, "wave_amplitude_m": 0.01, "wave_length_m": 2.0}]
})";

struct Loaded {
  SceneData data;
  u32 water = ~0u;
};

void load(const test::TempDir& tmp, Loaded& out) {
  {
    std::ofstream file(tmp.file("box.gltf"), std::ios::binary);
    file << box_gltf();
  }
  const std::string path = tmp.file("pool.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_pool;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, out.data, error), error);
  for (u32 i = 0; i < out.data.instances.size(); ++i) {
    const u32 mesh = out.data.instances[i].mesh;
    if (mesh < out.data.mesh_info.size() && out.data.mesh_info[mesh].water.has_value())
      out.water = i;
  }
  REQUIRE(out.water != ~0u);
}

// The pool from its south-west shore across it at the box, `shots` captures of one renderer made
// with the switch at `steps`.
void shoot(const gfx::Device& device, const Loaded& loaded, ShadowMode shadows, const char* steps,
           u32 shots, std::vector<CapturedFrame>& out) {
  const Switch held{};
  held.set(steps);
  RenderSettings settings;
  settings.shadows = shadows;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &loaded.data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE(resolved.shadows == (shadows == ShadowMode::RayTraced));
  std::string error;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, loaded.data, resolved, &error), error);
  REQUIRE(scene.has_water());
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = WorldPos{-6.0, -0.5, -6.0};
  frame.camera.target = WorldPos{14.0, -3.3, 14.0};
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  CapturedFrame warm;  // fills what a frame learns of the one before
  REQUIRE_MESSAGE(renderer.capture(frame, channels, warm, &error), error);
  for (u32 s = 0; s < shots; ++s) {
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    out.push_back(std::move(shot));
  }
}

// A device the resolve can draw on, or false with why.
bool drawing_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE(std::string("no 64-bit buffer atomics here"));
    return false;
  }
  return true;
}

}  // namespace

TEST_CASE("water march: the far shore stands in the water with nothing traced") {
  const test::TempDir tmp("water_march_far");
  Loaded loaded;
  load(tmp, loaded);
  gfx::Device device;
  if (!drawing_device(device)) return;
  std::vector<CapturedFrame> off, on;
  shoot(device, loaded, ShadowMode::Cascaded, "0", 2, off);
  shoot(device, loaded, ShadowMode::Cascaded, "32", 2, on);
  device.destroy();
  REQUIRE(off[0].color.size() == on[0].color.size());
  REQUIRE(off[0].color.size() == usize{480} * 320u * 4u);
  // The control: a frame is itself twice, so any pixel apart below is the switch's.
  CHECK(off[0].color == off[1].color);
  CHECK(on[0].color == on[1].color);
  CHECK(off[0].ids == on[0].ids);
  u32 water = 0, changed = 0, off_water = 0, red = 0;
  for (u32 p = 0; p < 480u * 320u; ++p) {
    const bool is_water = off[0].ids[p * k_id_words] == loaded.water;
    water += is_water ? 1u : 0u;
    const u8* a = &off[0].color[p * 4];
    const u8* b = &on[0].color[p * 4];
    if (std::memcmp(a, b, 4) == 0) continue;
    ++changed;
    if (!is_water) ++off_water;
    const i32 dr = i32{b[0]} - i32{a[0]};
    const i32 dg = i32{b[1]} - i32{a[1]};
    const i32 db = i32{b[2]} - i32{a[2]};
    if (is_water && dr - std::max(dg, db) >= 4) ++red;
  }
  MESSAGE("the pool: " << water << " water pixels, " << changed << " changed, " << red
                       << " of them towards the box's red, " << off_water << " off the water");
  CHECK(water > 20000u);
  CHECK(red > 100u);
  CHECK(off_water == 0u);
}

TEST_CASE("water march: the switch changes no byte where the resolve traces") {
  const test::TempDir tmp("water_march_traced");
  Loaded loaded;
  load(tmp, loaded);
  gfx::Device device;
  if (!drawing_device(device)) return;
  if (!device.features().ray_query || !device.features().acceleration_structure) {
    MESSAGE(std::string("no ray queries here: nothing traces, and there is nothing to hold"));
    return;
  }
  std::vector<CapturedFrame> off, on;
  shoot(device, loaded, ShadowMode::RayTraced, "0", 1, off);
  shoot(device, loaded, ShadowMode::RayTraced, "32", 1, on);
  device.destroy();
  REQUIRE(!off[0].color.empty());
  CHECK(off[0].color == on[0].color);
  CHECK(off[0].ids == on[0].ids);
}

#endif  // ENGINE_WATER_TESTS_DUNES
