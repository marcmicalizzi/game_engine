// The white balance on a GPU (R391; src/white_balance_pass.h; docs/subsystems/renderer.md, "White
// balance"; docs/experiments/chromatic-adaptation-grounding.md, "The switch: R391's acceptance"):
//
//   1. **Off is nothing**: without `renderer.display.white` no pass is registered, so the frame is
//      drawn straight into its target as it always was (point 2); beside the eye's adaptation, off
//      adds no pass to its one.
//   2. **A declared D65** is the working space's own white: the picture within a code of the one
//      drawn without the switch (point 3).
//   3. **A declared white** (`a`): drawn as the linear radiance, every pixel's light is the rows
//      the pass wrote (the CPU's double matrix rounded once) times its light without the switch,
//      within the half float's precision: the matrix is applied. The `Linear` encoding has no
//      curve, so this does not tell before the curve from after it: point 4's above-the-knee case
//      does, and is owed with point 4's own form (a patch under a light of W's colour drawn
//      neutral), which the stand-in cannot give: the stand-in's sun
//      and sky are not one colour, so no albedo makes a patch's light W's (measured 2026-12-12:
//      CIE A's colour as albedo, balanced by `a`, came out blue by 24 codes).
//   4. **`sky`**: the white the pass wrote is the CPU mirror's from the sky sums it read back, and
//      the matrix the mirror's (point 5's first half); and a grey ground under open sky at noon and
//      at a low sun is drawn neutral within two codes (its second half).
//
// And whose white it is (R400): a scene that names none draws the bytes of a run that says `off`,
// one that names a white the bytes of a run that names the same, a run's word wins over either,
// and a scene's white moved in play draws the bytes of a load that began at it, making nothing.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/pipeline_batch.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/white_balance.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 96;
constexpr u32 k_height = 64;

void put_u32(std::vector<u8>& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<u8>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::vector<u8>& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

std::string f(f32 v) { return std::to_string(static_cast<double>(v)); }

// A ground 120 m across facing up, one primitive of one dielectric material of colour `albedo`.
bool write_ground(const std::string& path, Vec3 albedo) {
  const f32 g = 60.0f;
  const Vec3 corners[4] = {{-g, 0.0f, -g}, {-g, 0.0f, g}, {g, 0.0f, g}, {g, 0.0f, -g}};
  std::vector<u8> bin;
  for (const Vec3& p : corners) {
    put_f32(bin, p.x);
    put_f32(bin, p.y);
    put_f32(bin, p.z);
  }
  for (u32 i = 0; i < 4; ++i) {
    put_f32(bin, 0.0f);
    put_f32(bin, 1.0f);
    put_f32(bin, 0.0f);
  }
  for (const Vec3& p : corners) {
    put_f32(bin, p.x);
    put_f32(bin, p.z);
  }
  // Counter-clockwise seen from above: (-g,-g), (-g,g), (g,g) turns towards +y.
  for (const u32 i : {0u, 1u, 2u, 0u, 2u, 3u})
    put_u32(bin, i);
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[" +
      f(albedo.x) + "," + f(albedo.y) + "," + f(albedo.z) +
      ",1],\"metallicFactor\":0,\"roughnessFactor\":1}}],"
      "\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[-60,0,-60],"
      "\"max\":[60,0,60]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5125,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":24}],"
      "\"buffers\":[{\"byteLength\":152}]}";
  std::string padded = json;
  while (padded.size() % 4 != 0)
    padded += ' ';
  std::vector<u8> glb;
  put_u32(glb, 0x46546c67u);  // "glTF"
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + padded.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(padded.size()));
  put_u32(glb, 0x4e4f534au);  // "JSON"
  glb.insert(glb.end(), padded.begin(), padded.end());
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);  // "BIN\0"
  glb.insert(glb.end(), bin.begin(), bin.end());
  std::ofstream file(path, std::ios::binary);
  if (!file.is_open()) return false;
  file.write(reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
  return file.good();
}

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

// A tunable set for the length of a scope: `renderer.display.*` is read when a renderer is made.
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
};

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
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

