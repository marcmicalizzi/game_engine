// The water's reflection in a pass of its own is the resolve's own bytes (roadmap R380;
// docs/experiments/resolve-in-passes.md, "The water's reflection in a pass"; water.md, "The
// reflection in a pass of its own"). `renderer.water.reflect_pass` moves the rays a water pixel
// asks, and the shading of what they met, out of the resolve into a compute pass whose radiance the
// resolve reads: the same rays, the same shading, whole floats between. So every case here draws
// one scene by two renderers, the switch off and then on, and holds the picture's codes, its light
// and its ids to the byte. The off side is the truth: a pixel that differs is a fault of the pass
// to be found, never a tolerance to be set.
//
// **What a byte comparison needs beside it**: that the pass was made and drew (the renderer says
// so), and that the reflection is in the picture (the same renderer with the reflection off draws
// other water), or two pictures with no reflection would agree about nothing.
//
// **Two forms** (docs/ci/test-timeouts.md, "When the long form runs"). The suite runs the cases
// whose scenes are drawn by one pair of traced pipelines, the water module with neither the
// ground's layers nor a constant of its own beyond R380's. The cases that each make pipelines no
// other case draws (the layered ground, the shortcut's halves, the sun pass, the far field) run
// only with ENGINE_WATER_RESOLVE_LONG_CASES=1, through CTest so that its timeout ends them.
#include <core/containers/vector.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/test_profile.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

// Whether the long form runs, by the variable the shortcut's long form reads
// (resolve_class_water_tests.cpp).
bool long_cases() {
  bool on = false;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_WATER_RESOLVE_LONG_CASES") == 0 && v != nullptr)
    on = std::string(v) == "1";
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_WATER_RESOLVE_LONG_CASES");
  on = v != nullptr && std::string(v) == "1";
#endif
  return on;
}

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

// A closed grey cube from the origin to (1, 1, 1) of the given roughness, its buffer inline
// (reflect_ambient_scene_tests.cpp's): an instance of it is a box from its translation, as long as
// its scale.
std::string unit_cube_gltf(f32 roughness) {
  struct Face {
    f32 n[3];
    f32 p[4][3];
  };
  const Face faces[6] = {
      {{1, 0, 0}, {{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}},
      {{-1, 0, 0}, {{0, 0, 1}, {0, 1, 1}, {0, 1, 0}, {0, 0, 0}}},
      {{0, 1, 0}, {{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}},
      {{0, -1, 0}, {{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}}},
      {{0, 0, 1}, {{1, 0, 1}, {1, 1, 1}, {0, 1, 1}, {0, 0, 1}}},
      {{0, 0, -1}, {{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}},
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
  "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1],
                 "metallicFactor": 0, "roughnessFactor": %g}}],
  "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2,
                              "material": 0}]}],
  "buffers": [{"byteLength": %u, "uri": "data:application/octet-stream;base64,%s"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 288, "byteLength": 288},
                  {"buffer": 0, "byteOffset": 576, "byteLength": 72}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3",
     "min": [0, 0, 0], "max": [1, 1, 1]},
    {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 36, "type": "SCALAR"}]
})",
                static_cast<f64>(roughness), static_cast<u32>(bin.size()), base64(bin).c_str());
  return text;
}

// The shelter and the wall in the open of reflect_ambient_scene_tests.cpp, whose page and comments
// say why they stand where they stand: from the eye 2 m over the water at z = -10, looking level
// along +z, the water between z = 3.6 and z = 10.4 shows the walls 41 m out. `terrain` goes into
// the terrain's block, `sky` before it, `water` is the bodies' list.
std::string shelter(const char* sky, const char* terrain, const char* water) {
  return std::string(R"({
  "format": "engine.scene.v1",
  "name": "reflect-pass-test",
  "meshes": [{"name": "cube", "path": "cube.gltf"}],
  "instances": [
    {"mesh": 0, "name": "back", "translation": [-14, -0.5, 41], "scale": [14, 6.5, 1]},
    {"mesh": 0, "name": "open", "translation": [2, -0.5, 41], "scale": [12, 5.5, 1]},
    {"mesh": 0, "name": "roof", "translation": [-14.1, 5, 30.9], "scale": [14.2, 1.1, 11]},
    {"mesh": 0, "name": "left", "translation": [-14, -0.5, 31], "scale": [1, 6, 10.5]},
    {"mesh": 0, "name": "right", "translation": [-1, -0.5, 31], "scale": [1, 6, 10.5]}],
  )") + sky +
         R"("terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0, )" + terrain +
         R"("basins": [{"center": [0, 0], "radius": 30, "depth": 6}]},
  "water": [)" +
         water + "]\n}\n";
}

