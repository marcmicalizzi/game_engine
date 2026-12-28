// The surface over a channel's clasts (docs/subsystems/water.md, "The surface over the clasts";
// roadmap W172): the response a current over a bed of clasts gives its surface, against the limits
// of linear potential flow it must keep; its two bounds; the description's two fields read and
// refused; the material's packing, which leaves a material given no relief its bytes; and the bed a
// channel takes when its scene names none (`gfx::water_channel_bed`); on a GPU, a riffle 12 cm deep
// over flat ground with a smooth bed, with no bed named, and with its bed's clasts.
#include "channel_fixture.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>
#include <systems/water/channel.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>
#if __has_include(<shaders/clast_probe.spv.h>)
#include <shaders/clast_probe.spv.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f64 k_full_turn = 6.283185307179586;

// **The riffle**, with `bed` spliced into its block: a uniform reach, every number a closed form of
// steady flow in a rectangular section at Manning's n 0.04 (as channel_scene_tests.cpp's brook
// is): 12 cm of normal depth in 3 m on a slope of 0.015, 25 x 0.12^(2/3) x 0.015^(1/2) = 0.745
// m/s, Froude 0.687 (under the standing waves' window), 0.268 m3/s. At the thalweg the vertical's
// mean is 0.9 of that, 0.671 m/s: the wave that stands is 0.29 m long and, over a gravel bed of 4
// cm rms decorrelating over 8 cm, held to the steepness bound, 5.5 mm, an rms slope of 0.085
// beside the detail's 0.005. **The depth the branch reads is the channel's depth map's**, the
// level less the ground the scene draws (`build_channel_depth_map`), not the solve's `depth_m`;
// so the reach lies over flat ground, each point's level 12 cm over the ground under it as the
// field gives it (`flat_ground`), and the case holds the map to that before it looks. (Until
// 2026-12-19 the riffle stood at channel_scene_tests.cpp's brook's levels, 1 to 2 m over the
// dunes: the branch read water metres deep, over which the same clasts stand a wave of ka 1e-3 to
// 5e-6, and only the sheet's outermost row, where the map falls to 0, moved.) The slope stays the
// description's, from which the speed and the Froude number follow; the level falls only by the
// field's millimetres.
constexpr u32 k_riffle_points = 5;
constexpr f64 k_riffle_x[k_riffle_points] = {-6.0, -3.0, 0.0, 3.0, 6.0};
constexpr f64 k_riffle_z = 4.0;
constexpr f64 k_riffle_depth = 0.12;  // the block's depth_m, at every point
// The flat field (wet_ground_scene_tests.cpp's): `default_bands` keeps a centimetre of dune where
// the height is 0, so the field's height is read, never taken as 0.
constexpr const char* k_flat_terrain =
    R"("terrain": {"size": 65, "extent": 32, "seed": 4, "dune_height": 0})";

// The field's height under each of the riffle's points: the surface the reader builds the
// channel's depth map from (`TerrainSampler::provider().view()`, scene_water.cpp), read from a
// scene that names the field alone.
void flat_ground(const test::TempDir& tmp, f64 (&ground)[k_riffle_points]) {
  const std::string path = tmp.file("ground.json");
  {
    std::ofstream out(path, std::ios::binary);
    out << "{\n  \"format\": \"engine.scene.v1\",\n  \"name\": \"channel-relief-ground\",\n  "
        << k_flat_terrain << "\n}\n";
    REQUIRE(static_cast<bool>(out));
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  const TerrainSampler sampler(desc.terrain);
  REQUIRE_MESSAGE(sampler.ok(), sampler.error());
  const scene_gen::Ground field = sampler.provider().view();
  for (u32 i = 0; i < k_riffle_points; ++i)
    ground[i] = field.surface(WorldPos{k_riffle_x[i], 0.0, k_riffle_z});
}

bool write_brook(const std::string& path, const std::string& bed,
                 const f64 (&ground)[k_riffle_points]) {
  std::ofstream out(path, std::ios::binary);
  out.precision(17);
  out << "{\n  \"format\": \"engine.scene.v1\",\n  \"name\": \"channel-relief-test\",\n  "
      << k_flat_terrain << ",\n  \"water_channels\": [{\"name\": \"riffle\",\n    \"points\": [";
  for (u32 i = 0; i < k_riffle_points; ++i)
    out << (i > 0 ? ", [" : "[") << k_riffle_x[i] << ", " << (ground[i] + k_riffle_depth) << ", "
        << k_riffle_z << "]";
  out << R"(],
    "width_m": [3, 3, 3, 3, 3], "depth_m": [0.12, 0.12, 0.12, 0.12, 0.12],
    "slope": [0.015, 0.015, 0.015, 0.015, 0.015],
    "discharge_m3s": [0.2682, 0.2682, 0.2682, 0.2682, 0.2682],
    "speed_mps": [0.745, 0.745, 0.745, 0.745, 0.745],
    "froude": [0.687, 0.687, 0.687, 0.687, 0.687], "wet_left_m": [1.5, 1.5, 1.5, 1.5, 1.5],
    "wet_right_m": [1.5, 1.5, 1.5, 1.5, 1.5], "flags": [0, 0, 0, 0, 0], "seed": 3)"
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
  // **Near enough to see the wave**: the branch fades a layer finer than twice the footprint, the
  // larger of the position's two screen derivatives on the surface's plane (`water_pixel`), into
  // the roughness. A pixel is 2 tan(27.5 deg) / 320 = 3.254e-3 rad of the 55-degree field on the
  // axis (less off it), so on the water (y 0.12) the footprint is about d x 3.254e-3 / sin(e) at a
  // distance d and an elevation e. The sheet is 4 m wide (z 2 to 6: the 3 m wet and 0.5 m under
  // each bank). On the thalweg at x = 0, 7.43 m at 36.1 deg, 0.041 m; at x = 3, 8.01 m at 33.1 deg,
  // 0.048 m; at the far corner in view (x 6, z 2), 10.92 m at 23.6 deg, 0.089 m; at the near edge
  // (z 6), 5.93 m at 47.6 deg, 0.026 m. The wave is about 0.29 m: 7.1, 6.1, 3.3 and 11 footprints,
  // so a layer is kept whole (clamp(lambda / (2 fp) - 1, 0, 1)) wherever it spans four, nearly all
  // the sheet, and about 0.64 of it at that corner. The old eye's footprint was 0.16 to 0.50 m.
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 4.5, 10.0};
  frame.camera.target = WorldPos{0.0, 0.1, 4.0};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 10.0;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
}