// The ground of colour `albedo`, under a sky at 40 degrees north on the longest day or under the
// stand-in's white light.
SceneDesc ground_scene(const std::filesystem::path& dir, Vec3 albedo, bool sky) {
  const std::string ground = slashes(dir / "ground.glb");
  REQUIRE(write_ground(ground, albedo));
  SceneDesc desc;
  desc.meshes.push_back(ground);
  desc.ddc = slashes(dir / "ddc");
  desc.instances.push_back(SceneInstance{0, Transform3{}});
  if (sky) {
    scene::Sky s;
    s.latitude_deg = 40.0f;
    s.day_of_year = 172.0f;
    s.turbidity = 2.5f;
    desc.sky = s;
  }
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, bool dither, bool linear = false) {
    if (!load_scene(desc, data, error)) return false;
    RenderSettings settings;
    settings.shadows = ShadowMode::Auto;
    settings.lights = false;
    settings.dither = dither;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    if (linear) {
      rd.color_format = gfx::Format::R16G16B16A16Sfloat;
      rd.display = gfx::DisplayEncoding::Linear;
    }
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Looking down at the ground from 3 m, steeply enough that it fills the view.
FrameDesc down_frame(f64 hour) {
  FrameDesc frame;
  frame.frame_index = 10;
  frame.camera.position = WorldPos{0.0, 3.0, 0.0};
  frame.camera.target = WorldPos{0.0, 0.0, -1.5};
  frame.camera.znear = 0.05f;
  frame.sky_time_s = hour * 3600.0;
  return frame;
}

bool capture(Rig& rig, const FrameDesc& frame, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = true;
  return rig.renderer.capture(frame, channels, out, &rig.error);
}

// The largest difference between two channels of one pixel over the picture's middle half, and
// the mean of each channel there.
struct Spread {
  i32 worst = 0;
  f64 mean[3] = {0.0, 0.0, 0.0};
};
Spread channel_spread(const CapturedFrame& c) {
  Spread s;
  u32 n = 0;
  for (u32 y = c.height / 4; y < c.height * 3 / 4; ++y) {
    for (u32 x = c.width / 4; x < c.width * 3 / 4; ++x) {
      const u8* p = &c.color[(y * c.width + x) * 4];
      const i32 r = p[0];
      const i32 g = p[1];
      const i32 b = p[2];
      s.worst = std::max({s.worst, std::abs(r - g), std::abs(g - b), std::abs(r - b)});
      s.mean[0] += r;
      s.mean[1] += g;
      s.mean[2] += b;
      ++n;
    }
  }
  for (f64& m : s.mean)
    m /= std::max(n, 1u);
  return s;
}

i32 worst_difference(const CapturedFrame& a, const CapturedFrame& b) {
  i32 worst = 0;
  const u32 n = static_cast<u32>(std::min(a.color.size(), b.color.size()));
  for (u32 i = 0; i < n; ++i)
    worst = std::max(worst, std::abs(static_cast<i32>(a.color[i]) - static_cast<i32>(b.color[i])));
  return worst;
}

}  // namespace

TEST_CASE("white balance: off registers no pass, and a declared D65 is the picture within a code") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_white_off");
  const ScopedTunable gi("renderer.gi.mode", "off");
  const SceneDesc desc = ground_scene(tmp.native(), Vec3{0.5f, 0.4f, 0.3f}, true);
  const FrameDesc frame = down_frame(12.0);
  CapturedFrame plain;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 0);
    WhiteBalanceBlock none;
    CHECK_FALSE(rig.renderer.white_balance_state(none));
    REQUIRE_MESSAGE(capture(rig, frame, plain), rig.error);
  }
  // Beside the eye's adaptation, off is its one pass and no other.
  {
    const ScopedTunable adapt("renderer.exposure.adapt", "true");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 1);
  }
  // D65 is the working space's white: the matrix is the identity in float, and the picture the
  // plain one through the linear image's half (frame_pass_tests.cpp's bound).
  {
    const ScopedTunable white("renderer.display.white", "d65");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK(rig.renderer.frame_pass_count() == 1);
    CapturedFrame balanced;
    REQUIRE_MESSAGE(capture(rig, frame, balanced), rig.error);
    WhiteBalanceBlock block;
    REQUIRE(rig.renderer.white_balance_state(block));
    for (u32 r = 0; r < 3; ++r)
      for (u32 c = 0; c < 3; ++c)
        CHECK(std::fabs(block.rows[r * 4 + c] - (r == c ? 1.0f : 0.0f)) <= 1e-6f);
    REQUIRE(balanced.color.size() == plain.color.size());
    const i32 worst = worst_difference(balanced, plain);
    MESSAGE("d65 against off: worst " << worst << " codes");
    CHECK(worst <= 1);
  }
}

