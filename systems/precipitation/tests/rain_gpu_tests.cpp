// The rain on a GPU (docs/subsystems/precipitation.md, "Testing"), offscreen: a frame with rain is
// the same bytes twice and its replay's too, the frame after the pass is gone is the frame before
// it to the byte, the frames after the first allocate nothing, streaks stand against a dark wall,
// the veil against the background no surface covers, the sun through it by the mirror's lobe on
// both sides of its edge, and under a roof there is no rain at all.

#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/resources.h>
#include <systems/precipitation/precipitation.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/overhead_map.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include "rain_reference.h"

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;
using namespace engine::precipitation;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(gfx::DeviceOptions{}, &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
};

void put(std::vector<u8>& out, const void* bytes, usize n) {
  const u8* b = static_cast<const u8*>(bytes);
  out.insert(out.end(), b, b + n);
}
void put_u32(std::vector<u8>& out, u32 v) { put(out, &v, 4); }

// One flat rectangle of a black, rough material as a GLB: `a`, and the two sides from it. Its front
// faces cross(u, v).
bool write_sheet(const std::string& path, Vec3 a, Vec3 u, Vec3 v) {
  const Vec3 corners[4] = {a, a + u, a + u + v, a + v};
  const Vec3 normal = normalize(cross(u, v));
  std::vector<u8> bin;
  Vec3 lo = a;
  Vec3 hi = a;
  for (const Vec3& p : corners) {
    put(bin, &p, 12);
    lo = Vec3{std::fmin(lo.x, p.x), std::fmin(lo.y, p.y), std::fmin(lo.z, p.z)};
    hi = Vec3{std::fmax(hi.x, p.x), std::fmax(hi.y, p.y), std::fmax(hi.z, p.z)};
  }
  for (u32 i = 0; i < 4; ++i)
    put(bin, &normal, 12);
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    put_u32(bin, i);
  const auto vec = [](Vec3 p) {
    const auto n = [](f32 x) { return std::to_string(static_cast<f64>(x)); };
    return "[" + n(p.x) + "," + n(p.y) + "," + n(p.z) + "]";
  };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1},\"indices\":2,\"material\":0}]}],\"materials\":[{\"doubleSided\":true,"
      "\"pbrMetallicRoughness\":{\"baseColorFactor\":[0,0,0,1],\"metallicFactor\":0,"
      "\"roughnessFactor\":1}}],\"accessors\":[{\"bufferView\":0,\"componentType\":5126,"
      "\"count\":4,\"type\":\"VEC3\",\"min\":" +
      vec(lo) + ",\"max\":" + vec(hi) +
      "},{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":24}],\"buffers\":[{\"byteLength\":120}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  put(glb, json.data(), json.size());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  put(glb, bin.data(), bin.size());
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) return false;
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

struct Rig {
  test::TempDir tmp{"precipitation"};
  SceneData data;
  ResolvedSettings resolved;
  OverheadSource overhead;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  // A black wall 6 m ahead of the eye, filling the view, and over the whole way to it a roof at 3 m
  // or nothing. `lamps`: the stand-in's two point lights.
  bool build(const gfx::Device& device, bool roof, bool lamps = true) {
    SceneDesc desc;
    desc.cache = false;
    desc.meshes.push_back(tmp.file("wall.glb"));
    if (!write_sheet(tmp.file("wall.glb"), Vec3{-20.0f, 0.0f, -6.0f}, Vec3{40.0f, 0.0f, 0.0f},
                     Vec3{0.0f, 20.0f, 0.0f})) {
      error = "the wall was not written";
      return false;
    }
    if (roof) {
      desc.meshes.push_back(tmp.file("roof.glb"));
      if (!write_sheet(tmp.file("roof.glb"), Vec3{-20.0f, 3.0f, -7.0f}, Vec3{40.0f, 0.0f, 0.0f},
                       Vec3{0.0f, 0.0f, 12.0f})) {
        error = "the roof was not written";
        return false;
      }
    }
    if (!load_scene(desc, data, error)) return false;
    if (!build_overhead_source(data, {}, overhead, &error)) return false;  // before the upload
    RenderSettings settings;
    settings.shadows = ShadowMode::Off;
    settings.lights = lamps;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// At the wall from 1.5 m up through a long lens: five degrees over 180 rows is 0.5 mm a pixel a
// metre, so a drop 2 m away is a pixel wide and its streak many tall.
FrameDesc at_wall(f64 time_s) {
  FrameDesc frame;
  const Vec3 eye{0.0f, 1.5f, 0.0f};
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + Vec3{0.0f, 0.0f, -10.0f});
  frame.camera.fov_y = 5.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.sky_time_s = time_s;
  frame.world_time_s = time_s;
  return frame;
}

bool shoot(Rig& rig, const FrameDesc& frame, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = true;
  return rig.renderer.capture(frame, channels, out, &rig.error);
}

u32 code_apart(const CapturedFrame& a, u32 i, const CapturedFrame& b, u32 j) {
  u32 most = 0;
  for (u32 c = 0; c < 3; ++c) {
    const i32 d = static_cast<i32>(a.color[i * 4 + c]) - static_cast<i32>(b.color[j * 4 + c]);
    most = std::max(most, static_cast<u32>(d < 0 ? -d : d));
  }
  return most;
}

// Neighbours along a row more than `codes` apart: the sides of streaks.
u32 sides(const CapturedFrame& f, u32 codes) {
  u32 n = 0;
  for (u32 y = 0; y < f.height; ++y) {
    for (u32 x = 1; x < f.width; ++x)
      n += code_apart(f, y * f.width + x, f, y * f.width + x - 1) > codes ? 1u : 0u;
  }
  return n;
}

// 50 mm/h of rain at a short exposure, so that a streak covers a tenth of what is behind it: at a
// sixtieth of a second it is a hundredth, two or three codes of a black wall's 255.
RainDesc downpour() {
  RainDesc rain;
  rain.rate_mm_h = 50.0f;
  rain.seed = 9;
  rain.exposure_s = 0.002f;
  return rain;
}

}  // namespace

