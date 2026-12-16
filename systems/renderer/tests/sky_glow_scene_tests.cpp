// A lit region's glow through the renderer (W350; renderer.md, "A city's glow"; sky.md, "A city's
// glow"): the switch's elevation found on the sky mirror and held to domain/sky's constant, a sky
// with no glow that makes no glow buffer, pipeline or pass, a declared glow whose lamps are off
// drawing the bytes of none, and one whose lamps are on lifting the night's sky, through a held
// renderer as through fresh ones. Every scene is the case's own: the built-in heightfield under the
// erg's sky, with and without a glow block.

#include "sky_reference.h"
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/sky.h>
#include <domain/sky/sky.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sky.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <optional>
#include <string>

using namespace engine;
using namespace engine::renderer;
namespace sref = engine::sky_ref;

namespace {

constexpr f64 k_pi64 = 3.14159265358979323846;

// The mirror's clear sky at a turbidity of 2, the scene schema's default (sky.md, "The air"), the
// sun at `sun_el` degrees, no moon: domain/gfx's sky_glow_tests.cpp builds the same air.
gfx::SkyParams clear_air(f64 sun_el) {
  gfx::SkyParams p;
  p.rayleigh = Vec4{5.802e-3f, 13.558e-3f, 33.1e-3f, 8.0f};
  const f32 ext = static_cast<f32>(1.0 * 13.558e-3 * 8.0 / 1.2);
  const Vec3 mie_ext{ext * 0.8440f, ext, ext * 1.1954f};
  p.mie_extinction = Vec4{mie_ext.x, mie_ext.y, mie_ext.z, 0.76f};
  p.mie_scattering = Vec4{mie_ext.x * 0.9f, mie_ext.y * 0.9f, mie_ext.z * 0.9f, 1.2f};
  p.ozone = Vec4{0.650e-3f, 1.881e-3f, 0.085e-3f, 25.0f};
  p.radii = Vec4{6360.0f, 6460.0f, 15.0f, 0.0f};
  p.ground_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  p.local_albedo = Vec4{0.3f, 0.3f, 0.3f, 0.0f};
  const f64 el = sun_el * k_pi64 / 180.0;
  p.sun = Vec4{static_cast<f32>(std::cos(el)), static_cast<f32>(std::sin(el)), 0.0f, 4.65e-3f};
  p.sun_illuminance = Vec4{1.0f, 1.0f, 1.0f, 0.0f};
  p.moon = Vec4{0.0f, -1.0f, 0.0f, 4.52e-3f};
  p.camera = Vec4{0.0f, 1.7f, 0.0f, gfx::k_sky_min_altitude_km};
  p.celestial_x = Vec4{1.0f, 0.0f, 0.0f, 0.0f};
  p.celestial_y = Vec4{0.0f, 1.0f, 0.0f, 0.0f};
  p.celestial_z = Vec4{0.0f, 0.0f, 1.0f, 0.0f};
  p.exposure = Vec4{gfx::k_sky_exposure_auto, 0.0f, 10.0f, 0.5f};
  p.flags = gfx::k_sky_sun_disc;
  p.view_count = 1;
  return p;
}

// The horizontal illuminance on level ground, lux: the sun's light through the air on the level
// and the sky's integrated with the cosine over the hemisphere. The mirror's frame keeps the
// ground's radiance, the local albedo (grey 0.3 here) over pi times exactly that light; the meter's
// `lux` is not it, since it takes pi times the dome's mean radiance in place of the sky's term.
f64 level_lux(f64 sun_el) {
  const sref::Sky s = sref::from_params(clear_air(sun_el));
  const sref::Tables t = sref::build_tables(s);
  const sref::Frame f = sref::frame(s, t);
  return 128000.0 * brdf_ref::luminance(f.ground) * k_pi64 / 0.3;
}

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

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneDesc& desc, const RenderSettings& settings) {
    if (!load_scene(desc, data, error)) return false;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      error = unavailable_reason(availability, device);
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = 96;
    rd.height = 54;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// The erg's calendar at the new moon, so a midnight is moonless, with or without a city's glow:
// Berlin's measured 11.3 mcd/m^2 at the zenith and the block's defaults for the rest.
scene::Sky night_sky(bool glow) {
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.moon_age_days = 0.0f;
  entry.turbidity = 2.0f;
  entry.ground_albedo = 0.3f;
  if (glow) {
    scene::SkyGlow g;
    g.zenith_mcd_m2 = 11.3f;
    entry.glow = g;
  }
  return entry;
}

SceneDesc hills(const scene::Sky& sky) {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  desc.sky = sky;
  return desc;
}

Camera looking_up() {
  Camera camera;
  const Vec3 eye{0.0f, 20.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{1.0f, 1.2f, 0.3f});
  camera.position = absolute(WorldPos::origin(), eye);
  camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  camera.fov_y = 70.0f * 3.14159265f / 180.0f;
  camera.znear = 0.05f;
  return camera;
}

struct Shot {
  SkyStats sky;
  f32 glow_on = 0.0f;
  CapturedFrame shot;
};

Shot draw(Rig& rig, f64 hour) {
  FrameDesc frame;
  frame.camera = looking_up();
  frame.sky_time_s = hour * 3600.0;
  Shot out;
  REQUIRE_MESSAGE(rig.renderer.capture(frame, CaptureChannels{}, out.shot, &rig.error), rig.error);
  out.sky = rig.renderer.stats().sky;
  out.glow_on = rig.renderer.frame_sky().state.glow_on;
  return out;
}

bool same_bits(f32 a, f32 b) { return std::memcmp(&a, &b, sizeof(f32)) == 0; }

bool same_frame(const Shot& a, const Shot& b) {
  const bool meter = same_bits(a.sky.lux, b.sky.lux) && same_bits(a.sky.sky_lux, b.sky.sky_lux) &&
                     same_bits(a.sky.ev100, b.sky.ev100);
  const usize n = a.shot.color.size();
  const bool bytes =
      n == b.shot.color.size() && std::memcmp(a.shot.color.data(), b.shot.color.data(), n) == 0;
  return meter && bytes;
}

}  // namespace