TEST_CASE("white balance: a declared white's matrix is applied to the linear light") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_white_declared");
  const ScopedTunable gi("renderer.gi.mode", "off");
  // A grey ground under the stand-in's lights, drawn as the linear radiance (R79's `Linear`, half
  // floats), so the picture's light is read back without a curve or 8-bit codes between: with
  // `a`, every pixel's light is the matrix the pass wrote times the light without it.
  const SceneDesc desc = ground_scene(tmp.native(), Vec3{0.35f, 0.35f, 0.35f}, false);
  const FrameDesc frame = down_frame(12.0);
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  CapturedFrame off;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, false, true), rig.error);
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, off, &rig.error), rig.error);
  }
  const ScopedTunable white("renderer.display.white", "a");
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, false, true), rig.error);
  CapturedFrame on;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, on, &rig.error), rig.error);
  WhiteBalanceBlock block;
  REQUIRE(rig.renderer.white_balance_state(block));
  // The rows the GPU read are the CPU's double matrix rounded once.
  f64 a[3];
  gfx::display_white_rec709(gfx::DisplayWhite::A, a);
  f32 rows[12];
  gfx::display_mat3_rows(gfx::white_balance_rec709(a, 1.0), rows);
  for (u32 i = 0; i < 12; ++i)
    CHECK(block.rows[i] == rows[i]);
  REQUIRE(on.light.size() == off.light.size());
  REQUIRE(on.light.size() > 0);
  f64 worst = 0.0;
  f64 peak = 0.0;
  f64 shift = 0.0;
  const u32 pixels = static_cast<u32>(off.light.size() / 3);
  for (u32 p = 0; p < pixels; ++p) {
    const f32* l = &off.light[p * 3];
    const f32* b = &on.light[p * 3];
    for (u32 c = 0; c < 3; ++c) {
      const f64 want = static_cast<f64>(rows[c * 4 + 0]) * static_cast<f64>(l[0]) +
                       static_cast<f64>(rows[c * 4 + 1]) * static_cast<f64>(l[1]) +
                       static_cast<f64>(rows[c * 4 + 2]) * static_cast<f64>(l[2]);
      worst = std::max(worst, std::fabs(static_cast<f64>(b[c]) - want));
      shift = std::max(shift, std::fabs(static_cast<f64>(b[c]) - static_cast<f64>(l[c])));
      peak = std::max(peak, static_cast<f64>(l[c]));
    }
  }
  MESSAGE("a over linear light: worst " << worst << " against a peak of " << peak
                                        << " (the balance moved a channel by up to " << shift
                                        << ")");
  CHECK(peak > 0.05);
  // Half floats keep 11 bits: within 2^-9 of the peak, where the balance itself moved it by tens
  // of percent.
  CHECK(worst <= peak / 512.0);
  CHECK(shift > peak * 0.1);
}

TEST_CASE("white balance: the run's white wins over the scene's, and the scene's over none") {
  // R400, with no device: what `resolve_settings` takes.
  RenderSettings settings;
  settings.raster = RasterMode::Vertex;
  gfx::DeviceFeatures features;
  const auto resolve = [&](const SceneData* data) {
    ResolvedSettings out;
    resolve_settings(settings, features, data, out);
    return out;
  };
  SceneData bare;  // no sky: nowhere to name a white
  SceneData none;
  none.sky = scene::Sky{};
  SceneData named;
  named.sky = scene::Sky{};
  named.sky->white = scene::SkyWhite::D55;
  named.sky->white_degree = 0.5f;
  const ScopedTunable degree("renderer.display.white_degree", "0.25");
  for (const SceneData* data : {static_cast<const SceneData*>(nullptr),
                                static_cast<const SceneData*>(&bare),
                                static_cast<const SceneData*>(&none)}) {
    const ResolvedSettings r = resolve(data);
    CHECK(r.white == gfx::DisplayWhite::Off);
    CHECK_FALSE(r.white_by_scene);
  }
  const ResolvedSettings taken = resolve(&named);
  CHECK(taken.white == gfx::DisplayWhite::D55);
  CHECK(taken.white_degree == 0.5f);  // the scene's, not the run's 0.25
  CHECK(taken.white_by_scene);
  {
    const ScopedTunable run("renderer.display.white", "off");
    const ResolvedSettings r = resolve(&named);
    CHECK(r.white == gfx::DisplayWhite::Off);
    CHECK_FALSE(r.white_by_scene);
  }
  {
    const ScopedTunable run("renderer.display.white", "a");
    const ResolvedSettings r = resolve(&named);
    CHECK(r.white == gfx::DisplayWhite::A);
    CHECK(r.white_degree == 0.25f);  // the run's, with the run's white
    CHECK_FALSE(r.white_by_scene);
  }
  features.mesh_shader = true;  // without it a direct run falls to the vertex tier, which balances
  settings.raster = RasterMode::Direct;
  CHECK(resolve(&named).white == gfx::DisplayWhite::Off);
  CHECK_FALSE(resolve(&named).white_by_scene);
}