// A black mirror, with no band and no foam: a water pixel of the low tier is its Fresnel times what
// its one ray met.
constexpr const char* k_mirror = R"({"name": "pool", "level_m": -1,
  "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 60}},
  "shallow": [0, 0, 0], "deep": [0, 0, 0], "wind_follow": false,
  "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0})";

// **Both rays at every pixel.** At the volume tier a pixel whose top is not whole asks a second
// ray, the mirror of the film on its bed, and the top is the distance from the edge over `shore_m`.
// The pool ends 23.1 m from its middle, so at 30 m no pixel's top is whole and none is nothing:
// every one asks both, and the film's weighs a fifth or more. The ripples turn the top's ray and
// not the film's, so the two planes hold different words. The wet band is on: the filmed ground
// beside the water traces its own ray in the resolve, under the switch as without it.
constexpr const char* k_filmed = R"({"name": "pool", "level_m": -1,
  "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 60}}, "shore_m": 30,
  "wind_follow": false, "wave_amplitude_m": 0.01, "wave_length_m": 2, "wet_m": 0.3, "foam_m": 0})";

// **The open sea**, a body 3.5 m in radius whose water goes on as a plane wherever the ground is
// below its level: the rest of the basin, where the walls are reflected, is the plane's, whose
// pixels hold the ground's ids and not the body's. No wet band, so off the body nothing else can
// reflect.
constexpr const char* k_sea = R"({"name": "sea", "level_m": -1, "open": true,
  "shape": {"circle": {"center": [0, 0, -2], "radius_m": 3.5}},
  "wind_follow": false, "wave_amplitude_m": 0.01, "wave_length_m": 2, "wet_m": 0, "foam_m": 0})";

// The earth's sky in place of the stand-in's: a hit seen through the frame's aerial table and lit
// by the sky's harmonics, and the sky each ray that meets nothing leaves to the resolve.
constexpr const char* k_sky_block = R"("sky": {"latitude_deg": 31.1, "day_of_year": 100,
  "turbidity": 2.2, "ground_albedo": 0.38},
  )";

// One tinted layer, no image: the ground's layers are in the modules, the bed's and the hit's.
constexpr const char* k_layered =
    R"("materials": {"layers": [{"name": "red", "tint": [0.8, 0.15, 0.1]}]}, )";

constexpr u32 k_width = 480;
constexpr u32 k_height = 320;

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
  void set(const char* value) { REQUIRE(tunable->set_from_text(value)); }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

struct Loaded {
  SceneData data;
  u32 water = ~0u;  // the body's instance
};

// Loaded before a device is opened: the device holds the machine's GPU lock, and the load is the
// CPU's.
void load(const test::TempDir& tmp, const char* name, const std::string& text, Loaded& out,
          f32 roughness = 0.9f) {
  {
    std::ofstream file(tmp.file("cube.gltf"), std::ios::binary);
    file << unit_cube_gltf(roughness);
  }
  const std::string path = tmp.file(std::string(name) + ".json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  std::string error;
  SceneDesc desc;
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

// The device a traced case draws on, or false: no device here, or one that traces no ray (a real
// one, or the profile ENGINE_GFX_TEST_DEVICE names), where the switch makes nothing. What is held
// there is the last case's.
bool traced_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics || !device.features().ray_query ||
      !device.features().acceleration_structure) {
    MESSAGE("no 64-bit atomics or ray queries here: the water reflects the sky alone");
    return false;
  }
  return true;
}