TEST_CASE("precipitation: rain on a dark wall, the same bytes twice and none after") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, false), rig.error);
  const FrameDesc frame = at_wall(3600.25);
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, frame, bare), rig.error);
  RainPass pass;
  REQUIRE_MESSAGE(
      pass.create(gpu.device, rig.renderer, downpour(), std::move(rig.overhead), &rig.error),
      rig.error);
  CapturedFrame first;
  CapturedFrame later;
  CapturedFrame replayed;
  REQUIRE_MESSAGE(shoot(rig, frame, first), rig.error);
  REQUIRE_MESSAGE(shoot(rig, at_wall(3600.75), later), rig.error);
  REQUIRE_MESSAGE(shoot(rig, frame, replayed), rig.error);
  CHECK(pass.stats().active);
  // Another time is another picture; the first time come back to is the first picture's bytes.
  CHECK(first.color == replayed.color);
  CHECK_FALSE(first.color == later.color);
  // The streaks, by hand. The view holds 0.98 m^3 to the wall: 0.08 in the first shell (to 2.6 m),
  // 0.53 in the second and 0.37 in the third, whose cells of a quarter metre by 1/8, 1/4 and 1/2 m
  // three quarters full are 192, 48 and 12 drops a cubic metre: some 45 of them. A 3 mm drop's
  // streak is 16 mm, 8 rows at 4 m and 16 at 2 m, with two sides a row: about 800 sides. A streak
  // replaces 0.15 of the wall behind it with the ambient, over 20 codes of a wall at 12.
  const u32 wet = sides(first, 8);
  const u32 dry = sides(bare, 8);
  MESSAGE("sides of streaks " << wet << ", on the bare wall " << dry);
  CHECK(wet > dry + 200);

  // After the first frames a frame allocates nothing.
  for (u32 f = 0; f < 80; ++f)  // the map's ring ahead, four blocks a frame
    REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame, &rig.error), rig.error);
  const u64 allocations = mem::allocations_on_thread();
  const u64 buffers = gfx::buffers_created_on_thread();
  for (u32 f = 0; f < 4; ++f) {
    rig.renderer.begin_frame();
    REQUIRE_MESSAGE(rig.renderer.submit_frame(frame, &rig.error) != 0, rig.error);
  }
  CHECK(gfx::buffers_created_on_thread() == buffers);
  CHECK(mem::allocations_on_thread() == allocations);
  rig.renderer.wait_idle();

  pass.destroy();
  CapturedFrame after;
  REQUIRE_MESSAGE(shoot(rig, frame, after), rig.error);
  CHECK(after.color == bare.color);
}

TEST_CASE("precipitation: rain shows where no surface was drawn") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, false), rig.error);
  // Away from the wall and up: every pixel is the stand-in's background, which the resolve leaves
  // at alpha 0.
  FrameDesc frame = at_wall(3600.25);
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 6.5f, 10.0f});
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, frame, bare), rig.error);
  RainPass pass;
  REQUIRE_MESSAGE(
      pass.create(gpu.device, rig.renderer, downpour(), std::move(rig.overhead), &rig.error),
      rig.error);
  CapturedFrame rained;
  REQUIRE_MESSAGE(shoot(rig, frame, rained), rig.error);
  REQUIRE(pass.stats().active);
  // By hand: 2 km of a 50 mm/h rain, 2.14 a kilometre, leaves 0.014 of the background and puts the
  // stand-in's ambient in its place, 0.35 x 0.9 in blue: from 230 codes to about 152.
  u32 least = 255;
  for (u32 i = 0; i < k_width * k_height; ++i)
    least = std::min(least, code_apart(bare, i, rained, i));
  MESSAGE("the background moved " << least << " codes at the least");
  CHECK(least > 30);
}