// channel_scene_tests.cpp's `gpu_here`: a device with 64-bit buffer atomics, or a message.
bool gfx_device_here() {
  gfx::Device probe;
  std::string why;
  if (!probe.create(gfx::DeviceOptions{}, &why)) {
    MESSAGE("renderer unavailable here: " << why);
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
  CHECK(water::channel_clast_response(k_full_turn / 0.2, 0.1, 0.0) < 1e-6);
  // **A pool's metre hides its stones**: kh is 31 (held at 20), the response e^-20 of a riffle's.
  CHECK(water::channel_clast_response(k_full_turn / 0.2, 1.0, 0.5) < 1e-6);
  // **A riffle carries them**: 10 cm of water at 1 m/s over clasts 10 cm across (the field's
  // wavelength twice that): cosh pi - (G / k U^2) sinh pi = 11.59 - 0.3146 * 11.55 = 7.96, so the
  // surface keeps 0.126 of the bed's relief.
  {
    const f64 k = k_full_turn / 0.2;
    const f64 g_eff =
        water::k_gravity + water::k_water_surface_tension / water::k_water_density * k * k;
    const f64 kh = k * 0.1;
    const f64 expected = 1.0 / (std::cosh(kh) - g_eff / k * std::sinh(kh));
    CHECK(water::channel_clast_response(k, 0.1, 1.0) == doctest::Approx(expected).epsilon(1e-12));
    CHECK(expected == doctest::Approx(0.126).epsilon(0.01));
  }
}

TEST_CASE("water channel: the wave that stands over the clasts, its length and its height") {
  const f64 tension = water::k_water_surface_tension / water::k_water_density;
  // **The riffle** (water.md's worked case): 10 cm of water at a mean 0.8 m/s, Froude 0.81. Its
  // stationary wave is the root of U^2 k = (g + T k^2) tanh(kh): k 13.37 rad/m, 0.47 m long — the
  // depth and the speed's, not the clasts' 10 cm — and it is the response's pole.
  const f64 k = water::channel_stationary_k(0.8, 0.1);
  CHECK(k == doctest::Approx(13.366).epsilon(1e-3));
  const f64 residual = 0.64 * k - (water::k_gravity + tension * k * k) * std::tanh(k * 0.1);
  CHECK(std::fabs(residual) < 1e-9 * 0.64 * k);
  CHECK(water::channel_clast_response(k, 0.1, 0.8) > 1e3);
  // Over a gravel bed of 5 cm rms decorrelating over 10 cm, the octave about k holds 0.456 of
  // the bed's rms (2.28 cm) and the octave's edges respond by 3.43 and 1.32: 5.4 cm, held to the
  // steepness bound, 9.0 mm, an rms slope of 0.085.
  CHECK(water::channel_clast_band_m(k, 0.05, 0.1) == doctest::Approx(0.02281).epsilon(2e-3));
  CHECK(water::channel_clast_amplitude_m(k, 0.05, 0.1, 0.1, 0.8) ==
        doctest::Approx(water::k_channel_wave_steepness / k).epsilon(1e-12));
  // **A run**: 25 cm at 0.6 m/s stands a wave 0.23 m long (kh 6.9) and feels its bed by e^-kh:
  // 0.37 mm, under both bounds, the gain times the band.
  {
    const f64 kr = water::channel_stationary_k(0.6, 0.25);
    CHECK(kr == doctest::Approx(27.40).epsilon(1e-3));
    const f64 a = water::channel_clast_amplitude_m(kr, 0.05, 0.1, 0.25, 0.6);
    CHECK(a == doctest::Approx(3.67e-4).epsilon(0.01));
    CHECK(a < water::k_channel_wave_steepness / kr);
  }
  // **None stands**: under the minimum phase speed (4 g T)^(1/4), 0.2311 m/s with these constants
  // (the published 0.23), at any depth; in the pool's 0.6 m at 0.15 m/s; and at a Froude number of
  // 1 or more, where tanh(kh) / kh < 1 leaves no root along the flow.
  const f64 c_min = std::pow(4.0 * water::k_gravity * tension, 0.25);
  CHECK(water::channel_stationary_k(0.999 * c_min, 1.0) == 0.0);
  CHECK(water::channel_stationary_k(1.001 * c_min, 1.0) > 0.0);
  CHECK(water::channel_stationary_k(0.15, 0.6) == 0.0);
  CHECK(water::channel_stationary_k(1.01 * std::sqrt(water::k_gravity * 0.1), 0.1) == 0.0);
  // Just over the minimum in 30 cm the wave is 2 cm long, its bed 13 wavelengths down: kh is held
  // at 20, so the response is e^-20 of a riffle's, under a micrometre.
  {
    const f64 kc = water::channel_stationary_k(0.235, 0.3);
    CHECK(kc > 250.0);
    CHECK(water::channel_clast_amplitude_m(kc, 0.05, 0.1, 0.3, 0.235) < 1e-6);
  }
  // **The bands tile the bed**: octaves a factor two apart, from 2^-30 to 2^30 of 1 / grain, hold
  // the bed's whole variance.
  {
    f64 sum = 0.0;
    for (int i = -30; i <= 30; ++i) {
      const f64 b = water::channel_clast_band_m(std::ldexp(10.0, i), 1.0, 0.1);
      sum += b * b;
    }
    CHECK(sum == doctest::Approx(1.0).epsilon(1e-6));
  }
  // **Never more than a quarter of the depth**: 10 cm at 0.97 m/s (Froude 0.98) over the same bed
  // at k 3 rad/m (kh 0.3), near the pole: the octave's edges respond by about 36 and 58, which
  // lifts its 1.75 cm of bed far past the 2.5 cm a quarter of the depth allows, and the steepness
  // bound (4 cm) does not bind, so this is the depth's bound alone.
  {
    const f64 kd = 3.0, h = 0.1, u = 0.97;
    const f64 share = water::k_channel_relief_depth_share * h;
    const f64 unbounded = 0.5 *
                          (water::channel_clast_response(kd / std::sqrt(2.0), h, u) +
                           water::channel_clast_response(kd * std::sqrt(2.0), h, u)) *
                          water::channel_clast_band_m(kd, 0.05, 0.1);
    CHECK(unbounded > share);
    CHECK(water::k_channel_wave_steepness / kd > share);
    CHECK(water::channel_clast_amplitude_m(kd, 0.05, 0.1, h, u) == doctest::Approx(share));
  }
}

TEST_CASE("water channel: a bed names both, neither or a grain alone, never a relief alone") {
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
  // A grain with no relief is a smooth bed (W172's default bed: how a scene says none), read.
  scene::WaterChannel smooth = channel_fixture::step();
  smooth.bed_grain_m = 0.1f;
  CHECK_MESSAGE(water::read_channel(smooth, out, &why), why);
}

// **The default bed and the smooth one** (visibility_resolve.h, `gfx::water_channel_bed`; the GPU
// scene's one caller): a channel that names its clasts draws them as named whatever the default; a
// smooth bed (a grain, no relief) leaves the material's bytes as a channel's with no relief, with
// the default bed on or off; a channel that names neither takes the default bed when it is on, the
// relief bit and the two numbers, and with it off keeps its bytes. Held with no device: the
// material's bytes are all the bed gives the resolve.
TEST_CASE("water channel: a channel naming no bed takes the default one, a smooth bed none") {
  gfx::WaterShading shading;
  gfx::ResolveMaterial plain{};
  gfx::set_water_material(plain, shading);
  plain.flags |= gfx::k_material_water_channel;
  const auto material_of = [&](f32 sigma, f32 grain, bool default_bed) {
    gfx::ResolveMaterial m = plain;
    const gfx::WaterChannelBed bed = gfx::water_channel_bed(sigma, grain, default_bed);
    (void)gfx::set_water_channel_relief(m, bed.sigma_m, bed.grain_m);
    return m;
  };
  for (u32 pass = 0; pass < 2; ++pass) {
    const bool default_bed = pass == 1;
    INFO(std::string(default_bed ? "default bed on" : "default bed off"));
    const gfx::ResolveMaterial smooth = material_of(0.0f, 0.1f, default_bed);
    CHECK(std::memcmp(&smooth, &plain, sizeof(plain)) == 0);
    const gfx::ResolveMaterial named = material_of(0.03f, 0.08f, default_bed);
    CHECK((named.flags & gfx::k_material_water_relief) != 0);
    CHECK(named.uv_offset.x == 0.03f);
    CHECK(named.uv_offset.y == 0.08f);
    const gfx::ResolveMaterial none = material_of(0.0f, 0.0f, default_bed);
    const bool relief = (none.flags & gfx::k_material_water_relief) != 0;
    CHECK(relief == default_bed);
    if (default_bed) {
      CHECK(none.uv_offset.x == gfx::k_water_channel_bed_sigma_m);
      CHECK(none.uv_offset.y == gfx::k_water_channel_bed_grain_m);
    } else {
      CHECK(std::memcmp(&none, &plain, sizeof(plain)) == 0);
    }
  }
  // The build's own default, whichever it is, is one of the two passes above.
  const gfx::WaterChannelBed built = gfx::water_channel_bed(0.0f, 0.0f);
  const bool takes_default = built.sigma_m > 0.0f;
  CHECK(takes_default == gfx::k_water_channel_default_bed);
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

TEST_CASE("water channel: the shader's waves over the clasts are their double mirror's") {
#if __has_include(<shaders/clast_probe.spv.h>)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  // depth, mean speed, bed rms, grain: the riffle, the run, the riffle test's thalweg, a shallow
  // near-critical sheet, a pool too slow for any wave, a Froude number over 1, a deep wave just
  // over the minimum phase speed, and a film.
  const Vec4 cases[] = {{0.1f, 0.8f, 0.05f, 0.1f},      {0.25f, 0.6f, 0.05f, 0.1f},
                        {0.12f, 0.6706f, 0.04f, 0.08f}, {0.05f, 0.6f, 0.05f, 0.1f},
                        {0.6f, 0.15f, 0.05f, 0.1f},     {0.1f, 1.0f, 0.05f, 0.1f},
                        {0.3f, 0.235f, 0.05f, 0.1f},    {0.02f, 0.35f, 0.05f, 0.1f}};
  constexpr u32 count = sizeof(cases) / sizeof(cases[0]);
  struct ProbeParams {
    u64 cases = 0;
    u64 out = 0;
    u32 count = 0;
    u32 pad = 0;
  };
  static_assert(sizeof(ProbeParams) == 24);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource b_cases, b_out;
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(cases), k_usage, true, b_cases, &error), error);
  REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(cases), k_usage, true, b_out, &error), error);
  std::memcpy(b_cases.mapped, cases, sizeof(cases));
  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_clast_probe_spirv, shaders::k_clast_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "clast_probe_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);
  ProbeParams params;
  params.cases = b_cases.address;
  params.out = b_out.address;
  params.count = count;
  REQUIRE_MESSAGE(gfx::submit_immediate(
                      device,
                      [&](gfx::CommandList cb) {
                        cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                        cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                          sizeof(params), &params);
                        cb.dispatch(1, 1, 1);
                      },
                      &error),
                  error);
  // The shader in float against the mirror in double, from the same float inputs. The tolerances
  // are float's over the operations each takes: the root's Newton steps, two atans, and a
  // response whose cosh and sinh cancel to 1 part in 40 at most (kh held at 20).
  const auto* out = static_cast<const Vec4*>(b_out.mapped);
  const auto near = [](f64 gpu, f64 cpu, f64 rel, f64 abs) {
    return std::fabs(gpu - cpu) <= rel * std::fabs(cpu) + abs;
  };
  u32 standing = 0;
  for (u32 i = 0; i < count; ++i) {
    const f64 h = static_cast<f64>(cases[i].x);
    const f64 u = static_cast<f64>(cases[i].y);
    const f64 sigma = static_cast<f64>(cases[i].z);
    const f64 grain = static_cast<f64>(cases[i].w);
    const Vec4 g = out[i];
    const f64 k = water::channel_stationary_k(u, h);
    CHECK_MESSAGE(near(static_cast<f64>(g.x), k, 1e-4, 1e-6), "case " << i << ": k " << g.x);
    if (!(k > 0.0)) continue;
    ++standing;
    CHECK_MESSAGE(
        near(static_cast<f64>(g.y), water::channel_clast_band_m(k, sigma, grain), 1e-4, 1e-9),
        "case " << i << ": band");
    CHECK_MESSAGE(near(static_cast<f64>(g.z),
                       water::channel_clast_response(k / std::sqrt(2.0), h, u), 3e-3, 1e-9),
                  "case " << i << ": response");
    CHECK_MESSAGE(near(static_cast<f64>(g.w), water::channel_clast_height_m(k, sigma, grain, h, u),
                       3e-3, 1e-7),
                  "case " << i << ": height " << g.w);
  }
  CHECK(standing == 6u);
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  gfx::destroy_buffer(device, b_cases);
  gfx::destroy_buffer(device, b_out);
  device.destroy();