// What a renderer's frames are drawn with, read every frame and so no pipeline of its own:
// `renderer.water.reflect`, `renderer.water.reflect_shadow` and
// `renderer.resolve.half_rate_sides`.
struct Look {
  const char* name;
  const char* reflect;
  const char* shadow;
  const char* sides;
};
// The first two of every list, by which the case knows the reflection is in the picture.
constexpr Look k_reflected = {"reflected", "1", "1", "0"};
constexpr Look k_unreflected = {"unreflected", "0", "1", "0"};
constexpr Look k_plain[] = {k_reflected, k_unreflected};
// The hit's sun ray at no pixel and at every one, and the diagnostic, whose colours say what each
// ray met; and the half pass's sides, whose blocks lie before the planes in the one buffer.
constexpr Look k_looks[] = {k_reflected,
                            k_unreflected,
                            {"no hit shadow", "1", "0", "0"},
                            {"a hit shadow at every pixel", "1", "2", "0"},
                            {"the diagnostic", "1", "3", "0"},
                            {"the sides at half rate", "1", "1", "0.3"}};
constexpr Look k_sided[] = {
    k_reflected, k_unreflected, {"the sides at half rate", "1", "1", "0.3"}};

struct Drawn {
  std::vector<CapturedFrame> pictures;  // one a look
  bool built = false;                   // the renderer's own answer to the switch
  u32 word = 0;                         // `resolve_diagnose()`
};

ResolvedSettings resolve(const gfx::Device& device, const SceneData& data, ShadowMode shadows,
                         WaterQuality quality) {
  RenderSettings settings;
  settings.shadows = shadows;
  settings.water_quality = quality;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  return resolved;
}

// Draws every look by a renderer and a GPU scene of its own, made with the switch as `pass`, after
// `warm` frames. **The switch is turned back before a frame is drawn**: it is read when the
// renderer is made and never again, so the pass and the resolve that reads it stay one thing.
void draw(const gfx::Device& device, const Loaded& loaded, const ResolvedSettings& resolved,
          bool pass, std::span<const Look> looks, u32 warm, Drawn& out) {
  std::string error;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, loaded.data, resolved, &error), error);
  REQUIRE(scene.has_water());
  ScopedTunable reflect("renderer.water.reflect", "1");
  ScopedTunable shadow("renderer.water.reflect_shadow", "1");
  ScopedTunable sides("renderer.resolve.half_rate_sides", "0");
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  {
    const ScopedTunable reflect_pass("renderer.water.reflect_pass", pass ? "true" : "false");
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  }
  out.built = renderer.water_reflect_pass_built();
  out.word = renderer.resolve_diagnose();
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 1.0, -10.0};
  frame.camera.target = WorldPos{0.0, 1.0, 41.0};
  frame.camera.fov_y = 30.0f * 3.14159265f / 180.0f;
  // Ten in the morning by the earth's sky, whose clock starts at midnight; the stand-in reads none.
  frame.sky_time_s = 36000.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  channels.light = true;
  u32 index = 0;
  for (u32 i = 0; i < warm; ++i) {
    frame.frame_index = index++;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
  }
  for (const Look& look : looks) {
    reflect.set(look.reflect);
    shadow.set(look.shadow);
    sides.set(look.sides);
    frame.frame_index = index++;
    CapturedFrame shot;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shot, &error), error);
    out.pictures.push_back(std::move(shot));
  }
  renderer.destroy();
  scene.destroy();
}

template <typename T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0;
}

// Two captures of one look, held to the byte. The pixels apart are counted and the first is named,
// for whoever reads a failure.
void hold(const CapturedFrame& off, const CapturedFrame& on, u32 water, const std::string& what) {
  const u32 pixels = off.width * off.height;
  REQUIRE(pixels == k_width * k_height);
  REQUIRE(off.color.size() == usize{pixels} * 4u);
  REQUIRE(off.light.size() == usize{pixels} * 3u);
  REQUIRE(off.ids.size() == usize{pixels} * k_id_words);
  REQUIRE(on.color.size() == off.color.size());
  u32 apart = 0;
  u32 on_water = 0;
  u32 first = 0;
  i32 worst = 0;
  for (u32 p = 0; p < pixels; ++p) {
    i32 most = 0;
    for (u32 c = 0; c < 4; ++c) {
      const i32 d = i32{off.color[p * 4 + c]} - i32{on.color[p * 4 + c]};
      most = std::max(most, d < 0 ? -d : d);
    }
    if (most == 0) continue;
    if (apart++ == 0) first = p;
    on_water += off.ids[p * k_id_words] == water ? 1u : 0u;
    worst = std::max(worst, most);
  }
  MESSAGE(what << ": " << apart << " of " << pixels << " pixels apart, " << on_water
               << " of them the body's, the largest by " << worst << " codes, the first at ("
               << first % k_width << ", " << first / k_width << ")");
  const bool color = same_bytes(off.color, on.color);
  const bool light = same_bytes(off.light, on.light);
  const bool ids = same_bytes(off.ids, on.ids);
  CHECK_MESSAGE(color, what);
  CHECK_MESSAGE(light, what);
  CHECK_MESSAGE(ids, what);
}

