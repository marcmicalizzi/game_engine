// The surface over a channel's clasts (docs/subsystems/water.md, "The surface over the clasts";
// roadmap W172): the response a current over a bed of clasts gives its surface, against the limits
// of linear potential flow it must keep; its two bounds; the description's two fields read and
// refused; and the material's packing, which leaves a channel that names no clasts its bytes; on a
// GPU, the brook with and without its bed's clasts.
#include "channel_fixture.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/water/channel.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_two_pi = 6.283185307179586;

// channel_scene_tests.cpp's brook (its closed forms are derived there), with `bed` spliced into
// the block: 0.35 to 0.5 m of water at 2 to 3.2 m/s.
bool write_brook(const std::string& path, const std::string& bed) {
  std::ofstream out(path, std::ios::binary);
  out << R"({
  "format": "engine.scene.v1",
  "name": "channel-relief-test",
  "terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0.6, "dune_wavelength": 12},
  "water": [{"name": "pool", "level_m": 0.2,
    "shape": {"circle": {"center": [3, 0, -6], "radius_m": 4}}, "wind_follow": false,
    "wave_amplitude_m": 0}],
  "water_channels": [{"name": "brook",
    "points": [[-12, 2.0, 4], [0, 1.8, 4], [12, 1.0, 4]],
    "width_m": [3, 3, 2.74], "depth_m": [0.5, 0.4755, 0.35], "slope": [0.017, 0.03, 0.067],
    "discharge_m3s": [3.08, 3.08, 3.08], "speed_mps": [2.053, 2.159, 3.213],
    "froude": [0.927, 1.0, 1.734], "wet_left_m": [1.5, 1.5, 1.37],
    "wet_right_m": [1.5, 1.5, 1.37], "flags": [0, 1, 0], "seed": 3)"
      << bed << "}]\n}\n";
  return static_cast<bool>(out);
}

struct Shot {
  CapturedFrame frame;
  u32 channel = ~0u;
};

void shoot(const gfx::Device& device, const std::string& path, const std::string& ddc, Shot& out) {
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = ddc;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value() &&
        data.mesh_info[mesh].water->channel)
      out.channel = i;
  }
  CaptureChannels channels;
  channels.ids = true;
  FrameDesc frame;
  frame.camera.position = WorldPos{-14.0, 8.0, -12.0};
  frame.camera.target = WorldPos{2.0, 0.5, 0.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 10.0;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
}

// channel_scene_tests.cpp's `gpu_here`: a device with 64-bit buffer atomics, or a message.
bool gfx_device_here() {
  gfx::Device probe;
  std::string why;
  if (!probe.create(gfx::DeviceOptions{}, &why)) {
    MESSAGE(std::string("renderer unavailable here: ") + why);
    return false;
  }
  const bool atomics = probe.features().buffer_int64_atomics;
  probe.destroy();
  if (!atomics) MESSAGE(std::string("no 64-bit buffer atomics here"));
  return atomics;
}

// The colour's luma at pixel `p`, 0 to 255 x 3.
u32 luma(const CapturedFrame& f, u32 p) {
  return static_cast<u32>(f.color[p * 4]) + f.color[p * 4 + 1] + f.color[p * 4 + 2];
}

}  // namespace