#else
  MESSAGE("no clast probe in this build");
#endif
}

TEST_CASE("water channel: the waves over the clasts fade in above the minimum phase speed") {
  // Through the cut, in steps of 1 mm/s, at 1, 2 and 5 cm of water over the worked riffle's bed:
  // the drawn peak slope k x height never moves by more than 0.015 a step (the fade's own steepest
  // step is under 0.009 at 2 cm), and below the cut it is 0. Without the fade the step at the cut
  // is the full ka of 0.12 at 1 and 2 cm.
  const f64 tension = water::k_water_surface_tension / water::k_water_density;
  const f64 c_min = std::pow(4.0 * water::k_gravity * tension, 0.25);
  CHECK(water::channel_clast_fade(0.999 * c_min) == 0.0);
  CHECK(water::channel_clast_fade(0.8) == doctest::Approx(0.9995).epsilon(1e-3));
  for (const f64 h : {0.01, 0.02, 0.05}) {
    f64 previous = 0.0;
    f64 worst = 0.0;
    for (int i = -10; i <= 80; ++i) {
      const f64 u = c_min + 0.001 * i;
      const f64 k = water::channel_stationary_k(u, h);
      const f64 peak = k > 0.0 ? k * water::channel_clast_height_m(k, 0.05, 0.1, h, u) : 0.0;
      if (i < 0) CHECK(peak == 0.0);
      worst = std::max(worst, std::fabs(peak - previous));
      previous = peak;
    }
    MESSAGE("depth " << h << ": the largest step of slope through the cut " << worst);
    CHECK(worst < 0.015);
  }
}