// How many pixels the reflection changes, of the body's own and of every other: the pictures of
// `k_reflected` and `k_unreflected`, the first two of every list.
struct Reflected {
  u32 body = 0;
  u32 elsewhere = 0;
};
Reflected reflected_pixels(const Drawn& drawn, u32 water) {
  Reflected out;
  REQUIRE(drawn.pictures.size() >= 2u);
  const CapturedFrame& with = drawn.pictures[0];
  const CapturedFrame& without = drawn.pictures[1];
  REQUIRE(with.color.size() == without.color.size());
  for (u32 p = 0; p < with.width * with.height; ++p) {
    if (std::memcmp(&with.color[p * 4], &without.color[p * 4], 4) == 0) continue;
    if (with.ids[p * k_id_words] == water) {
      ++out.body;
    } else {
      ++out.elsewhere;
    }
  }
  return out;
}

// Two frames before the first capture: the counts a frame sizes itself by are one frame late.
constexpr u32 k_warm = 2;

// The scene drawn with the switch off and then on, every look held, and what the reflection changes
// in the off side's.
Reflected compare(const gfx::Device& device, const Loaded& loaded, WaterQuality quality,
                  std::span<const Look> looks, const std::string& what) {
  const ResolvedSettings resolved = resolve(device, loaded.data, ShadowMode::RayTraced, quality);
  REQUIRE(resolved.shadows);
  Drawn off;
  draw(device, loaded, resolved, false, looks, k_warm, off);
  Drawn on;
  draw(device, loaded, resolved, true, looks, k_warm, on);
  CHECK_FALSE(off.built);
  CHECK(on.built);
  CHECK(on.word == off.word);  // the switch is a constant of its own and no bit of the word
  REQUIRE(on.pictures.size() == off.pictures.size());
  for (usize i = 0; i < looks.size(); ++i)
    hold(off.pictures[i], on.pictures[i], loaded.water, what + ", " + looks[i].name);
  const Reflected changed = reflected_pixels(off, loaded.water);
  MESSAGE(what << ": the reflection changes " << changed.body << " of the body's pixels and "
               << changed.elsewhere << " others");
  return changed;
}

}  // namespace

// **Tier: a device with ray queries** (elsewhere the case says so and holds nothing).
//
// Three scenes by one pair of traced pipelines and the one pass's:
//   - the mirror at the low tier, one ray a pixel;
//   - the filmed pool at the volume tier under the earth's sky, both rays at every pixel, so the
//     second plane is read wherever the first is;
//   - the open sea at both tiers, whose plane no geometry draws: the pass finds it as the resolve
//     does, and its pixels are the ones off the body that the reflection changes.
// The first two are drawn with every look the reflection has a run-time word for.
//
// Red with the pass's planes filled with the marker before the resolve reads them: the picture is
// then the one with the reflection off, which is why the reflection must change thousands of pixels
// here. Filling the second plane alone must turn the filmed pool red and leave the mirror green.
//
// The walls stand in the mirror over 29 rows by 137 columns each (reflect_ambient_scene_tests.cpp),
// about 8,000 pixels; the bound is a quarter of that.
TEST_CASE("water reflect pass: the mirror, the bed's film and the open sea are the same bytes") {
  const test::TempDir tmp("water_reflect_pass");
  Loaded mirror;
  load(tmp, "mirror", shelter("", "", k_mirror), mirror);
  Loaded filmed;
  load(tmp, "filmed", shelter(k_sky_block, "", k_filmed), filmed);
  Loaded sea;
  load(tmp, "sea", shelter("", "", k_sea), sea);
  gfx::Device device;
  if (!traced_device(device)) return;
  const ScopedTunable sweep("renderer.resolve.sweep", "0");  // the plain word: no measurement form
  const ScopedTunable bounce("renderer.gi.mode", "off");
  const ScopedTunable lite("renderer.water.reflect_lite", "false");
  const Reflected in_mirror = compare(device, mirror, WaterQuality::Low, k_looks, "the mirror");
  CHECK(in_mirror.body > 2000u);
  CHECK(in_mirror.elsewhere == 0u);  // no band and no film: the body alone reflects
  const Reflected in_film = compare(device, filmed, WaterQuality::High, k_looks, "the filmed pool");
  CHECK(in_film.body > 2000u);
  const Reflected low = compare(device, sea, WaterQuality::Low, k_plain, "the open sea, low");
  CHECK(low.elsewhere > 2000u);
  const Reflected high = compare(device, sea, WaterQuality::High, k_plain, "the open sea, high");
  CHECK(high.elsewhere > 2000u);
  device.destroy();
}