TEST_CASE("sky glow scene: the lamps switch at the clear sky's 16 lux on the level") {
  // domain/sky's constant is read, never copied: the provider switches by it, and this case finds
  // on the mirror the elevation at which the sun's light and the clear sky's on level ground come
  // to 16 lux, by bisection between the horizon and 10 degrees down (twelve halvings, a quarter of
  // a hundredth of a degree), and holds the constant to it within 0.05 degrees. Red until the build
  // writes the elevation it prints into domain/sky's sky.h, where -4 is marked a stand-in.
  f64 above = 0.0;
  f64 below = -10.0;
  const f64 lux = engine::sky::k_glow_switch_lux;
  const f64 pinned = engine::sky::k_glow_switch_elevation_deg;
  REQUIRE(level_lux(above) > lux);
  REQUIRE(level_lux(below) < lux);
  for (u32 i = 0; i < 12; ++i) {
    const f64 mid = 0.5 * (above + below);
    if (level_lux(mid) > lux) {
      above = mid;
    } else {
      below = mid;
    }
  }
  const f64 found = 0.5 * (above + below);
  MESSAGE(lux << " lux on the level at a sun elevation of " << found
              << " degrees; domain/sky holds " << pinned);
  CHECK(std::fabs(found - pinned) < 0.05);
}

TEST_CASE("sky glow scene: a sky with no glow makes no glow table, pipeline or pass") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  Rig none;
  REQUIRE_MESSAGE(none.build(gpu.device, hills(night_sky(false)), settings), none.error);
  const SkyPass& sky_pass = none.renderer.sky();
  REQUIRE(sky_pass.active());
  CHECK_FALSE(sky_pass.has_glow());
  CHECK_FALSE(sky_pass.glow.buffer.valid());
  CHECK_FALSE(sky_pass.glow_transfer_pipeline.pipeline.valid());
  CHECK_FALSE(sky_pass.glow_pipeline.pipeline.valid());
  // Its frames push no glow: midnight with no glow block is on no share.
  const Shot night = draw(none, 24.0);
  CHECK(night.glow_on == 0.0f);
  Rig lit;
  REQUIRE_MESSAGE(lit.build(gpu.device, hills(night_sky(true)), settings), lit.error);
  CHECK(lit.renderer.sky().has_glow());
  CHECK(lit.renderer.sky().glow.buffer.valid());
  CHECK(lit.renderer.sky().glow_pipeline.pipeline.valid());
}

TEST_CASE("sky glow scene: a glow whose lamps are off draws the bytes of a sky with none") {
  // The afternoon: the declared glow's on-share is 0, so its frame pushes zeros and records no glow
  // pass, and the picture and the meter are a sky without the block's, to the byte and the bit.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  Rig none;
  REQUIRE_MESSAGE(none.build(gpu.device, hills(night_sky(false)), settings), none.error);
  Rig lit;
  REQUIRE_MESSAGE(lit.build(gpu.device, hills(night_sky(true)), settings), lit.error);
  const Shot a = draw(none, 15.5);
  const Shot b = draw(lit, 15.5);
  CHECK(b.glow_on == 0.0f);
  const bool same = same_frame(a, b);
  CHECK(same);
}

TEST_CASE("sky glow scene: a glow at night lifts the sky, held or fresh alike") {
  // Midnight at the new moon: the lamps are fully on, so the sky's light on the level rises over
  // the same sky without the block. One renderer then draws midnight, the afternoon (lamps off)
  // and midnight again; each is held to a fresh renderer's frame, colour and meter, so a glow left
  // out of the tables' key, a transfer not kept from the first frame, or rows not rebuilt when the
  // lamps come back would show here.
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  Rig none;
  REQUIRE_MESSAGE(none.build(gpu.device, hills(night_sky(false)), settings), none.error);
  const Shot dark = draw(none, 24.0);
  Rig held;
  REQUIRE_MESSAGE(held.build(gpu.device, hills(night_sky(true)), settings), held.error);
  const f64 hours[3] = {24.0, 15.5, 24.0};
  for (const f64 hour : hours) {
    CAPTURE(hour);
    const Shot drawn = draw(held, hour);
    Rig fresh;
    REQUIRE_MESSAGE(fresh.build(gpu.device, hills(night_sky(true)), settings), fresh.error);
    const Shot alone = draw(fresh, hour);
    const bool same = same_frame(drawn, alone);
    CHECK(same);
    if (hour > 20.0) {
      CHECK(drawn.glow_on == 1.0f);
      MESSAGE("midnight: the sky's meter " << drawn.sky.sky_lux << " lux with the glow, "
                                           << dark.sky.sky_lux << " without");
      CHECK(drawn.sky.sky_lux > dark.sky.sky_lux);
    }
  }
}