TEST_CASE("white balance: a scene naming no white draws off's bytes, and one naming it the run's") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_white_scene");
  const ScopedTunable gi("renderer.gi.mode", "off");
  SceneDesc desc = ground_scene(tmp.native(), Vec3{0.5f, 0.4f, 0.3f}, true);
  const FrameDesc frame = down_frame(12.0);
  const auto draw = [&](CapturedFrame& out, u32 passes) {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK(rig.renderer.frame_pass_count() == passes);
    // Where the scene named none or the run named its own, `off` included, a game's move is refused
    // and the picture below is the one it would have been.
    if (!rig.resolved.white_by_scene)
      CHECK_FALSE(rig.renderer.move_white(gfx::DisplayWhite::A, 0.5f));
    REQUIRE_MESSAGE(capture(rig, frame, out), rig.error);
    REQUIRE(out.color.size() > 0);
  };
  const auto same = [](const CapturedFrame& a, const CapturedFrame& b) {
    return a.color.size() == b.color.size() && worst_difference(a, b) == 0;
  };
  CapturedFrame none, off, by_scene, by_run, silenced;
  draw(none, 0);
  {
    const ScopedTunable run("renderer.display.white", "off");
    draw(off, 0);
  }
  CHECK(same(none, off));
  {
    const ScopedTunable run("renderer.display.white", "d55");
    draw(by_run, 1);
  }
  desc.sky->white = scene::SkyWhite::D55;
  draw(by_scene, 1);
  CHECK(same(by_scene, by_run));
  CHECK_FALSE(same(by_scene, none));  // and it is a balance, not nothing twice
  {
    const ScopedTunable run("renderer.display.white", "off");
    draw(silenced, 0);
  }
  CHECK(same(silenced, none));
}

TEST_CASE("white balance: a scene's white moved in play is the load's that began at it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_white_moved");
  const ScopedTunable gi("renderer.gi.mode", "off");
  SceneDesc desc = ground_scene(tmp.native(), Vec3{0.5f, 0.4f, 0.3f}, true);
  const FrameDesc frame = down_frame(12.0);
  // The loads each move is held to: no white, A at half, and the sky's.
  CapturedFrame plain, a_half, sky;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK_FALSE(rig.renderer.move_white(gfx::DisplayWhite::A, 1.0f));  // the scene named none
    REQUIRE_MESSAGE(capture(rig, frame, plain), rig.error);
  }
  desc.sky->white = scene::SkyWhite::A;
  desc.sky->white_degree = 0.5f;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    REQUIRE_MESSAGE(capture(rig, frame, a_half), rig.error);
  }
  desc.sky->white = scene::SkyWhite::Sky;
  desc.sky->white_degree = 1.0f;
  {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    REQUIRE_MESSAGE(capture(rig, frame, sky), rig.error);
  }
  {
    const ScopedTunable run("renderer.display.white", "a");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
    CHECK_FALSE(rig.renderer.move_white(gfx::DisplayWhite::D50, 1.0f));  // the run named its own
  }
  // The scene a game would move: it names D65, the display's own white, and the game does the rest.
  desc.sky->white = scene::SkyWhite::D65;
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, true), rig.error);
  // Three frames at each white, so every frame slot has held the one before it: a slot's stale
  // block would be drawn on the second or the third.
  const auto held = [&](gfx::DisplayWhite white, f32 degree, const CapturedFrame& want) {
    i32 worst = 0;
    CHECK(rig.renderer.move_white(white, degree));
    for (u32 i = 0; i < 3; ++i) {
      CapturedFrame got;
      REQUIRE_MESSAGE(capture(rig, frame, got), rig.error);
      REQUIRE(got.color.size() == want.color.size());
      worst = std::max(worst, worst_difference(got, want));
    }
    return worst;
  };
  CHECK(held(gfx::DisplayWhite::D65, 1.0f, plain) <= 1);  // the linear image's half, as above
  CHECK(held(gfx::DisplayWhite::A, 0.5f, a_half) == 0);
  CHECK(held(gfx::DisplayWhite::Sky, 1.0f, sky) == 0);
  CHECK(held(gfx::DisplayWhite::A, 0.5f, a_half) == 0);  // over the sky's dispatch's words
  CHECK(held(gfx::DisplayWhite::Off, 1.0f, plain) <= 1);
  WhiteBalanceBlock block;
  REQUIRE(rig.renderer.white_balance_state(block));
  CHECK(block.rows[0] == 1.0f);  // off reports the identity
  CHECK(block.rows[1] == 0.0f);
  CHECK(held(gfx::DisplayWhite::Sky, 1.0f, sky) == 0);
  // A degree out of range moves nothing.
  CHECK_FALSE(rig.renderer.move_white(gfx::DisplayWhite::A, 1.5f));
  CHECK_FALSE(rig.renderer.move_white(gfx::DisplayWhite::A, std::nanf("")));
  CapturedFrame still;
  REQUIRE_MESSAGE(capture(rig, frame, still), rig.error);
  CHECK(worst_difference(still, sky) == 0);
  // No move made a pipeline: the sky's was the load's.
  REQUIRE(gfx::first_frame_marked(gpu.device));
  CHECK(gfx::pipeline_late_counts(gpu.device).after_first_frame == 0);
}