TEST_CASE("water channel: the waves over the clasts show no triangle and no power of two") {
#if __has_include(<shaders/clast_probe.spv.h>)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  struct ProbeParams {
    u64 cases = 0;
    u64 out = 0;
    u32 count = 0;
    u32 pad = 0;
  };
  gfx::ShaderModuleHandle module = gfx::create_shader_module(
      device, shaders::k_clast_probe_spirv, shaders::k_clast_probe_spirv_size, &error);
  REQUIRE_MESSAGE(module.valid(), error);
  gfx::ComputePipeline pipeline;
  REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module, "relief_probe_main", {},
                                               sizeof(ProbeParams), pipeline, &error),
                  error);
  // One dispatch: three Vec4 a point in, one out.
  const auto relief = [&](const std::vector<Vec4>& in, std::vector<Vec4>& out) {
    const u32 count = static_cast<u32>(in.size() / 3);
    constexpr gfx::BufferUsage k_usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    gfx::BufferResource b_in, b_out;
    REQUIRE_MESSAGE(
        gfx::create_buffer(device, sizeof(Vec4) * in.size(), k_usage, true, b_in, &error), error);
    REQUIRE_MESSAGE(gfx::create_buffer(device, sizeof(Vec4) * count, k_usage, true, b_out, &error),
                    error);
    std::memcpy(b_in.mapped, in.data(), sizeof(Vec4) * in.size());
    ProbeParams params;
    params.cases = b_in.address;
    params.out = b_out.address;
    params.count = count;
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device,
                        [&](gfx::CommandList cb) {
                          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
                          cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0,
                                            sizeof(params), &params);
                          cb.dispatch((count + 63) / 64, 1, 1);
                        },
                        &error),
                    error);
    const auto* o = static_cast<const Vec4*>(b_out.mapped);
    out.assign(o, o + count);
    gfx::destroy_buffer(device, b_in);
    gfx::destroy_buffer(device, b_out);
  };
  const auto slope_gap = [](const Vec4& a, const Vec4& b) {
    const f64 dx = static_cast<f64>(a.x) - static_cast<f64>(b.x);
    const f64 dz = static_cast<f64>(a.y) - static_cast<f64>(b.y);
    return std::sqrt(dx * dx + dz * dz);
  };
  // The riffle test's thalweg: 12 cm, a mean of 0.6706 m/s, the section's 0.745, the gravel bed.
  const f32 v = 0.745f;
  constexpr u32 k_points = 32;
  // **Either side of a triangle's edge**: the same point, phase and section, and the phase's
  // gradient 1 % longer on one side (two triangles' gradients differ by that much and more; the
  // half float alone rounds it by 0.3 %). A count taken from the gradient would move its cross-fade
  // by 0.2 of a layer there; the section's count does not move, so the two sides agree to float's
  // rounding of the direction.
  {
    std::vector<Vec4> in;
    for (u32 i = 0; i < k_points; ++i) {
      const f32 x = 0.137f * static_cast<f32>(i), tau = 0.61f + 0.29f * static_cast<f32>(i);
      for (const f32 stretch : {1.0f, 1.01f}) {
        in.push_back(Vec4{x, 0.3f, stretch / v, 0.0f});
        in.push_back(Vec4{tau, 0.12f, 0.6706f, v});
        in.push_back(Vec4{0.04f, 0.08f, 0.0f, 0.0f});
      }
    }
    std::vector<Vec4> out;
    relief(in, out);
    REQUIRE(out.size() == 2 * k_points);
    f64 worst = 0.0, largest = 0.0;
    for (u32 i = 0; i < k_points; ++i) {
      worst = std::max(worst, slope_gap(out[2 * i], out[2 * i + 1]));
      largest = std::max(largest, slope_gap(out[2 * i], Vec4{}));
    }
    MESSAGE("across an edge: the largest slope " << largest << ", the largest gap " << worst);
    CHECK(largest > 0.03);  // the relief is there to compare
    CHECK(worst < 1e-4);
  }
  // **Across a power of two**: the speed at which three wavelengths are 1 m (by bisection on the
  // mirror's root), and the mean 0.1 % of an octave either side of it. An envelope whose seed and
  // offset changed there would be two independent noises; each lattice's seed is its level's, so
  // the coarse lattice below is the fine one above and the slope moves only as k does (0.07 %).
  {
    const f64 target = 3.0 * k_full_turn;  // k at which 3 lambda = 1 m
    f64 lo = 0.6, hi = 0.745;              // k falls as the speed rises: about 26 to 17.1 rad/m
    for (int it = 0; it < 60; ++it) {
      const f64 mid = 0.5 * (lo + hi);
      (water::channel_stationary_k(mid, 0.12) > target ? lo : hi) = mid;
    }
    const f64 u0 = 0.5 * (lo + hi);
    const f64 dk = water::channel_stationary_k(u0 * 1.0005, 0.12) -
                   water::channel_stationary_k(u0 * 0.9995, 0.12);
    // A speed step that moves k by 0.1 % of an octave (0.069 %) either side.
    const f64 du = 0.001 * std::log(2.0) * target / std::fabs(dk / (0.001 * u0));
    std::vector<Vec4> in;
    for (u32 i = 0; i < k_points; ++i) {
      const f32 x = 0.173f * static_cast<f32>(i), tau = 0.43f + 0.31f * static_cast<f32>(i);
      for (const f64 u : {u0 - du, u0 + du}) {
        in.push_back(Vec4{x, -0.2f, 1.0f / v, 0.0f});
        in.push_back(Vec4{tau, 0.12f, static_cast<f32>(u), v});
        in.push_back(Vec4{0.04f, 0.08f, 0.0f, 0.0f});
      }
    }
    std::vector<Vec4> out;
    relief(in, out);
    REQUIRE(out.size() == 2 * k_points);
    f64 worst = 0.0, largest = 0.0;
    for (u32 i = 0; i < k_points; ++i) {
      worst = std::max(worst, slope_gap(out[2 * i], out[2 * i + 1]));
      largest = std::max(largest, slope_gap(out[2 * i], Vec4{}));
    }
    MESSAGE("across 3 lambda = 1 m (" << u0 << " m/s): the largest slope " << largest
                                      << ", the largest gap " << worst);
    CHECK(largest > 0.03);
    CHECK(worst < 0.012);
  }
  gfx::destroy_compute_pipeline(device, pipeline);
  gfx::destroy_shader_module(device, module);
  device.destroy();