// **Tier: a device with ray queries.** A reflected hit's ambient is the bounce's cache, which the
// frame's own fold writes: the pass is recorded after it and reads the cells the resolve would.
//
// **The floor first.** The cache is filled by the frames' own samples, so the off side is drawn
// twice, each with a cache of its own from its first frame, and the two must be the same bytes: at
// 480 x 320 every pixel samples every frame and the sums are integers
// (reflect_ambient_scene_tests.cpp, `The floor`). Where they are not, this fixture cannot judge the
// pass, and that is a finding about the cache to follow before the switch's comparison is read.
//
// **And by one probe a level** (R585, `renderer.gi.resolve_read_one`): the hit's cells are then
// drawn at random, by the pass in one form and by the resolve in the other, so the bytes are the
// same only where both seed the draw from the same pixel, frame and triangle. That the setting
// reached the picture is held too, or two pictures by the full read would pass for it. Red with a
// seed taken from anything the two programs do not share, the hit's entry in the visible list for
// one.
static void bounce_lit_hit(const char* one_probe) {
  const test::TempDir tmp("water_reflect_pass_bounce");
  Loaded mirror;
  load(tmp, "mirror", shelter("", "", k_mirror), mirror);
  gfx::Device device;
  if (!traced_device(device)) return;
  ScopedTunable read_one("renderer.gi.resolve_read_one", one_probe);
  const bool drawn_by_one = std::string(one_probe) == "true";
  const ScopedTunable sweep("renderer.resolve.sweep", "0");
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  const ScopedTunable lite("renderer.water.reflect_lite", "false");
  const ResolvedSettings resolved =
      resolve(device, mirror.data, ShadowMode::RayTraced, WaterQuality::Low);
  REQUIRE(resolved.gi_mode == GiMode::Bounce);
  CHECK(resolved.gi_resolve_read_one == drawn_by_one);
  constexpr u32 k_frames = 96;  // the ambient case's: a cell's history six times over
  Drawn off;
  draw(device, mirror, resolved, false, k_plain, k_frames, off);
  Drawn again;
  draw(device, mirror, resolved, false, k_plain, k_frames, again);
  Drawn on;
  draw(device, mirror, resolved, true, k_plain, k_frames, on);
  if (drawn_by_one) {
    read_one.set("false");
    Drawn whole;
    draw(device, mirror, resolved, false, k_plain, k_frames, whole);
    CHECK_FALSE(same_bytes(off.pictures[0].light, whole.pictures[0].light));
  }
  device.destroy();
  CHECK_FALSE(off.built);
  CHECK(on.built);
  const bool repeats = same_bytes(off.pictures[0].color, again.pictures[0].color) &&
                       same_bytes(off.pictures[1].color, again.pictures[1].color);
  REQUIRE_MESSAGE(repeats, "two runs with the switch off differ: the cache, not the pass");
  for (usize i = 0; i < off.pictures.size(); ++i)
    hold(off.pictures[i], on.pictures[i], mirror.water,
         std::string("the bounce, ") + k_plain[i].name);
  CHECK(reflected_pixels(off, mirror.water).body > 2000u);
}
TEST_CASE("water reflect pass: a hit lit by the bounce's cache is the same bytes") {
  bounce_lit_hit("false");
}
TEST_CASE("water reflect pass: a hit lit by the cache by one probe a level is the same bytes") {
  bounce_lit_hit("true");
}