TEST_CASE("white balance: the sky's white is the CPU mirror's, and a grey ground is neutral") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("engine_white_sky");
  const ScopedTunable gi("renderer.gi.mode", "off");
  const ScopedTunable white("renderer.display.white", "sky");
  const SceneDesc desc = ground_scene(tmp.native(), Vec3{0.3f, 0.3f, 0.3f}, true);
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device, desc, false), rig.error);
  REQUIRE(rig.renderer.frame_pass_count() == 1);
  for (const f64 hour : {12.0, 18.75}) {
    CapturedFrame picture;
    REQUIRE_MESSAGE(capture(rig, down_frame(hour), picture), rig.error);
    WhiteBalanceBlock block;
    REQUIRE(rig.renderer.white_balance_state(block));
    // The mirror, in double, from the sums the pass read.
    const gfx::SkyFrame& s = block.frame;
    // Each widened by name: Clang and GCC refuse a float promoted to double without one.
    const auto d = [](f32 v) { return static_cast<f64>(v); };
    const f64 sun[4] = {d(s.sun_ground.x), d(s.sun_ground.y), d(s.sun_ground.z), d(s.sun_ground.w)};
    const f64 moon[4] = {d(s.moon_ground.x), d(s.moon_ground.y), d(s.moon_ground.z),
                         d(s.moon_ground.w)};
    const f64 sh0[3] = {d(s.sh[0].x), d(s.sh[0].y), d(s.sh[0].z)};
    const f64 sh1[3] = {d(s.sh[1].x), d(s.sh[1].y), d(s.sh[1].z)};
    const f64 sh6[3] = {d(s.sh[6].x), d(s.sh[6].y), d(s.sh[6].z)};
    f64 card[3];
    gfx::display_sky_card_white(sun, moon, sh0, sh1, sh6, card);
    const gfx::DisplayMat3 m = gfx::white_balance_rec709(card, 1.0);
    f64 worst_white = 0.0;
    for (u32 c = 0; c < 3; ++c) {
      worst_white = std::max(worst_white, std::fabs(static_cast<f64>(block.white[c]) - card[c]) /
                                              std::max(std::fabs(card[c]), 1e-30));
    }
    f64 worst_row = 0.0;
    for (u32 r = 0; r < 3; ++r)
      for (u32 c = 0; c < 3; ++c)
        worst_row =
            std::max(worst_row, std::fabs(static_cast<f64>(block.rows[r * 4 + c]) - m.m[r][c]));
    const Spread spread = channel_spread(picture);
    MESSAGE("hour " << hour << ": white " << card[0] << ", " << card[1] << ", " << card[2]
                    << " (the GPU's within " << worst_white << " relative), matrix within "
                    << worst_row << "; ground mean " << spread.mean[0] << ", " << spread.mean[1]
                    << ", " << spread.mean[2] << ", worst spread " << spread.worst << " codes");
    CHECK(card[1] > 0.0);
    CHECK(worst_white <= 1e-5);
    CHECK(worst_row <= 1e-5);
    CHECK(spread.mean[1] > 20.0);
    CHECK(spread.worst <= 2);
  }
}
