// The light's witnesses ask the soil of a ground drawn as terrain levels (roadmap R317, its second
// leg; docs/experiments/light-in-the-sward.md, "Where the witnesses stop").
//
// A terrain level's tile is drawn through the deformed-vertex pool's terrain stage, so its
// instance is never rigid, and until this leg both witnesses of a light that moves over a still
// surface (R272's `light_follow`, R317's `light_moments`) refused every pixel of it: on G237's
// meadow and in the forest, whose grounds are levels, the switches took nothing on the soil. Here
// the sun's shadows over a still dune field drawn as levels jump at frame `k_jump` (the sun moves
// two hours along its day and holds), the eye held, and the trail at age `a` is the mean
// |accumulated
// - fresh| luma over the pixels whose fresh light changed by over 24 codes at the jump and held
// since; a second renderer draws every frame from a reset. Beside it: a still field under a still
// sun draws the same bytes with either witness on as off.
#include "test_device.h"

#include <core/jobs/job_system.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>
#include <systems/renderer/terrain_time.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      if (!renderer_test::device_profile().empty()) {
        FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << renderer_test::device_profile() << ": " << why);
      }
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
  }
  ~Gpu() { device.destroy(); }
};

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

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;
constexpr u32 k_frames = 32;
constexpr u32 k_jump = 16;
constexpr f64 k_jump_s =
    7200.0;  // two hours of the sun's day: it climbs from 5 degrees to about 25

f64 luma(const Vector<u8>& color, u32 p) {
  return 0.2126 * color[p * 4] + 0.7152 * color[p * 4 + 1] + 0.0722 * color[p * 4 + 2];
}

// terrain_motion_tests.cpp's dune field: 64 m of the default bands at a 20 m wavelength, a metre a
// sample, three years in, drawn as one terrain level whose time-lapse runs at a rate of zero.
SceneDesc dune_scene(const std::string& ddc) {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.terrain.enabled = true;
  desc.terrain.size = 65;
  desc.terrain.extent = 32.0f;
  desc.terrain.seed = 5;
  desc.terrain.dune_height = 2.0f;
  desc.terrain.dune_wavelength = 20.0f;
  desc.terrain.generator = TerrainGenerator::dunes;
  desc.terrain.time_s = 94'608'000.0;
  desc.ddc = ddc;
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  TerrainMotion motion;
  std::string error;

  // A sun 5 degrees up in the east, so the dunes' lee faces stand in shadow, its shadow as the
  // device takes it (rays where it has them, the cascaded maps where it does not), no point lights,
  // no dither; the field still, as levels.
  bool build(const gfx::Device& device, const std::string& ddc, jobs::JobSystem& pool) {
    if (!load_scene(dune_scene(ddc), data, error)) return false;
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::Auto;
    settings.lights = false;
    settings.dither = false;
    settings.time_rate = 0.0;
    settings.time_rate_live = true;  // levels at a rate of zero, as engine-view's ground is
    settings.sun_azimuth_deg = 10.0f;
    settings.sun_elevation_deg = 5.0f;
    resolve_settings(settings, device.features(), &data, resolved);
    if (!resolved.terrain_levels) {
      error = "the field is not drawn as terrain levels";
      return false;
    }
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = k_width;
    rd.height = k_height;
    rd.frames_in_flight = 2;
    if (!renderer.create(device, scene, resolved, rd, &error)) return false;
    // At a rate of zero the field `start` installs is the one every frame draws; nothing is waited
    // for (the case's frames are bounded by its loops alone).
    TimeLapseConfig lapse = time_lapse_config_from_tunables(0.0);
    lapse.wait = false;
    return motion.start(scene, nullptr, lapse, &pool, &error);
  }
};

FrameDesc held_frame(u32 k, bool jump) {
  FrameDesc frame;
  frame.camera.position = absolute(WorldPos::origin(), Vec3{3.0f, 30.0f, 26.0f});
  frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -4.0f});
  frame.camera.znear = 0.5f;
  frame.frame_index = k;
  frame.sky_time_s = jump && k >= k_jump ? k_jump_s : 0.0;
  return frame;
}