// **Tier: a device without ray queries**, the TITAN Xp's absences (the `titanxp` profile's rows)
// taken from whatever device is here, so the case runs on every one and under every profile. There
// the resolve traces no reflection: with the switch on nothing is made, the log says which switch
// was refused and why, and the picture is the switch's off to the byte.
TEST_CASE("water reflect pass: without ray queries the switch makes nothing and says so") {
  const test::TempDir tmp("water_reflect_pass_untraced");
  Loaded filmed;
  load(tmp, "filmed", shelter("", "", k_filmed), filmed);
  gfx::DeviceOptions options = renderer_test::device_options();
  const gfx::DeviceOverrides titan = gfx::test_profile_overrides("titanxp");
  for (const std::string& row : titan.absent)
    options.overrides.absent.push_back(row);
  gfx::Device device;
  std::string error;
  if (!device.create(options, &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("no 64-bit buffer atomics here");
    return;
  }
  REQUIRE_FALSE(device.features().ray_query);
  const ScopedTunable sweep("renderer.resolve.sweep", "0");
  const ResolvedSettings resolved =
      resolve(device, filmed.data, ShadowMode::Auto, WaterQuality::High);
  REQUIRE_FALSE(resolved.shadows);
  struct CaptureLog {
    log::RingSink sink{512};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  // The refusals logged since `since`, each held to name the switch and give a reason.
  const auto refusals = [&](u64 since) {
    u32 lines = 0;
    capture.sink.for_each(since, [&](const log::RingSink::Entry& entry) {
      if (entry.message != "water reflection pass refused") return;
      ++lines;
      bool named = false;
      bool reasoned = false;
      for (const log::Field& field : entry.fields) {
        if (field.kind != log::Field::Kind::String) continue;
        if (field.key == "switch") named = field.string() == "renderer.water.reflect_pass";
        if (field.key == "why") reasoned = field.string() == "this resolve traces no reflection";
      }
      CHECK(named);
      CHECK(reasoned);
    });
    return lines;
  };
  Drawn off;
  draw(device, filmed, resolved, false, k_plain, k_warm, off);
  CHECK(refusals(0) == 0u);  // off asks nothing, so nothing is refused
  const u64 before = capture.sink.next_sequence();
  Drawn on;
  draw(device, filmed, resolved, true, k_plain, k_warm, on);
  CHECK(refusals(before) == 1u);
  device.destroy();
  CHECK_FALSE(off.built);
  CHECK_FALSE(on.built);
  CHECK(on.word == off.word);
  for (usize i = 0; i < off.pictures.size(); ++i)
    hold(off.pictures[i], on.pictures[i], filmed.water,
         std::string("untraced, ") + k_plain[i].name);
}

// **Tier: a device with ray queries. The long form** (ENGINE_WATER_RESOLVE_LONG_CASES=1): the
// ground's layers, by the terrain's modules of the pass and of the resolve, which the bed's normal
// under the film and a hit on the bank are sampled through; and each value of
// `renderer.water.reflect_lite`, a word of the pipeline the pass must carry as the resolve does,
// or a hit is shaded by other terms. The film's ray keeps the full form under every value
// (water_reflect.slang, `own`), so the filmed pool holds the two rays apart by it too. Five
// pipelines a value but the first, none drawn elsewhere: minutes, cold.
TEST_CASE("water reflect pass: a layered ground under each shortcut is the same bytes (long)" *
          doctest::skip(!long_cases())) {
  const test::TempDir tmp("water_reflect_pass_layered");
  Loaded filmed;
  load(tmp, "filmed", shelter("", k_layered, k_filmed), filmed);
  gfx::Device device;
  if (!traced_device(device)) return;
  const ScopedTunable sweep("renderer.resolve.sweep", "0");
  const ScopedTunable bounce("renderer.gi.mode", "off");
  ScopedTunable lite("renderer.water.reflect_lite", "false");
  for (const char* value : {"false", "true", "ambient", "root"}) {
    lite.set(value);  // read when a renderer is made
    const Reflected changed = compare(device, filmed, WaterQuality::High, k_plain,
                                      std::string("layered, reflect_lite ") + value);
    CHECK(changed.body > 2000u);
  }
  device.destroy();
}

// **Tier: a device with ray queries. The long form.** The buffer's three parts at once: the half
// pass's blocks, the sun pass's mask behind them and the reflection's planes behind that. A part
// read from another's place is a sun or a reflection made of the wrong words. The sun pass is on
// in both renderers, whose word names it, so what differs between them is the reflection's pass
// alone. The half-rate sides are a look, drawn after a frame without them and in the same buffer.
TEST_CASE("water reflect pass: beside the sun pass and the sides it is the same bytes (long)" *
          doctest::skip(!long_cases())) {
  const test::TempDir tmp("water_reflect_pass_sun");
  Loaded filmed;
  load(tmp, "filmed", shelter("", "", k_filmed), filmed);
  gfx::Device device;
  if (!traced_device(device)) return;
  const ScopedTunable sweep("renderer.resolve.sweep", "0");
  const ScopedTunable bounce("renderer.gi.mode", "off");
  const ScopedTunable lite("renderer.water.reflect_lite", "false");
  const ScopedTunable sun("renderer.shadow.sun_pass", "true");
  const ResolvedSettings resolved =
      resolve(device, filmed.data, ShadowMode::RayTraced, WaterQuality::High);
  Drawn off;
  draw(device, filmed, resolved, false, k_sided, k_warm, off);
  Drawn on;
  draw(device, filmed, resolved, true, k_sided, k_warm, on);
  device.destroy();
  CHECK_FALSE(off.built);
  CHECK(on.built);
  CHECK((off.word & gfx::k_resolve_diagnose_sun_pass) != 0u);  // the premise: the mask is there
  CHECK(on.word == off.word);
  for (usize i = 0; i < off.pictures.size(); ++i)
    hold(off.pictures[i], on.pictures[i], filmed.water,
         std::string("beside the sun pass, ") + k_sided[i].name);
  CHECK(reflected_pixels(off, filmed.water).body > 2000u);
}

// **Tier: a device with ray queries. The long form.** The reflections' far field
// (`renderer.reflect.far`, R260) in a frame that holds one: the boxes smooth enough to reflect, so
// the scene has the material the far field is built for. A smooth surface's ray goes on into it and
// the water's does not, in the resolve or in the pass; what is held is that the pass, which
// declares the far field's structures, leaves the picture alone beside the two passes that build
// them, and that a hit on a reflecting wall is shaded in the water as the resolve shades it.
TEST_CASE("water reflect pass: with the reflections' far field on it is the same bytes (long)" *
          doctest::skip(!long_cases())) {
  const test::TempDir tmp("water_reflect_pass_far");
  Loaded mirror;
  load(tmp, "mirror", shelter("", "", k_mirror), mirror, 0.05f);
  gfx::Device device;
  if (!traced_device(device)) return;
  const ScopedTunable sweep("renderer.resolve.sweep", "0");
  const ScopedTunable bounce("renderer.gi.mode", "off");
  const ScopedTunable lite("renderer.water.reflect_lite", "false");
  const ScopedTunable far_field("renderer.reflect.far", "1");  // read when the scene is made
  {
    // The premise, on a scene of its own: the far field is built for this one.
    const ResolvedSettings resolved =
        resolve(device, mirror.data, ShadowMode::RayTraced, WaterQuality::Low);
    GpuScene scene;
    std::string error;
    REQUIRE_MESSAGE(scene.create(device, mirror.data, resolved, &error), error);
    CHECK(scene.has_reflective_materials());
    CHECK(scene.reflect_far().built());
    scene.destroy();
  }
  const Reflected changed = compare(device, mirror, WaterQuality::Low, k_plain, "the far field");
  CHECK(changed.body > 2000u);
  device.destroy();
}

#endif  // ENGINE_WATER_TESTS_DUNES