TEST_CASE("water channel: the clasts' response keeps potential flow's limits") {
  // **The long-wave limit** (kh -> 0): the shallow-water response over a bump, F^2 / (F^2 - 1),
  // with F^2 = U^2 / (g h). At k 0.01 and h 0.1, kh is 1e-3, so cosh and sinh / kh differ from 1
  // by under 1e-6 and the tension's share of G by 7.3e-5 * 1e-4 / 9.81 < 1e-9: 1e-4 is loose.
  {
    const f64 h = 0.1, u = 0.5, k = 0.01;
    const f64 f2 = u * u / (water::k_gravity * h);
    const f64 expected = f2 / (1.0 - f2);  // |F^2 / (F^2 - 1)|, subcritical
    CHECK(water::channel_clast_response(k, h, u) == doctest::Approx(expected).epsilon(1e-4));
  }
  // **Still water stands no wave**: with no current the denominator is G sinh kh / 1e-6.
  CHECK(water::channel_clast_response(k_two_pi / 0.2, 0.1, 0.0) < 1e-6);
  // **A pool's metre hides its stones**: kh is 31 (held at 20), the response e^-20 of a riffle's.
  CHECK(water::channel_clast_response(k_two_pi / 0.2, 1.0, 0.5) < 1e-6);
  // **A riffle carries them**: 10 cm of water at 1 m/s over clasts 10 cm across (the field's
  // wavelength twice that): cosh pi - (G / k U^2) sinh pi = 11.59 - 0.3146 * 11.55 = 7.96, so the
  // surface keeps 0.126 of the bed's relief.
  {
    const f64 k = k_two_pi / 0.2;
    const f64 g_eff = water::k_gravity + water::k_water_surface_tension / water::k_water_density *
                                             k * k;
    const f64 kh = k * 0.1;
    const f64 expected = 1.0 / (std::cosh(kh) - g_eff / k * std::sinh(kh));
    CHECK(water::channel_clast_response(k, 0.1, 1.0) == doctest::Approx(expected).epsilon(1e-12));
    CHECK(expected == doctest::Approx(0.126).epsilon(0.01));
  }
  // **The pole is the current's stationary wave**: at U^2 = G tanh(kh) / k the denominator is 0,
  // and the amplitude is the steepness bound's, never the 1e6 the response is held at.
  {
    const f64 k = k_two_pi / 0.2, h = 0.1;
    const f64 g_eff = water::k_gravity + water::k_water_surface_tension / water::k_water_density *
                                             k * k;
    const f64 u = std::sqrt(g_eff * std::tanh(k * h) / k);
    CHECK(water::channel_clast_response(k, h, u) > 1e3);
    CHECK(water::channel_clast_amplitude_m(0.03, k, h, u) ==
          doctest::Approx(water::k_channel_wave_steepness / k).epsilon(1e-12));
  }
  // **The minimum phase speed** the stationary wave needs, (4 g sigma / rho)^(1/4): the
  // constants' 0.2311 m/s against the published 0.23 for an air-water interface.
  const f64 c_min = std::pow(4.0 * water::k_gravity * water::k_water_surface_tension /
                                 water::k_water_density,
                             0.25);
  CHECK(c_min == doctest::Approx(0.23).epsilon(0.01));
  // **Never more than a quarter of the depth**: 2 cm of water over the same clasts at 1 m/s, where
  // the response is near 1 (the water mantles the stones), keeps 5 mm.
  CHECK(water::channel_clast_amplitude_m(0.03, k_two_pi / 0.2, 0.02, 1.0) <=
        water::k_channel_relief_depth_share * 0.02 + 1e-15);
}

TEST_CASE("water channel: the bed's clasts are both named or neither, and never negative") {
  water::Channel out;
  std::string why;
  scene::WaterChannel named = channel_fixture::step();
  named.bed_sigma_m = 0.03f;
  named.bed_grain_m = 0.1f;
  CHECK_MESSAGE(water::read_channel(named, out, &why), why);
  scene::WaterChannel plain = channel_fixture::step();
  CHECK(plain.bed_sigma_m == 0.0f);
  CHECK(plain.bed_grain_m == 0.0f);
  CHECK_MESSAGE(water::read_channel(plain, out, &why), why);
  const auto refused = [&](scene::WaterChannel c, const char* says) {
    std::string sentence;
    CHECK_FALSE(water::read_channel(c, out, &sentence));
    CHECK_MESSAGE(sentence.find(says) != std::string::npos, sentence);
  };
  scene::WaterChannel half = channel_fixture::step();
  half.bed_sigma_m = 0.03f;
  refused(half, "a bed's clasts need both");
  scene::WaterChannel negative = channel_fixture::step();
  negative.bed_sigma_m = -0.01f;
  negative.bed_grain_m = 0.1f;
  refused(negative, "must not be negative");
}

TEST_CASE("water channel: a bed's clasts mark only a channel's water, and none keeps its bytes") {
  gfx::WaterShading shading;
  gfx::ResolveMaterial channel{};
  gfx::set_water_material(channel, shading);
  channel.flags |= gfx::k_material_water_channel;
  const gfx::ResolveMaterial before = channel;
  // No clasts, or half of them: refused, and the bytes are today's.
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.0f, 0.0f));
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.03f, 0.0f));
  CHECK_FALSE(gfx::set_water_channel_relief(channel, 0.0f, 0.1f));
  CHECK(std::memcmp(&channel, &before, sizeof(channel)) == 0);
  // A body's water is not a channel's: its amplitude and wavelength are its waves'.
  gfx::ResolveMaterial body{};
  gfx::set_water_material(body, shading);
  const gfx::ResolveMaterial body_before = body;
  CHECK_FALSE(gfx::set_water_channel_relief(body, 0.03f, 0.1f));
  CHECK(std::memcmp(&body, &body_before, sizeof(body)) == 0);
  // Both: the bit, and the two numbers where the branch reads them.
  CHECK(gfx::set_water_channel_relief(channel, 0.03f, 0.1f));
  CHECK((channel.flags & gfx::k_material_water_relief) != 0);
  CHECK(channel.uv_offset.x == 0.03f);
  CHECK(channel.uv_offset.y == 0.1f);
  CHECK((gfx::k_material_water_relief & gfx::k_material_common_flags) == 0);
}

