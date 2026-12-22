// The ambient half of the water reflection's shortcut moves what it should (roadmap R329;
// docs/experiments/resolve-in-passes.md, "The ambient half over a shaded bank"): on a GPU, with the
// bounce's cache on, a still pool in front of a shelter — a back wall under a roof between two side
// walls, open towards the water — and of a wall of the same grey in the open.
// `renderer.water.reflect_lite=ambient` lights a reflected hit by the sky's harmonics alone, which
// know nothing of the roof, so the shelter's back wall is drawn too bright in the water; and it
// moves nothing off the water and no water pixel whose reflection met nothing.
//
// Until this case nothing held that the half moves a pixel: the basin of
// resolve_class_water_tests.cpp has no cache to leave out, so there the half's picture is the full
// form's, and a half that had stopped working would have passed every case.
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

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

// A closed grey cube from the origin to (1, 1, 1), as a glTF with its buffer inline: 24 corners
// (four a face, each with the face's normal) and 36 indices, counter-clockwise outside. An instance
// of it is a box from its translation, as long as its scale.
std::string unit_cube_gltf() {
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
                 "metallicFactor": 0, "roughnessFactor": 0.9}}],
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
                static_cast<u32>(bin.size()), base64(bin).c_str());
  return text;
}

// The pool and what stands behind it. The basin's ground is y = -6 (1 - (r / 30)^2)^2, so at 1 m
// under the plain the pool ends 23.1 m from the origin and the plain is level from 30 m. The water
// is a mirror (no waves), black (`shallow`, `deep`) at the low tier, with no wet band and no foam:
// a water pixel is its Fresnel times what its reflection met.
//
// The sun is the stand-in's, towards (0.4, 0.8, 0.45): behind both walls, so no face the eye sees
// takes it, in the open or in the shelter, and what lights them is the ambient the half changes.
// The boxes, in the scene's order (`k_back`, `k_open`): the shelter's back wall, its face at z =
// 41; the wall in the open, its face in the same plane; then the shelter's roof, 5 m up, and its
// sides, open at z = 31. The roof starts 10 cm further out than the sides, so no two faces the eye
// sees lie in one plane.
constexpr const char* k_scene = R"({
  "format": "engine.scene.v1",
  "name": "reflect-ambient-test",
  "meshes": [{"name": "cube", "path": "cube.gltf"}],
  "instances": [
    {"mesh": 0, "name": "back", "translation": [-14, -0.5, 41], "scale": [14, 6.5, 1]},
    {"mesh": 0, "name": "open", "translation": [2, -0.5, 41], "scale": [12, 5.5, 1]},
    {"mesh": 0, "name": "roof", "translation": [-14.1, 5, 30.9], "scale": [14.2, 1.1, 11]},
    {"mesh": 0, "name": "left", "translation": [-14, -0.5, 31], "scale": [1, 6, 10.5]},
    {"mesh": 0, "name": "right", "translation": [-1, -0.5, 31], "scale": [1, 6, 10.5]}],
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 30, "depth": 6}]},
  "water": [{"name": "pool", "level_m": -1,
             "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 60}},
             "shallow": [0, 0, 0], "deep": [0, 0, 0], "wind_follow": false,
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";
constexpr u32 k_back = 0;
constexpr u32 k_open = 1;

// The eye, level, 2 m over the water, looking along +z at the walls' plane 51 m away.
constexpr f64 k_eye_over_water = 2.0;
constexpr f64 k_eye_z = -10.0;
constexpr f64 k_walls_m = 51.0;
constexpr f32 k_fov_y = 30.0f * 3.14159265f / 180.0f;
constexpr u32 k_width = 480;
constexpr u32 k_height = 320;
// Frames before the capture: the first carries the cache's pre-roll, and past sixteen more a
// cell's history is the frames' own samples (`gfx::k_gi_history_frames`), six times over here.
constexpr u32 k_frames = 96;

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

// The furthest any colour channel of pixel `p` stands apart, in codes.
u32 codes_apart(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  i32 worst = 0;
  for (u32 c = 0; c < 3; ++c)
    worst = std::max(worst, std::abs(i32{a.color[p * 4 + c]} - i32{b.color[p * 4 + c]}));
  return static_cast<u32>(worst);
}

// `light` is the picture's own 8-bit codes decoded to linear light, after the exposure, the
// shoulder and the dither, and not a radiance: so this is equality of codes, and `Wall::ratio`
// below is of displayed light.
bool same_codes(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  return std::memcmp(&a.light[p * 3], &b.light[p * 3], 3 * sizeof(f32)) == 0;
}

f64 light_luminance(const CapturedFrame& f, u32 p) {
  return 0.2126 * static_cast<f64>(f.light[p * 3 + 0]) +
         0.7152 * static_cast<f64>(f.light[p * 3 + 1]) +
         0.0722 * static_cast<f64>(f.light[p * 3 + 2]);
}

// Two pictures apart: the pixels over 2 and over 8 codes, and the largest difference, the terms
// resolve-in-passes.md's table of the lake's captures is in.
struct Moved {
  u32 pixels = 0;
  u32 over2 = 0;
  u32 over8 = 0;
  u32 worst = 0;
  void add(u32 apart) {
    ++pixels;
    over2 += apart > 2 ? 1u : 0u;
    over8 += apart > 8 ? 1u : 0u;
    worst = std::max(worst, apart);
  }
};

std::string text_of(const Moved& m) {
  const f64 of = 100.0 / static_cast<f64>(std::max(m.pixels, 1u));
  char text[160];
  std::snprintf(text, sizeof(text), "%.2f %% over 2 codes, %.2f %% over 8, largest %u, of %u px",
                of * static_cast<f64>(m.over2), of * static_cast<f64>(m.over8), m.worst, m.pixels);
  return text;
}

// A wall in the water. The camera is level and the water still, so a point `up` metres over the
// water on the walls' plane is on the screen at the slope (eye - up) / distance below the horizon
// and in the water at (eye + up) / distance, in the same column: the mirrored pixel is found from
// the wall's own pixel, with no guess at which water pixels show it. Points 3 to 5.5 m up, a pixel
// clear of the wall's sides: from the water between z = 3.6 and z = 10.4, where their rays leave,
// each passes over the bank's lip (1 m up at z = 30, the lowest ray 1.9 m there) and under the
// roof's edge (6 m up at z = 31, the highest 4.0 m there).
struct Wall {
  Moved moved;
  f64 full = 0.0;
  f64 lite = 0.0;
  f64 ratio() const { return lite / full; }
};

Wall wall_in_water(const CapturedFrame& full, const CapturedFrame& lite, u32 wall, u32 water) {
  Wall out;
  const f64 focal = 0.5 * static_cast<f64>(full.height) / std::tan(0.5 * static_cast<f64>(k_fov_y));
  const f64 middle = 0.5 * static_cast<f64>(full.height);
  for (u32 y = 0; y < full.height; ++y) {
    const f64 slope = (static_cast<f64>(y) + 0.5 - middle) / focal;
    const f64 up = k_eye_over_water - slope * k_walls_m;
    if (up < 3.0 || up > 5.5) continue;
    const f64 row = std::floor(middle + focal * (k_eye_over_water + up) / k_walls_m);
    if (!(row >= 0.0) || row >= static_cast<f64>(full.height)) continue;
    const u32 below = static_cast<u32>(row);
    for (u32 x = 1; x + 1 < full.width; ++x) {
      const u32 p = y * full.width + x;
      if (full.ids[(p - 1) * k_id_words] != wall || full.ids[p * k_id_words] != wall ||
          full.ids[(p + 1) * k_id_words] != wall)
        continue;
      const u32 q = below * full.width + x;
      if (full.ids[q * k_id_words] != water) continue;
      out.moved.add(codes_apart(full, lite, q));
      out.full += light_luminance(full, q);
      out.lite += light_luminance(lite, q);
    }
  }
  return out;
}

}  // namespace

// **What is held, and from what.** Three renderers of one scene, each its own cache from its first
// frame: two of the full form, whose difference is the floor, and one with the half.
//
//   1. **The floor is under the measure.** A view of 480 x 320 has fewer pixels than half the
//      cache's rays a frame, so every pixel samples every frame and no ray is given out by the
//      order threads reach a count (gi_update.slang, `gi_sample_pixel`); the sums are integers. Two
//      runs are expected to be the same bytes, as gi_cache_tests.cpp holds of a smaller view; what
//      is checked is that none differs by more than 2 codes, and every bound below is the floor's
//      own largest difference rather than zero.
//   2. **Only what the reflection met moves.** Off the water, and at water whose reflection met
//      nothing (its codes are the picture's with the reflection off), nothing moves past the floor.
//   3. **The shelter's back wall is drawn too bright, and by more than the wall in the open.** The
//      hemisphere of a vertical face is half sky and half sunlit ground. From the middle of the
//      back wall the mouth, 12 m by 5 m at 10 m, fills 0.15 of the cosine lobe; the rest is grey of
//      albedo 0.5 lit through the same mouth, which returns less than the mouth's share again. So
//      the cache's ambient is about a third of the harmonics', the half's light about three
//      times the full form's, and the check is one and a half. In the open the sky's half is whole
//      and only the ground in the wall's own shadow (2.8 m of it) is missing, so its ratio is near
//      one, and which side of one depends on the ground's colour against the scene's mean: it is
//      printed, and only the order of the two is held.
//
// With bit 22 dropped from the word (`water_reflect_lite_word` answering 0 for `ambient`) the two
// pictures are one, and the check of the word, of the wall's pixels and of its ratio each fail.
TEST_CASE("water reflect: the shortcut's ambient half overlights a shaded bank and nothing else") {
  const test::TempDir tmp("water_reflect_ambient");
  std::string error;
  {
    std::ofstream file(tmp.file("cube.gltf"), std::ios::binary);
    file << unit_cube_gltf();
  }
  const std::string path = tmp.file("shelter.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_scene;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  // Loaded before the device is opened: the device holds the machine's GPU lock, and the load is
  // the CPU's.
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  u32 water = ~0u;
  u32 boxes[5] = {~0u, ~0u, ~0u, ~0u, ~0u};  // the instances of the cube, in the file's order
  u32 cubes = 0;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) water = i;
    if (mesh == 0) {
      REQUIRE(cubes < 5u);
      boxes[cubes++] = i;
    }
  }
  REQUIRE(water != ~0u);
  REQUIRE(cubes == 5u);
  gfx::Device device;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics || !device.features().ray_query ||
      !device.features().acceleration_structure) {
    MESSAGE("no 64-bit atomics or ray queries here: the water reflects the sky alone");
    return;
  }
  const ScopedTunable sweep("renderer.resolve.sweep", "0");  // the plain word: no measurement form
  const ScopedTunable bounce("renderer.gi.mode", "bounce");
  ScopedTunable reflect("renderer.water.reflect", "1");
  ScopedTunable lite("renderer.water.reflect_lite", "false");
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.water_quality = WaterQuality::Low;
  settings.lights = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  REQUIRE(resolved.gi_mode == GiMode::Bounce);
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, -1.0 + k_eye_over_water, k_eye_z};
  frame.camera.target = WorldPos{0.0, -1.0 + k_eye_over_water, k_eye_z + k_walls_m};
  frame.camera.fov_y = k_fov_y;
  frame.sky_time_s = 0.0;
  frame.world_time_s = 0.0;
  CaptureChannels channels;
  channels.ids = true;
  channels.light = true;
  // 0 and 1 the full form, 2 the half; and the full form's picture with the reflection off, taken
  // from the second one's renderer after its own.
  CapturedFrame shots[3];
  CapturedFrame unreflected;
  u32 words[3] = {};
  for (u32 s = 0; s < 3; ++s) {
    lite.set(s == 2 ? "ambient" : "false");  // read when a renderer is made
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.has_water());
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    words[s] = renderer.resolve_diagnose();
    for (u32 i = 0; i < k_frames; ++i) {
      frame.frame_index = i;
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    }
    frame.frame_index = k_frames;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, shots[s], &error), error);
    MESSAGE("run " << s << ": the cache holds " << renderer.stats().gi.cells << " cells, "
                   << renderer.stats().gi.dropped << " inserts turned away");
    if (s == 1) {
      reflect.set("0");  // read every frame
      frame.frame_index = k_frames + 1;
      REQUIRE_MESSAGE(renderer.capture(frame, channels, unreflected, &error), error);
      reflect.set("1");
    }
    renderer.destroy();
    scene.destroy();
  }
  device.destroy();
  CHECK(words[1] == words[0]);
  CHECK((words[0] & gfx::k_resolve_diagnose_water_reflect_lite) == 0u);
  CHECK(words[2] == (words[0] | gfx::k_resolve_diagnose_water_reflect_lite_ambient));

  const CapturedFrame& full = shots[1];
  const CapturedFrame& half = shots[2];
  const u32 pixels = full.width * full.height;
  REQUIRE(shots[0].ids == full.ids);
  REQUIRE(half.ids == full.ids);  // the half is shading: no surface moves
  REQUIRE(unreflected.ids == full.ids);
  const CapturedFrame* const frames[] = {&shots[0], &full, &half, &unreflected};
  for (const CapturedFrame* f : frames) {
    REQUIRE(f->color.size() == usize{pixels} * 4u);
    REQUIRE(f->light.size() == usize{pixels} * 3u);
  }

  Moved repeat;  // the full form against itself, the whole frame
  Moved whole;   // the half against the full form, the whole frame
  Moved off;     // of that, off the water
  Moved unmet;   // on the water, where the reflection met nothing
  for (u32 p = 0; p < pixels; ++p) {
    repeat.add(codes_apart(shots[0], full, p));
    const u32 apart = codes_apart(half, full, p);
    whole.add(apart);
    if (full.ids[p * k_id_words] != water) {
      off.add(apart);
    } else if (same_codes(unreflected, full, p)) {
      unmet.add(apart);
    }
  }
  const Wall shaded = wall_in_water(full, half, boxes[k_back], water);
  const Wall unroofed = wall_in_water(full, half, boxes[k_open], water);
  MESSAGE("two full runs: " << text_of(repeat));
  MESSAGE("the ambient half: " << text_of(whole));
  MESSAGE("off the water: " << text_of(off));
  MESSAGE("water that met nothing: " << text_of(unmet));
  MESSAGE("the shelter's back wall in the water: " << text_of(shaded.moved) << "; light "
                                                   << shaded.ratio() << " of the full form's");
  MESSAGE("the wall in the open in the water: " << text_of(unroofed.moved) << "; light "
                                                << unroofed.ratio() << " of the full form's");

  CHECK(repeat.over2 == 0u);
  // Nothing else moves. The sky over the walls stands in the water's lower rows, forty rows or
  // more of 480 pixels, so the second is not a check of an empty set.
  REQUIRE(off.pixels > 10000u);
  REQUIRE(unmet.pixels > 5000u);
  CHECK(off.worst <= repeat.worst);
  CHECK(unmet.worst <= repeat.worst);
  // The walls are there: about 29 rows by 137 columns each.
  REQUIRE(shaded.moved.pixels > 2000u);
  REQUIRE(unroofed.moved.pixels > 2000u);
  REQUIRE(shaded.full > 0.0);
  REQUIRE(unroofed.full > 0.0);
  // The shaded bank moves, most of it by a difference an eye sees, and towards the light.
  CHECK(shaded.moved.over8 * 2u > shaded.moved.pixels);
  CHECK(shaded.ratio() > 1.5);
  CHECK(shaded.ratio() > unroofed.ratio());
}

#endif  // ENGINE_WATER_TESTS_DUNES