struct Flight {
  f64 age[k_frames - k_jump] = {};  // codes, a = 0 the frame of the jump
  u32 pixels = 0;                   // pixels whose fresh light changed at the jump and held
  u64 witnessed = 0;                // the census's pixels the witnesses took, over the flight
  u32 still_frames = 0;             // frames whose levels were last frame's (`terrain_still`)
  Vector<u8> last;                  // the accumulated renderer's last frame
  bool ok = false;
  std::string error;
};

// `jump`: the sun moves at `k_jump`; otherwise it holds and only the accumulated renderer flies.
Flight fly(const gfx::Device& device, const std::string& root, bool jump) {
  Flight out;
  jobs::JobSystem pool(jobs::JobSystemConfig{.performance_workers = 2, .pin_threads = false});
  Rig accumulated;
  Rig fresh;
  if (!accumulated.build(device, root + "/a", pool) ||
      (jump && !fresh.build(device, root + "/b", pool))) {
    out.error = accumulated.error + fresh.error;
    return out;
  }
  const u32 n = k_width * k_height;
  CaptureChannels channels;
  CapturedFrame shot;
  CapturedFrame drawn;
  Vector<f64> before(n, 0.0);
  Vector<f64> after(n, 0.0);
  Vector<u8> held(n, 1);    // the fresh light stayed as it was at the jump since
  Vector<u8> steady(n, 1);  // and as it was before the jump for the eight frames before it
  Vector<Vector<f64>> recent(8, Vector<f64>(n, 0.0));
  Vector<Vector<f64>> apart(k_frames - k_jump, Vector<f64>(n, 0.0));
  for (u32 k = 0; k < k_frames; ++k) {
    accumulated.motion.frame(1.0 / 60.0);
    FrameDesc a = held_frame(k, jump);
    a.history_reset = k == 0;
    if (!accumulated.renderer.capture(a, channels, shot, &accumulated.error)) {
      out.error = accumulated.error;
      return out;
    }
    out.witnessed += accumulated.renderer.stats().last.history_witnessed;
    if (accumulated.scene.terrain_still()) ++out.still_frames;
    if (!jump) continue;
    fresh.motion.frame(1.0 / 60.0);
    FrameDesc b = held_frame(k, jump);
    b.history_reset = true;
    if (!fresh.renderer.capture(b, channels, drawn, &fresh.error)) {
      out.error = fresh.error;
      return out;
    }
    for (u32 p = 0; p < n; ++p) {
      const f64 y = luma(drawn.color, p);
      if (k + 8 >= k_jump && k < k_jump) recent[k + 8 - k_jump][p] = y;
      if (k + 1 == k_jump) before[p] = y;
      if (k == k_jump) after[p] = y;
      if (k >= k_jump) {
        held[p] = held[p] != 0 && std::abs(y - after[p]) < 8.0 ? 1 : 0;
        apart[k - k_jump][p] = std::abs(luma(shot.color, p) - y);
      }
    }
  }
  accumulated.motion.finish();
  if (jump) fresh.motion.finish();
  for (u32 p = 0; p < n; ++p) {
    for (u32 j = 0; j < 8; ++j)
      steady[p] = steady[p] != 0 && std::abs(recent[j][p] - before[p]) < 8.0 ? 1 : 0;
    if (!jump || std::abs(after[p] - before[p]) <= 24.0 || held[p] == 0 || steady[p] == 0) continue;
    ++out.pixels;
    for (u32 a = 0; a < k_frames - k_jump; ++a)
      out.age[a] += apart[a][p];
  }
  for (u32 a = 0; a < k_frames - k_jump; ++a)
    out.age[a] = out.pixels > 0 ? out.age[a] / out.pixels : 0.0;
  out.last = std::move(shot.color);
  out.ok = true;
  return out;
}