#else
  MESSAGE("no clast probe in this build");
#endif
}

TEST_CASE("water channel: a bed's clasts break the riffle's surface and nothing else") {
  const test::TempDir tmp("water_channel_relief");
  f64 ground[k_riffle_points] = {};
  flat_ground(tmp, ground);
  const std::string plain = tmp.file("plain.json");
  const std::string zero = tmp.file("zero.json");
  const std::string boulders = tmp.file("boulders.json");
  // W172's default bed: `plain` says a smooth bed (a grain, no relief), which draws the mirror
  // whatever the default; `zero` names none, the default bed's.
  REQUIRE(write_brook(plain, R"(, "bed_sigma_m": 0, "bed_grain_m": 0.08)", ground));
  REQUIRE(write_brook(zero, R"(, "bed_sigma_m": 0, "bed_grain_m": 0)", ground));
  // A gravel bed, 4 cm rms decorrelating over 8 cm (write_brook has what it stands).
  REQUIRE(write_brook(boulders, R"(, "bed_sigma_m": 0.04, "bed_grain_m": 0.08)", ground));
  // **The premise, before the picture** (no device): the depth the branch will read, decoded from
  // the loaded scene's map as the reader's comment gives it (scene.h, `SceneWaterDepth`), at the
  // three inner points on the thalweg, is the level less the ground there and the solve's 12 cm. A
  // fixture whose water stands over its ground fails here, by name, and not on the picture. The
  // map is aligned to its 0.25 m texel from the channel's whole-metre origin (`read_channel`,
  // `build_channel_depth_map`), so each point is a texel's centre: its level and ground are the
  // point's own, and the map holds them to a 16-bit step of (depth_max + bank_max) / 65535, about
  // 3.3e-5 m; a centimetre is three hundred steps, and a sheet standing over its ground misses it
  // by its height.
  {
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(plain, desc, error), error);
    const TerrainSampler sampler(desc.terrain);
    REQUIRE_MESSAGE(sampler.ok(), sampler.error());
    const scene_gen::Ground field = sampler.provider().view();
    const SceneInstance* sheet = nullptr;
    const SceneWaterDepth* map = nullptr;
    for (const SceneInstance& instance : desc.instances) {
      if (instance.mesh >= desc.mesh_info.size()) continue;
      const SceneMeshInfo& info = desc.mesh_info[instance.mesh];
      if (!info.water.has_value() || !info.water->channel) continue;
      sheet = &instance;
      map = &info.water->depth;
    }
    REQUIRE(sheet != nullptr);
    REQUIRE(map != nullptr);
    REQUIRE(map->size >= 2u);
    MESSAGE("the riffle's map: " << map->size << " texels a side from (" << map->origin.x << ", "
                                 << map->origin.y << ") at " << map->texel_m << " m, depth_max "
                                 << map->depth_max << ", bank_max " << map->bank_max);
    // Where the instance stands: its origin plus its offset (scene.h, `SceneInstance::origin`).
    const f64 at_x = sheet->origin.x + static_cast<f64>(sheet->transform.position.x);
    const f64 at_z = sheet->origin.z + static_cast<f64>(sheet->transform.position.z);
    const f64 texel = static_cast<f64>(map->texel_m);
    const f64 range = static_cast<f64>(map->depth_max) + static_cast<f64>(map->bank_max);
    // The level along the thalweg: the points' levels, linear along each stretch (`channel_at`).
    const auto level_at = [&](f64 x) {
      u32 k = 0;
      while (k + 2 < k_riffle_points && x > k_riffle_x[k + 1])
        ++k;
      const f64 t = (x - k_riffle_x[k]) / (k_riffle_x[k + 1] - k_riffle_x[k]);
      const f64 from = ground[k] + k_riffle_depth;
      const f64 to = ground[k + 1] + k_riffle_depth;
      return from + (to - from) * t;
    };
    for (u32 s = 1; s + 1 < k_riffle_points; ++s) {
      const f64 fi = std::round((k_riffle_x[s] - at_x - static_cast<f64>(map->origin.x)) / texel);
      const f64 fj = std::round((k_riffle_z - at_z - static_cast<f64>(map->origin.y)) / texel);
      REQUIRE(fi >= 0.0);
      REQUIRE(fj >= 0.0);
      REQUIRE(fi < static_cast<f64>(map->size));
      REQUIRE(fj < static_cast<f64>(map->size));
      const u32 ti = static_cast<u32>(fi);
      const u32 tj = static_cast<u32>(fj);
      const f64 x = at_x + static_cast<f64>(map->origin.x) + fi * texel;
      const f64 z = at_z + static_cast<f64>(map->origin.y) + fj * texel;
      const f64 depth = static_cast<f64>(map->texels[tj * map->size + ti]) / 65535.0 * range -
                        static_cast<f64>(map->bank_max);
      const f64 under = field.surface(WorldPos{x, 0.0, z});
      const f64 want = level_at(x) - under;
      // What the branch makes of that depth (water.slang, `water_channel_surface`): the vertical's
      // mean from the section's speed and the profile, and the wave that stands at it, by the
      // double mirror. Printed for the first build, not held: the CPU cases hold the mirror.
      const f64 section = 0.687 * std::sqrt(water::k_gravity * k_riffle_depth);
      const f64 mean =
          section * std::min(water::k_channel_conveyance *
                                 std::pow(std::max(depth, 1e-3) / k_riffle_depth, 2.0 / 3.0),
                             water::k_channel_profile_max);
      const f64 k = water::channel_stationary_k(mean, std::max(depth, 1e-3));
      const f64 slope =
          k > 0.0 ? k * water::channel_clast_height_m(k, 0.04, 0.08, std::max(depth, 1e-3), mean)
                  : 0.0;
      MESSAGE("thalweg at x " << x << ", z " << z << ": the map's depth " << depth
                              << ", the level less the ground " << want << " (ground " << under
                              << "); mean " << mean << " m/s, the wave "
                              << (k > 0.0 ? k_full_turn / k : 0.0) << " m, ka " << slope);
      CHECK(std::fabs(depth - want) < 0.01);
      CHECK(std::fabs(depth - k_riffle_depth) < 0.01);
    }
  }
  if (!gfx_device_here()) return;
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
  // **A smooth bed is today's**, and a block that names no bed is it while the default bed is off
  // (`gfx::k_water_channel_default_bed`), byte for byte; with the default on, the block that names
  // none draws the default bed, so its picture is not the smooth one.
  const bool same_as_smooth =
      std::equal(a.color.begin(), a.color.end(), shots[1].frame.color.begin());
  CHECK(same_as_smooth == !gfx::k_water_channel_default_bed);
  // **On**: the channel's pixels move and no other pixel does (a channel's sheet casts no shadow
  // and stops no ray, S108; nothing else reads its material's two slots). And the surface is
  // broken: the summed difference in luma between horizontal neighbours grows, since a mirror of
  // the sky is smooth from pixel to pixel and a relief of 0.085 rms slope sends each pixel's
  // reflection to another part of the sky and the banks. **Both are counted inside the sheet**: a
  // pixel whose four neighbours are the channel's as well, and a pair of two such. At the outline
  // the map's depth falls to 0 across a texel and passes through every riffle's depth, so the
  // relief draws a line there over any water; counted inside, that line passes for neither a
  // broken riffle nor a rougher one, and a quarter of the whole sheet must move within it.
  // The same three checks hold the boulders and, with the default bed on, the block that names no
  // bed (W172: the default bed must break the riffle and move nothing but the channel, too).
  const u32 width = a.width;
  const u32 pixels = a.width * a.height;
  const auto own = [&](u32 p) { return a.ids[p * k_id_words] == shots[0].channel; };
  const auto interior = [&](u32 p) {
    const u32 x = p % width;
    const u32 y = p / width;
    return own(p) && x > 0 && x + 1 < width && y > 0 && y + 1 < a.height && own(p - 1) &&
           own(p + 1) && own(p - width) && own(p + width);
  };
  const auto against_smooth = [&](const CapturedFrame& b, const char* name) {
    INFO(std::string(name));
    u32 channel = 0;
    u32 inner_count = 0;
    u32 moved = 0;
    u32 moved_edge = 0;
    u32 moved_elsewhere = 0;
    u64 rough_off = 0;
    u64 rough_on = 0;
    for (u32 p = 0; p < pixels; ++p) {
      const bool mine = own(p);
      const bool inner = interior(p);
      channel += mine ? 1u : 0u;
      inner_count += inner ? 1u : 0u;
      bool same = true;
      for (u32 c = 0; c < 4; ++c)
        same = same && a.color[p * 4 + c] == b.color[p * 4 + c];
      if (!same) {
        if (inner) {
          ++moved;
        } else if (mine) {
          ++moved_edge;
        } else {
          ++moved_elsewhere;
        }
      }
      // An inner pixel is never on the image's right column, so p + 1 is in the image.
      if (inner && interior(p + 1)) {
        const u32 la = luma(a, p), la1 = luma(a, p + 1);
        const u32 lb = luma(b, p), lb1 = luma(b, p + 1);
        rough_off += la > la1 ? la - la1 : la1 - la;
        rough_on += lb > lb1 ? lb - lb1 : lb1 - lb;
      }
    }
    MESSAGE(name << ": channel pixels " << channel << " (inside " << inner_count
                 << "), moved inside " << moved << ", on the outline " << moved_edge
                 << ", elsewhere " << moved_elsewhere << "; inside, neighbour luma off "
                 << rough_off << " on " << rough_on);
    CHECK(channel > 500u);
    CHECK(moved > channel / 4);
    CHECK(moved_elsewhere == 0u);
    CHECK(rough_on > rough_off);
    if (moved_elsewhere != 0u || moved <= channel / 4 || rough_on <= rough_off) {
      tmp.keep();
      CaptureFiles files;
      std::string why;
      (void)write_capture(tmp.path(), "plain", a, files, why);
      (void)write_capture(tmp.path(), name, b, files, why);
    }
  };
  against_smooth(shots[2].frame, "boulders");
  if constexpr (gfx::k_water_channel_default_bed) against_smooth(shots[1].frame, "no_bed");
}