TEST_CASE("precipitation: the sun through the rain is the lobe the mirror has") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, false, false), rig.error);  // the sun alone, no lamp
  // Four suns, past what a scene may ask for, so that the lobe is most of the picture's light and
  // red, the background's darkest channel, still stays under white.
  RainDesc rain = downpour();
  rain.sun = 4.0f;
  RainPass pass;
  REQUIRE_MESSAGE(pass.create(gpu.device, rig.renderer, rain, std::move(rig.overhead), &rig.error),
                  rig.error);
  const LightingOptions lit = lighting_options(rig.resolved.settings);  // the start of the day
  // What is left of the background after 2 km.
  const f64 left = std::exp(-2000.0 * drop_shadow_per_m(50.0, 0.0));
  // Into the sun, with it behind, and either side of the cone's edge at 82.5 degrees. The eye turns
  // from the sun downwards in the sun's own upright plane, away from the wall and over no ground,
  // so the angle to the sun changes up the picture alone.
  const f64 k_deg = 3.14159265358979323846 / 180.0;
  const f64 flat = std::hypot(static_cast<f64>(lit.sun.x), static_cast<f64>(lit.sun.z));
  const f64 sun_up = std::atan2(static_cast<f64>(lit.sun.y), flat);
  for (const f64 turned : {0.0, 180.0, 80.0, 85.0}) {
    CAPTURE(turned);
    const f64 up = sun_up - turned * k_deg;
    const Vec3 way{static_cast<f32>(static_cast<f64>(lit.sun.x) / flat * std::cos(up)),
                   static_cast<f32>(std::sin(up)),
                   static_cast<f32>(static_cast<f64>(lit.sun.z) / flat * std::cos(up))};
    FrameDesc frame = at_wall(0.0);
    frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 1.5f, 0.0f} + way * 10.0f);
    CapturedFrame shot;
    REQUIRE_MESSAGE(shoot(rig, frame, shot), rig.error);
    REQUIRE(pass.stats().active);
    // Beside the edge the middle half of the rows, 1.25 degrees either way of the middle: with the
    // half width of 4.4 degrees the angle to the sun is within 78.7 and 81.3 of the one view and
    // 83.7 and 86.3 of the other, clear of the edge.
    const u32 cut = turned == 80.0 || turned == 85.0 ? k_height / 4 : 0;
    f64 red = 0.0;
    for (u32 i = k_width * cut; i < k_width * (k_height - cut); ++i)
      red += static_cast<f64>(shot.color[i * 4]);
    red /= static_cast<f64>(k_width * (k_height - 2 * cut));
    const f64 light = 0.35 * static_cast<f64>(k_sky.x) +
                      4.0 * static_cast<f64>(lit.sun_intensity) *
                          rain_ref::rain_phase(std::cos(turned * k_deg));
    const f64 shown = left * static_cast<f64>(gfx::sdr_decode(k_sky.x)) + (1.0 - left) * light;
    const f64 expected = 255.0 * std::pow(shown, 1.0 / 2.2);
    MESSAGE("red " << red << ", by the mirror " << expected);
    // The dither averages out over the frame; the 0.014 of background left is good to a tenth and
    // the half float to 0.0005, a fifth of a code together. The 6 % counted twice inside the cone
    // is 2.3 codes.
    CHECK(std::fabs(red - expected) < 1.0);
  }
}

TEST_CASE("precipitation: under a roof there is no rain") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, true), rig.error);
  const FrameDesc frame = at_wall(3600.25);
  CapturedFrame bare;
  REQUIRE_MESSAGE(shoot(rig, frame, bare), rig.error);
  RainPass pass;
  REQUIRE_MESSAGE(
      pass.create(gpu.device, rig.renderer, downpour(), std::move(rig.overhead), &rig.error),
      rig.error);
  CapturedFrame rained;
  REQUIRE_MESSAGE(shoot(rig, frame, rained), rig.error);
  REQUIRE(pass.stats().active);
  // The pass moves the picture through the linear image and its encode, a code at the most (the
  // renderer's own case); the rain adds nothing to that.
  u32 most = 0;
  for (u32 i = 0; i < k_width * k_height; ++i)
    most = std::max(most, code_apart(bare, i, rained, i));
  MESSAGE("under the roof the picture moved " << most << " codes at the most");
  CHECK(most <= 1);
}