void report(const char* what, const Flight& f) {
  MESSAGE(std::string(what) << ": " << f.pixels
                            << " px changed at the jump; trail at 0, 1, 2, 4, 8, 15 frames: "
                            << f.age[0] << ", " << f.age[1] << ", " << f.age[2] << ", " << f.age[4]
                            << ", " << f.age[8] << ", " << f.age[15] << "; the witnesses took "
                            << f.witnessed << "; still frames " << f.still_frames << " of "
                            << k_frames);
}

u32 differing(const Vector<u8>& a, const Vector<u8>& b) {
  u32 count = 0;
  for (u32 i = 0; i < a.size() && i < b.size(); ++i)
    count += a[i] != b[i] ? 1u : 0u;
  return count + static_cast<u32>(a.size() > b.size() ? a.size() - b.size() : b.size() - a.size());
}

}  // namespace

TEST_CASE("light trails: the witnesses ask a still terrain drawn as levels") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_light_terrain");
  REQUIRE(tmp.ok());
  const std::string root = tmp.native().generic_string();
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  ScopedTunable census("renderer.reconstruction.census", "true");
  Flight off;
  Flight clip;
  Flight moments;
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "off");
    off = fly(gpu.device, root + "/off", true);
  }
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
    clip = fly(gpu.device, root + "/clip", true);
  }
  {
    ScopedTunable sigma("renderer.reconstruction.light_moments", "3");
    moments = fly(gpu.device, root + "/moments", true);
  }
  REQUIRE_MESSAGE(off.ok, off.error);
  REQUIRE_MESSAGE(clip.ok, clip.error);
  REQUIRE_MESSAGE(moments.ok, moments.error);
  report("off", off);
  report("clip (R272)", clip);
  report("moments 3 (R317)", moments);
  // The fixture's premises: a field that stands still after its first frame, shadows that move
  // over it at the jump, and a trail main's rule leaves.
  CHECK(off.still_frames + 2 >= k_frames);
  REQUIRE(off.pixels > 200u);
  CHECK(off.witnessed == 0u);
  CHECK(off.age[1] > 10.0);
  // Both witnesses now ask the field's pixels, and take the jump.
  CHECK(clip.witnessed > 0u);
  CHECK(moments.witnessed > 0u);
  CHECK(clip.age[1] < 0.5 * off.age[1]);
  CHECK(moments.age[1] < 0.5 * off.age[1]);
  for (u32 a = 1; a < k_frames - k_jump; ++a) {
    CAPTURE(a);
    CHECK(moments.age[a] <= off.age[a] + 0.05);
  }
}

TEST_CASE("light trails: a still terrain drawn as levels draws the same with the witnesses on") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const test::TempDir tmp("renderer_light_terrain_still");
  REQUIRE(tmp.ok());
  const std::string root = tmp.native().generic_string();
  ScopedTunable mode("renderer.reconstruction.accumulation", "on");
  ScopedTunable census("renderer.reconstruction.census", "true");
  Flight off;
  Flight clip;
  Flight moments;
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "off");
    off = fly(gpu.device, root + "/off", false);
  }
  {
    ScopedTunable follow("renderer.reconstruction.light_follow", "clip");
    clip = fly(gpu.device, root + "/clip", false);
  }
  {
    ScopedTunable sigma("renderer.reconstruction.light_moments", "3");
    moments = fly(gpu.device, root + "/moments", false);
  }
  REQUIRE_MESSAGE(off.ok, off.error);
  REQUIRE_MESSAGE(clip.ok, clip.error);
  REQUIRE_MESSAGE(moments.ok, moments.error);
  report("still, off", off);
  report("still, clip", clip);
  report("still, moments 3", moments);
  CHECK(off.still_frames + 2 >= k_frames);
  REQUIRE(off.last.size() == k_width * k_height * 4u);
  CHECK(differing(off.last, clip.last) == 0u);
  CHECK(differing(off.last, moments.last) == 0u);
  CHECK(moments.witnessed == 0u);
}