TEST_CASE("water channel: a bed's clasts break the brook's surface and nothing else") {
  if (!gfx_device_here()) return;
  const test::TempDir tmp("water_channel_relief");
  const std::string plain = tmp.file("plain.json");
  const std::string zero = tmp.file("zero.json");
  const std::string boulders = tmp.file("boulders.json");
  REQUIRE(write_brook(plain, ""));
  REQUIRE(write_brook(zero, R"(, "bed_sigma_m": 0, "bed_grain_m": 0)"));
  // A boulder bed: clasts half a metre across, 15 cm rms. Under the brook's 0.35 to 0.5 m at 2.4
  // to 3.7 m/s at the surface, the first octave (k = 2 pi / 1 m) keeps 0.118 of the bed at the
  // head (cosh 3.14 - 0.271 sinh 3.14 = 8.47): 1.8 cm, an rms slope near 0.11, beside the
  // detail's 0.005; 10 cm clasts there would keep 4e-5 (kh 11 to 16), which is why the bed is
  // boulders.
  REQUIRE(write_brook(boulders, R"(, "bed_sigma_m": 0.15, "bed_grain_m": 0.5)"));
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  Shot shots[3];
  shoot(device, plain, tmp.file("ddc"), shots[0]);
  shoot(device, zero, tmp.file("ddc"), shots[1]);
  shoot(device, boulders, tmp.file("ddc"), shots[2]);
  device.destroy();
  const CapturedFrame& a = shots[0].frame;
  REQUIRE(shots[0].channel != ~0u);
  REQUIRE(a.color.size() == shots[1].frame.color.size());
  REQUIRE(a.color.size() == shots[2].frame.color.size());
  // **Off is today**: a block that names its clasts as zero is the block that names none, byte
  // for byte (the reader, the packing and the branch all take 0 as none).
  CHECK(std::equal(a.color.begin(), a.color.end(), shots[1].frame.color.begin()));
  // **On**: the channel's pixels move and no other pixel does (a channel's sheet casts no shadow
  // and stops no ray, S108; nothing else reads its material's two slots). And the surface is
  // broken: the summed difference in luma between horizontal neighbours that are both the
  // channel's grows, since a mirror of the sky is smooth from pixel to pixel and a relief of 0.11
  // rms slope sends each pixel's reflection to another part of the sky and the banks.
  const CapturedFrame& b = shots[2].frame;
  const u32 pixels = a.width * a.height;
  u32 channel = 0;
  u32 moved = 0;
  u32 moved_elsewhere = 0;
  u64 rough_off = 0;
  u64 rough_on = 0;
  for (u32 p = 0; p < pixels; ++p) {
    const bool own = a.ids[p * k_id_words] == shots[0].channel;
    channel += own ? 1u : 0u;
    bool same = true;
    for (u32 c = 0; c < 4; ++c) same = same && a.color[p * 4 + c] == b.color[p * 4 + c];
    if (!same) {
      if (own) {
        ++moved;
      } else {
        ++moved_elsewhere;
      }
    }
    const bool right = (p % a.width) + 1 < a.width;
    if (own && right && a.ids[(p + 1) * k_id_words] == shots[0].channel) {
      const u32 la = luma(a, p), la1 = luma(a, p + 1);
      const u32 lb = luma(b, p), lb1 = luma(b, p + 1);
      rough_off += la > la1 ? la - la1 : la1 - la;
      rough_on += lb > lb1 ? lb - lb1 : lb1 - lb;
    }
  }
  MESSAGE(std::string("channel pixels ") + std::to_string(channel) + ", moved " +
          std::to_string(moved) + ", elsewhere " + std::to_string(moved_elsewhere) +
          ", neighbour luma off " + std::to_string(rough_off) + " on " +
          std::to_string(rough_on));
  CHECK(channel > 500u);
  CHECK(moved > channel / 4);
  CHECK(moved_elsewhere == 0u);
  CHECK(rough_on > rough_off);
  if (moved_elsewhere != 0u || moved <= channel / 4 || rough_on <= rough_off) {
    tmp.keep();
    CaptureFiles files;
    std::string why;
    (void)write_capture(tmp.path(), "plain", a, files, why);
    (void)write_capture(tmp.path(), "boulders", b, files, why);
  }
}