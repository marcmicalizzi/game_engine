// **The reference path tracer reads the ground's wetness** (roadmap R344; docs/subsystems/
// renderer.md, "Reference renderer"; docs/water-shading.md, "Thin live water on the ground"). The
// path tracer's vertex on ground asks the resolve's own function (`water_ground_wetness_of`,
// water_ground.slang) and draws what stands there by the resolve's own terms, so the two pictures of
// one wet ground are held to each other here:
//  - a level ground under a stand-in live state, one third of it under 10 mm of water, one third
//    under half a millimetre and one third dry: the sun's direct light of the resolve against the
//    path tracer's, on both water tiers (the volume tier's sheet, the low tier's film), and the wet
//    thirds' light away from the same ground's traced dry;
//  - a scene with no shore record and no live body takes the module it always had, and the same seed
//    is the same bytes; a live body with no water in it draws that scene's ground;
//  - what comes back of a closed uniform environment: from the volume tier's whole sheet what the
//    double-precision references say, from every other wet ground no more than was given;
//  - the resolve against itself with the highlight read along its lobe (R540): under a whole film
//    there is no highlight left for that switch to change, and what it would have changed is worked
//    out first with no device; and the same with the highlight's light by the world's horizon
//    (R539), under a twilight's sky, since on level ground under the stand-in's that light is the
//    ambient's own.
// **How the sun's direct light is told from the rest.** The path tracer with no bounce is the direct
// light alone. The resolve's is its picture with the sun less its picture with the sun under the
// horizon: on a level ground the sky's hemisphere, the film's mirror and the sheet's are the same in
// both and cancel.
// **How the filmed ground is seen.** A live body's mesh covers the ground its water films, so the
// state here stands on a bed 20 mm under the drawn ground: the ground's reading takes the state's own
// depth within 5 cm of the bed (`k_live_drawn_m`, W374), while the mesh lies under the ground and is
// hidden by it.
// **Not held**: the baked shore's band, the swash and a channel's bank, which reach the path tracer
// through the same call; foam; a sloped wet ground; the mirrors' light against the resolve's, whose
// sky the two integrators do not share (renderer.md says how they differ); and the weight of the low
// tier's film mirror from below, since the uniform environment bounds that one from above alone.
// On a device that can trace a reference; any other skips with the reason.

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/sky.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sky_reference.h>  // domain/gfx/tests
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests
#include <wet_reference.h>    // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

constexpr u32 k_width = 192;
constexpr u32 k_height = 128;

// A level ground at y = 0 with no detail, and over its middle a 12 m by 8 m live body whose datum is
// the ground.
constexpr const char* k_wet_scene = R"({
  "format": "engine.scene.v1",
  "name": "wet-reference",
  "terrain": {"size": 129, "extent": 32, "seed": 2, "dune_height": 0},
  "water": [{"name": "pan", "level_m": 0.4,
             "shape": {"grid": {"corner": [-6, 0, -4], "nx": 48, "nz": 32, "cell_m": 0.25}},
             "wind_follow": false, "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";
// The same ground and water under a clear sky at midsummer's midnight at 60 degrees north: the sun is
// 6.6 degrees under the horizon straight ahead of the eye, which looks north. The sky's own light is
// all there is, and every pixel reflects more of it than its normal gathers. The exposure is fixed,
// so that the references know it.
constexpr const char* k_twilight_scene = R"({
  "format": "engine.scene.v1",
  "name": "wet-reference-twilight",
  "terrain": {"size": 129, "extent": 32, "seed": 2, "dune_height": 0},
  "sky": {"latitude_deg": 60, "day_of_year": 172, "turbidity": 2, "moon": false, "stars": false,
          "exposure": "Fixed", "exposure_ev100": 4},
  "water": [{"name": "pan", "level_m": 0.4,
             "shape": {"grid": {"corner": [-6, 0, -4], "nx": 48, "nz": 32, "cell_m": 0.25}},
             "wind_follow": false, "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";
// The same ground with no water named.
constexpr const char* k_dry_scene = R"({
  "format": "engine.scene.v1",
  "name": "dry-reference",
  "terrain": {"size": 129, "extent": 32, "seed": 2, "dune_height": 0}
})";
constexpr u32 k_nx = 48;
constexpr u32 k_nz = 32;
constexpr f64 k_cell_m = 0.25;
constexpr f64 k_corner_x = -6.0;
constexpr f64 k_corner_z = -4.0;
constexpr f32 k_bed_m = -0.02f;        // under the drawn ground
constexpr f32 k_whole_m = 0.01f;       // the film whole (from 2 mm)
constexpr f32 k_partial_m = 0.0005f;   // a share of one: (0.5 - 0.1) / 1.9 of it
constexpr u32 k_partial_from = 16;     // the columns the second and the last third start at
constexpr u32 k_dry_from = 32;
constexpr f64 k_margin_m = 0.75;  // three cells: the level's slope reads a neighbour's neighbour

// What the resolve and the path tracer agree to on the sun's direct light, the worst channel of the
// worst pixel, linear light where 1 is white, past the rounding of the resolve's half floats. Set
// 2026-12-24 from what each case printed on an RTX 5090 on 2026-12-23 (msvc-debug, the same digits in
// two runs), the measured figure beside each. A figure past one is a fault to find, not a bound to
// raise.
constexpr f64 k_agree_whole = 1e-4;    // the volume tier's sheet, 10 mm: 3.27e-5
constexpr f64 k_agree_partial = 1e-4;  // a share of a sheet, 0.5 mm: 4.54e-5
constexpr f64 k_agree_film = 1e-4;     // the low tier's film: 2.81e-5 at 0.5 mm, 2.77e-5 at 10 mm
constexpr f64 k_agree_dry = 0.0;       // the dry third: 0 past that rounding, on both tiers
// The wet module's dry ground against the dry module's: 4.47e-8, a few units in a float's last place.
constexpr f64 k_agree_no_water = 1e-6;
// How far, as a share, the light a whole sheet returns of a uniform environment may be from what the
// references say: 0.00486 measured, set with the others. Never over 0.02: on this sand the mirror is
// about a tenth of the green return, so a mirror counted twice, or a part whose division by its
// chance is lost, moves the return by about that tenth (0.148 and 0.0855, each put in by hand).
constexpr f64 k_agree_return = 0.01;

const f64 k_eye[3] = {0.0, 4.5, 7.5};
const f64 k_target[3] = {0.0, 0.0, 0.0};

FrameDesc look() {
  FrameDesc frame;
  frame.camera.position = WorldPos{k_eye[0], k_eye[1], k_eye[2]};
  frame.camera.target = WorldPos{k_target[0], k_target[1], k_target[2]};
  frame.camera.znear = 0.02f;
  frame.sky_time_s = 0.0;
  frame.world_time_s = 0.0;
  return frame;
}

// Where a pixel's centre meets the ground, (x, z); false above the horizon.
bool ground_point(u32 px, u32 py, f64& x, f64& z) {
  f64 fwd[3] = {k_target[0] - k_eye[0], k_target[1] - k_eye[1], k_target[2] - k_eye[2]};
  const f64 fl = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
  for (f64& v : fwd)
    v /= fl;
  f64 right[3] = {-fwd[2], 0.0, fwd[0]};
  const f64 rl = std::sqrt(right[0] * right[0] + right[2] * right[2]);
  right[0] /= rl;
  right[2] /= rl;
  const f64 up[3] = {right[1] * fwd[2] - right[2] * fwd[1], right[2] * fwd[0] - right[0] * fwd[2],
                     right[0] * fwd[1] - right[1] * fwd[0]};
  const f64 t = std::tan(0.5 * static_cast<f64>(look().camera.fov_y));
  const f64 sx = ((static_cast<f64>(px) + 0.5) / k_width * 2.0 - 1.0) * t * k_width / k_height;
  const f64 sy = (1.0 - (static_cast<f64>(py) + 0.5) / k_height * 2.0) * t;
  const f64 dy = fwd[1] + right[1] * sx + up[1] * sy;
  if (dy >= -1e-3) return false;
  const f64 along = -k_eye[1] / dy;
  x = k_eye[0] + along * (fwd[0] + right[0] * sx + up[0] * sy);
  z = k_eye[2] + along * (fwd[2] + right[2] * sx + up[2] * sy);
  return true;
}

enum class Third : u32 { Whole, Partial, Dry, None };

// The third of the pan a pixel sees, well inside it; None on an edge or off the pan.
Third third_of(u32 px, u32 py) {
  f64 x = 0.0;
  f64 z = 0.0;
  if (!ground_point(px, py, x, z)) return Third::None;
  if (z < k_corner_z + k_margin_m || z > k_corner_z + k_nz * k_cell_m - k_margin_m)
    return Third::None;
  const f64 edge[4] = {k_corner_x, k_corner_x + k_partial_from * k_cell_m,
                       k_corner_x + k_dry_from * k_cell_m, k_corner_x + k_nx * k_cell_m};
  for (u32 i = 0; i < 3; ++i)
    if (x > edge[i] + k_margin_m && x < edge[i + 1] - k_margin_m) return static_cast<Third>(i);
  return Third::None;
}

// A device that can run a reference, or a skip with the reason.
bool open_device(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    REQUIRE_MESSAGE(renderer_test::device_profile().empty(), error);
    MESSAGE("skipped: no Vulkan device: " << error);
    return false;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no 64-bit buffer atomics");
    return false;
  }
  if (!device.features().cluster_acceleration_structure || !device.features().ray_query) {
    MESSAGE("skipped here: " << unavailable_reason(RenderAvailability::NoAccelerationStructures,
                                                   device));
    return false;
  }
  return true;
}

void load(const test::TempDir& tmp, const char* name, const char* text, SceneData& data) {
  const std::string path = tmp.file(std::string(name) + ".json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
}

void resolve_for(const gfx::Device& device, const SceneData& data, WaterQuality quality,
                 f32 sun_elevation_deg, ResolvedSettings& resolved) {
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // no stand-in point light: the sun is the one direct light
  settings.dither = false;
  settings.water_quality = quality;
  settings.sun_elevation_deg = sun_elevation_deg;
  resolve_settings(settings, device.features(), &data, resolved);
  const RenderAvailability availability = check_availability(resolved, device.features());
  REQUIRE_MESSAGE(availability == RenderAvailability::Ok, unavailable_reason(availability, device));
  std::string why;
  REQUIRE_MESSAGE(reference_available(resolved, device, &why), why);
}
constexpr f32 k_sun_up_deg = 40.0f;
constexpr f32 k_sun_down_deg = -30.0f;

void create_renderer(const gfx::Device& device, GpuScene& scene, const ResolvedSettings& resolved,
                     SceneRenderer& renderer) {
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  rd.color_format = gfx::Format::R16G16B16A16Sfloat;
  rd.display = gfx::DisplayEncoding::Linear;
  std::string error;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
}

// The resolve's linear light and ids of one frame.
void resolve_light(const gfx::Device& device, GpuScene& scene, const ResolvedSettings& resolved,
                   CapturedFrame& shot) {
  SceneRenderer renderer;
  create_renderer(device, scene, resolved, renderer);
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  channels.ids = true;
  std::string error;
  REQUIRE_MESSAGE(renderer.capture(look(), channels, shot, &error), error);
  REQUIRE(shot.light.size() == u64{k_width} * k_height * 3u);
}

ReferenceSettings direct_only() {
  ReferenceSettings settings;
  settings.spp = 1;
  settings.batch = 1;
  settings.max_bounces = 0;
  settings.pixel_center = true;
  settings.seed = 11;
  return settings;
}

// One reference of the scene; `module` is what it was traced with.
void reference_of(const gfx::Device& device, GpuScene& scene, const ResolvedSettings& resolved,
                  const ReferenceSettings& settings, ReferenceFrame& out, std::string& module) {
  SceneRenderer renderer;
  create_renderer(device, scene, resolved, renderer);
  ReferenceRenderer reference;
  std::string error;
  REQUIRE_MESSAGE(reference.create(device, scene, renderer, {}, &error), error);
  module = reference.shader_name();
  REQUIRE_MESSAGE(reference.render(look().camera, settings, out, &error), error);
  REQUIRE(out.hdr.size() == u64{k_width} * k_height * 4u);
}

// The stand-in state: the thirds' depths over a bed under the drawn ground.
struct State {
  gfx::BufferResource depth;
  gfx::BufferResource bed;

  void upload(const gfx::Device& device) {
    std::vector<f32> d(usize{k_nx} * k_nz, 0.0f);
    for (u32 j = 0; j < k_nz; ++j)
      for (u32 i = 0; i < k_dry_from; ++i)
        d[usize{j} * k_nx + i] = i < k_partial_from ? k_whole_m : k_partial_m;
    const std::vector<f32> b(d.size(), k_bed_m);
    constexpr gfx::BufferUsage k_usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    std::string error;
    REQUIRE_MESSAGE(
        gfx::upload_buffer(device, d.data(), d.size() * sizeof(f32), k_usage, depth, &error),
        error);
    REQUIRE_MESSAGE(
        gfx::upload_buffer(device, b.data(), b.size() * sizeof(f32), k_usage, bed, &error), error);
  }
  void destroy(const gfx::Device& device) {
    gfx::destroy_buffer(device, depth);
    gfx::destroy_buffer(device, bed);
  }
};

u32 water_instance_of(const SceneData& data) {
  u32 found = ~0u;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) found = i;
  }
  return found;
}

// What a whole sheet on the level sand at (x, z) returns to the eye of an environment of radiance
// one in every direction, by the double-precision references: the mirror's share, and the rest
// through the water to the sand's wet bed and back.
brdf_ref::Dvec3 sheet_return(const SceneWater& water, f64 x, f64 z) {
  const auto bed = [](f32 dry) {
    return gfx::wet_reference::untop_of(
        gfx::wet_reference::albedo(static_cast<f64>(dry), 1.0, 0.5, 1.0), 1.0);
  };
  const Vec3 sand = terrain_sand_albedo();
  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  const brdf_ref::Dvec3 view =
      brdf_ref::normalize(brdf_ref::Dvec3{k_eye[0] - x, k_eye[1], k_eye[2] - z});
  gfx::ResolveMaterial material;
  gfx::set_water_material(material, water.shading);
  water_ref::Optics optics;  // the sheet has no depth of its own, so only the transmission is read
  optics.transmission = static_cast<f64>(water.body.transmission);
  const brdf_ref::Dvec3 none{};
  const brdf_ref::Dvec3 one = brdf_ref::splat(1.0);
  return water_ref::sheet_over_ground(water_ref::params_of(material), optics, view, up, up,
                                      brdf_ref::Dvec3{bed(sand.x), bed(sand.y), bed(sand.z)}, up,
                                      none, 0.0, one, one);
}

// One water tier's comparison of the sun's direct light over the three thirds.
void compare_direct(WaterQuality quality) {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir tmp("wet_reference_direct");
  SceneData data;
  load(tmp, "wet", k_wet_scene, data);
  const u32 water = water_instance_of(data);
  REQUIRE(water != ~0u);
  ResolvedSettings day;
  resolve_for(device, data, quality, k_sun_up_deg, day);
  ResolvedSettings night;
  resolve_for(device, data, quality, k_sun_down_deg, night);
  State state;
  state.upload(device);
  CapturedFrame on;
  CapturedFrame off;
  ReferenceFrame wet;
  ReferenceFrame dry;
  std::string module;
  std::string error;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, day, &error), error);
    REQUIRE(scene.water_live_count() == 1u);
    // No source yet: a zero depth, so this is the same ground with the state dry.
    reference_of(device, scene, day, direct_only(), dry, module);
    REQUIRE(module == "path_trace_water");
    REQUIRE(scene.set_water_live_source(0, state.depth.address, state.bed.address));
    resolve_light(device, scene, day, on);
    reference_of(device, scene, day, direct_only(), wet, module);
    REQUIRE(module == "path_trace_water");
  }
  {
    // A renderer draws by the settings its scene was made with (`SceneRenderer::create`), not by
    // those it is handed, so the sun under the horizon takes a scene of its own.
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, night, &error), error);
    REQUIRE(scene.set_water_live_source(0, state.depth.address, state.bed.address));
    resolve_light(device, scene, night, off);
  }
  state.destroy(device);

  u32 count[3] = {};
  u32 hidden = 0;                // of the thirds' pixels, those that draw the body's mesh
  u32 moved[3] = {};             // whose reference is not the dry state's
  f64 worst[3] = {};             // |resolve - reference| past the halves' rounding
  f64 mean_resolve[3] = {};      // green
  f64 mean_reference[3] = {};
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      const Third third = third_of(px, py);
      if (third == Third::None) continue;
      const u32 r = static_cast<u32>(third);
      const u32 p = py * k_width + px;
      if (on.ids[p * k_id_words] == water) {
        ++hidden;
        continue;
      }
      ++count[r];
      bool apart = false;
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 lit = static_cast<f64>(on.light[p * 3 + ch]);
        const f64 unlit = static_cast<f64>(off.light[p * 3 + ch]);
        const f64 traced = static_cast<f64>(wet.hdr[p * 4 + ch]);
        const f64 rounding = (std::fabs(lit) + std::fabs(unlit)) / 2048.0;
        worst[r] = std::max(worst[r], std::fabs((lit - unlit) - traced) - rounding);
        apart = apart || std::fabs(traced - static_cast<f64>(dry.hdr[p * 4 + ch])) >
                             0.02 * std::fabs(static_cast<f64>(dry.hdr[p * 4 + ch]));
      }
      moved[r] += apart ? 1u : 0u;
      mean_resolve[r] +=
          static_cast<f64>(on.light[p * 3 + 1]) - static_cast<f64>(off.light[p * 3 + 1]);
      mean_reference[r] += static_cast<f64>(wet.hdr[p * 4 + 1]);
    }
  }
  const char* names[3] = {"10 mm", "0.5 mm", "dry"};
  for (u32 r = 0; r < 3; ++r) {
    const std::string name = names[r];  // a string prints, a pointer to characters its address
    CAPTURE(name);
    REQUIRE(count[r] > 300u);
    MESSAGE(name << ": " << count[r] << " px, the sun's green " << mean_resolve[r] / count[r]
                     << " by the resolve, " << mean_reference[r] / count[r]
                     << " by the path tracer; worst apart " << worst[r] << "; " << moved[r]
                     << " px off the dry state's reference");
  }
  // The premise: the ground is what is seen.
  CHECK(hidden == 0u);
  // The path tracer read the wetness: with the reading taken out these are 0.
  CHECK(moved[0] == count[0]);
  CHECK(moved[1] == count[1]);
  CHECK(moved[2] == 0u);
  const bool volume = quality == WaterQuality::High;
  CHECK(worst[0] <= (volume ? k_agree_whole : k_agree_film));
  CHECK(worst[1] <= (volume ? k_agree_partial : k_agree_film));
  CHECK(worst[2] <= k_agree_dry);
}

// ---- R540: the highlight a film stands in place of ----------------------------------------------

// A setting made for a scope and put back as it was.
struct ScopedSwitch {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedSwitch(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ScopedSwitch(const ScopedSwitch&) = delete;
  ScopedSwitch& operator=(const ScopedSwitch&) = delete;
  ~ScopedSwitch() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// The dry sand's roughness, the terrain's own surface away from every ridge and basin.
f64 sand_roughness() {
  const TerrainDesc desc{};
  const TerrainSampler field(desc);
  return static_cast<f64>(terrain_surface(field, 0.0f, 0.0f).roughness);
}

// Both wet thirds stand at saturation 1, and free water over full pores is a whole film whatever
// the depth hands in (`wet_ground_film`). A negative film is none: `renderer.water.wet_film` off.
constexpr f64 k_whole_film = 1.0;
constexpr f64 k_no_film = -1.0;

// How far `renderer.ambient.highlight` moves the ambient highlight of the level sand at (x, z), dry
// roughness `dry`, at saturation 1 under `film`: the lobe's reflectance times the light along the
// lobe less the light about the normal, by the stand-in's hemisphere with the sun under it. All of
// it is less than nothing: the normal sees the sky alone, the lobe some of the ground.
brdf_ref::Dvec3 highlight_move(f64 x, f64 z, f64 dry, f64 film) {
  const f64 roughness = gfx::wet_reference::roughness(dry, 1.0, film);
  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  const brdf_ref::Dvec3 view =
      brdf_ref::normalize(brdf_ref::Dvec3{k_eye[0] - x, k_eye[1], k_eye[2] - z});
  const brdf_ref::Dvec3 lobe =
      brdf_ref::highlight_direction(up, view, view.y, brdf_ref::alpha_of(roughness));
  const brdf_ref::Dvec3 clear{static_cast<f64>(k_sky.x), static_cast<f64>(k_sky.y),
                              static_cast<f64>(k_sky.z)};
  const brdf_ref::Dvec3 sky = brdf_ref::sky_radiance(clear);
  const brdf_ref::Dvec3 ground =
      brdf_ref::ground_radiance(brdf_ref::dvec3(terrain_sand_albedo()), up, 0.0, clear);
  return brdf_ref::env_specular(brdf_ref::splat(0.04), roughness, view.y) *
         (brdf_ref::hemisphere_ambient(sky, ground, lobe.y) -
          brdf_ref::hemisphere_ambient(sky, ground, up.y));
}

// The picture is half floats: a value is rounded to 11 bits, so two pictures of one light may be
// 1 / 1024 of it apart, and a move has to be some times that to be seen.
constexpr f64 k_half_apart = 1.0 / 1024.0;
constexpr f64 k_seen = 3.0;

bool wet_third(Third third) { return third == Third::Whole || third == Third::Partial; }

// **The premise, with no device**: the least move, in size, over the two wet thirds' pixels under
// their whole film, which is what R540's fault left in each. Blue is where the sky and this sand's
// ground are furthest apart. It is held to `k_seen` times what the halves could hide of the sky's
// own radiance, more than the ground's diffuse light can be.
f64 require_highlight_move_is_seen() {
  const f64 dry = sand_roughness();
  f64 least = 1.0;
  u32 count = 0;
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      if (!wet_third(third_of(px, py))) continue;
      f64 x = 0.0;
      f64 z = 0.0;
      REQUIRE(ground_point(px, py, x, z));
      const brdf_ref::Dvec3 move = highlight_move(x, z, dry, k_whole_film);
      REQUIRE(move.z < 0.0);
      least = std::min(least, -move.z);
      ++count;
    }
  }
  const f64 brightest = brdf_ref::sky_radiance(brdf_ref::splat(static_cast<f64>(k_sky.z))).z;
  REQUIRE(count > 600u);
  REQUIRE(least > k_seen * k_half_apart * brightest);
  return least;
}

// ---- R539: the same highlight's light by the world's horizon ------------------------------------

// The twilight scene's sky by the double mirror, at the hour it is drawn.
struct Twilight {
  sky_ref::Sky sky;
  sky_ref::Tables tables;
  sky_ref::Frame frame;
};

// The block as `SkyPass::fill` makes it of the scene's entry, over the same sand, and its tables.
void make_twilight(Twilight& out) {
  const test::TempDir tmp("wet_reference_twilight_sky");
  const std::string path = tmp.file("twilight.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_twilight_scene;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.sky.has_value());
  const scene_gen::SkyProviderDesc* earth =
      scene_gen::GeneratorRegistry::global().find_sky("earth");
  REQUIRE(earth != nullptr);
  scene_gen::SkyProvider provider;
  REQUIRE_MESSAGE(earth->make(*desc.sky, provider, &error), error);
  scene_gen::SkyState state;
  provider.state(look().sky_time_s, state);
  REQUIRE(state.sun.y < -0.1f);  // under the horizon, so that no pixel has any of it
  REQUIRE(state.sun.z < -0.9f);  // and ahead of the eye
  const scene_gen::Atmosphere& air = provider.atmosphere();
  const Vec3 sand = terrain_sand_albedo();
  const f32 luminance = 0.2126f * sand.x + 0.7152f * sand.y + 0.0722f * sand.z;
  gfx::SkyParams p;
  p.rayleigh = Vec4{air.rayleigh_scattering, air.rayleigh_height_km};
  p.mie_scattering = Vec4{air.mie_scattering, air.mie_height_km};
  p.mie_extinction = Vec4{air.mie_extinction, air.mie_g};
  p.ozone = Vec4{air.ozone_absorption, air.ozone_peak_km};
  p.radii = Vec4{air.bottom_radius_km, air.top_radius_km, air.ozone_half_width_km, 0.0f};
  p.ground_albedo = Vec4{sand * (desc.sky->ground_albedo / luminance), 0.0f};
  p.local_albedo = Vec4{sand, 0.0f};
  p.night = Vec4{air.night_glow, 0.0f};
  p.sun = Vec4{normalize(state.sun), state.sun_radius};
  p.sun_illuminance =
      Vec4{state.sun_illuminance, state.sun_illuminance, state.sun_illuminance, 0.0f};
  p.camera = Vec4{0.0f, 0.0f, 0.0f, gfx::k_sky_min_altitude_km};
  p.exposure = Vec4{gfx::k_sky_exposure_fixed, desc.sky->exposure_ev100, 40000.0f, 0.75f};
  out.sky = sky_ref::from_params(p);
  out.tables.transmittance = sky_ref::build_transmittance(out.sky);
  out.tables.multiscatter = sky_ref::build_multiscatter(out.sky, out.tables);
  out.tables.sky_view = sky_ref::build_sky_view(out.sky, out.tables);
  out.frame = sky_ref::frame(out.sky, out.tables);
}

// `highlight_move` for `horizon`, at the frame's exposure. Every reflection off a level ground is
// above the horizon, so the light is the sky's alone, its table read along the lobe; `off` has the
// harmonics at the normal. It may be more or less than nothing.
brdf_ref::Dvec3 horizon_move(const Twilight& twilight, f64 x, f64 z, f64 dry, f64 film) {
  const f64 roughness = gfx::wet_reference::roughness(dry, 1.0, film);
  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  const brdf_ref::Dvec3 view =
      brdf_ref::normalize(brdf_ref::Dvec3{k_eye[0] - x, k_eye[1], k_eye[2] - z});
  const brdf_ref::Dvec3 lobe =
      brdf_ref::highlight_direction(up, view, view.y, brdf_ref::alpha_of(roughness));
  REQUIRE(lobe.y > 0.0);
  return brdf_ref::env_specular(brdf_ref::splat(0.04), roughness, view.y) *
         (sky_ref::view_radiance(twilight.sky, twilight.tables, lobe) + twilight.sky.night -
          sky_ref::ambient(twilight.frame, up)) *
         twilight.frame.exposure;
}

// **The premise, with no device**: the least that `horizon` would move a filmed pixel's blue, left
// in, against the most light that pixel can have a channel of: the brighter of the sky about the
// normal and of the sky it reflects, more than the ground's diffuse and the film's mirror together.
f64 require_horizon_move_is_seen(const Twilight& twilight) {
  const f64 dry = sand_roughness();
  f64 least = 1.0;
  f64 least_share = 1.0;
  u32 count = 0;
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      if (!wet_third(third_of(px, py))) continue;
      f64 x = 0.0;
      f64 z = 0.0;
      REQUIRE(ground_point(px, py, x, z));
      const f64 move = std::fabs(horizon_move(twilight, x, z, dry, k_whole_film).z);
      const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
      const brdf_ref::Dvec3 view =
          brdf_ref::normalize(brdf_ref::Dvec3{k_eye[0] - x, k_eye[1], k_eye[2] - z});
      const brdf_ref::Dvec3 mirrored = up * (2.0 * view.y) - view;
      const f64 brightest =
          std::max(sky_ref::ambient(twilight.frame, up).z,
                   sky_ref::view_radiance(twilight.sky, twilight.tables, mirrored).z +
                       twilight.sky.night.z) *
          twilight.frame.exposure;
      least = std::min(least, move);
      least_share = std::min(least_share, move / brightest);
      ++count;
    }
  }
  MESSAGE("under a twilight's sky, blue: the least `horizon` would move a filmed pixel "
          << least << ", at least " << least_share << " of the brightest it can be; " << count
          << " px");
  REQUIRE(count > 600u);
  REQUIRE(least_share > k_seen * k_half_apart);
  return least;
}

// **And of the bare ground's**, whose move the card is held to. With no film the wet sand is rough,
// so its lobe stands high, where this sky is darker than the light about the normal: blue goes down
// at most pixels and up at the far ones, whose lobe is the lowest. So it is told by its size: what
// the halves could hide of the brightest such ground must be under a third of the mean.
void require_bare_horizon_move_is_seen(const Twilight& twilight) {
  const f64 dry = sand_roughness();
  const brdf_ref::Dvec3 up{0.0, 1.0, 0.0};
  f64 sum = 0.0;
  f64 size = 0.0;
  u32 rises = 0;
  u32 count = 0;
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      if (!wet_third(third_of(px, py))) continue;
      f64 x = 0.0;
      f64 z = 0.0;
      REQUIRE(ground_point(px, py, x, z));
      const f64 move = horizon_move(twilight, x, z, dry, k_no_film).z;
      sum += move;
      size += std::fabs(move);
      rises += move > 0.0 ? 1u : 0u;
      ++count;
    }
  }
  const f64 brightest = sky_ref::ambient(twilight.frame, up).z * twilight.frame.exposure;
  MESSAGE("and bare wet ground's, blue: " << size / count << " in size, " << sum / count
                                          << " with its sign, up at " << rises << " of " << count
                                          << " px; the light about the normal " << brightest);
  REQUIRE(count > 600u);
  REQUIRE(size / count > k_seen * k_half_apart * brightest);
}

// ---- the device's half of both ------------------------------------------------------------------

// What `renderer.ambient.highlight` at a value moved from `off`, over the two wet thirds.
struct UnderFilm {
  u32 count = 0;
  u32 hidden = 0;           // that draw the body's mesh
  u32 left = 0;             // filmed pixels the switch changed by more than the halves' rounding
  f64 worst = 0.0;          // of that, past the rounding
  f64 film_moved = 0.0;     // blue, summed
  f64 bare_moved = 0.0;     // the same with no film drawn
  f64 bare_expected = 0.0;  // and by `move`, the references'
  // Where `move` is up at some pixels and down at others those sums cancel, so also: what moved,
  // each pixel counted in its own `move`'s direction, and the size of `move`.
  f64 bare_along = 0.0;
  f64 bare_size = 0.0;
};

// Draws `scene_text` with the film and without, at `off` and at `value`. `move(x, z)` is what the
// references say `value` moves bare wet ground's highlight by.
template <typename Move>
void switch_under_film(const gfx::Device& device, const char* scene_text, const char* value,
                       const Move& move, UnderFilm& out) {
  const test::TempDir tmp("wet_reference_highlight");
  SceneData data;
  load(tmp, "wet", scene_text, data);
  const u32 water = water_instance_of(data);
  REQUIRE(water != ~0u);
  // The low tier, whose wet ground keeps its film, with the sun under the horizon: the ambient and
  // the film's mirror are all the light there is.
  ResolvedSettings night;
  resolve_for(device, data, WaterQuality::Low, k_sun_down_deg, night);
  State state;
  state.upload(device);
  CapturedFrame shots[2][2];  // [the film drawn][the highlight at `value`]
  {
    GpuScene scene;
    std::string error;
    REQUIRE_MESSAGE(scene.create(device, data, night, &error), error);
    REQUIRE(scene.set_water_live_source(0, state.depth.address, state.bed.address));
    for (u32 film = 0; film < 2; ++film) {
      const ScopedSwitch drawn("renderer.water.wet_film", film == 1 ? "true" : "false");
      for (u32 on = 0; on < 2; ++on) {
        // Read when the resolve's pipelines are made, so each picture has a renderer of its own.
        const ScopedSwitch lobe("renderer.ambient.highlight", on == 1 ? value : "off");
        resolve_light(device, scene, night, shots[film][on]);
      }
    }
  }
  state.destroy(device);

  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      if (!wet_third(third_of(px, py))) continue;
      const u32 p = py * k_width + px;
      if (shots[1][0].ids[p * k_id_words] == water) {
        ++out.hidden;
        continue;
      }
      ++out.count;
      bool changed = false;
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 off = static_cast<f64>(shots[1][0].light[p * 3 + ch]);
        const f64 on = static_cast<f64>(shots[1][1].light[p * 3 + ch]);
        const f64 hides = k_half_apart * std::max(std::fabs(on), std::fabs(off));
        const f64 past = std::fabs(on - off) - hides;
        out.worst = std::max(out.worst, past);
        changed = changed || past > 0.0;
      }
      out.left += changed ? 1u : 0u;
      out.film_moved += static_cast<f64>(shots[1][1].light[p * 3 + 2]) -
                        static_cast<f64>(shots[1][0].light[p * 3 + 2]);
      const f64 moved = static_cast<f64>(shots[0][1].light[p * 3 + 2]) -
                        static_cast<f64>(shots[0][0].light[p * 3 + 2]);
      f64 x = 0.0;
      f64 z = 0.0;
      REQUIRE(ground_point(px, py, x, z));
      const f64 expected = move(x, z).z;
      out.bare_moved += moved;
      out.bare_expected += expected;
      out.bare_along += expected < 0.0 ? -moved : moved;
      out.bare_size += std::fabs(expected);
    }
  }
  REQUIRE(out.count > 600u);
  REQUIRE(out.hidden == 0u);
  MESSAGE("the switch at " << std::string(value) << " on " << out.count
                           << " px of wet ground, blue: " << out.film_moved / out.count
                           << " under the film; " << out.bare_moved / out.count << " with none, "
                           << out.bare_expected / out.count << " by the references; "
                           << out.bare_along / out.count << " of " << out.bare_size / out.count
                           << " in each pixel's own direction; " << out.left
                           << " filmed px changed, by at most " << out.worst
                           << " past the halves' rounding");
}

}  // namespace

TEST_CASE("wet reference: the path tracer's sheeted ground is the resolve's under the sun") {
  compare_direct(WaterQuality::High);
}

TEST_CASE("wet reference: the path tracer's filmed ground is the resolve's under the sun") {
  compare_direct(WaterQuality::Low);
}

// R540. A film's mirror takes the place of its share of the ground's ambient highlight. Where the
// film is whole nothing of that highlight is left, so reading it along its lobe
// (`renderer.ambient.highlight`, R458) cannot change the pixel. It did: the resolve put the light
// along the lobe in and took the light about the normal out.
TEST_CASE("wet reference: what the highlight's switch moves under a film could be seen") {
  const f64 least = require_highlight_move_is_seen();
  MESSAGE("the least the switch would move a filmed pixel's blue, left in: " << least);
}

TEST_CASE("wet reference: a whole film leaves none of the highlight along the lobe") {
  (void)require_highlight_move_is_seen();
  gfx::Device device;
  if (!open_device(device)) return;
  const f64 dry = sand_roughness();
  UnderFilm seen;
  switch_under_film(
      device, k_wet_scene, "along_lobe",
      [&](f64 x, f64 z) { return highlight_move(x, z, dry, k_no_film); }, seen);
  // The switch was on: with no film to stand in its place the same ground's highlight moves, by at
  // least half of what the references say.
  REQUIRE(seen.bare_moved < 0.5 * seen.bare_expected);
  // Under the film nothing is left to move. With the light about the normal taken out in place of
  // the light put in, every one of these moves by the premise's amount or more.
  CHECK(seen.left == 0u);
}

// R539. The same of the light by the world's horizon. Its share of R540's exchange names its value
// too; without it the film would take the light about the normal out of a pixel that holds the
// horizon's. Under the stand-in's sky a level ground could not tell: every reflection off it is sky
// and the sky one radiance, which is the ambient's as well.
TEST_CASE("wet reference: what the horizon's light moves under a film could be seen") {
  Twilight twilight;
  make_twilight(twilight);
  (void)require_horizon_move_is_seen(twilight);
  require_bare_horizon_move_is_seen(twilight);
}

TEST_CASE("wet reference: a whole film leaves none of the highlight by the horizon") {
  Twilight twilight;
  make_twilight(twilight);
  (void)require_horizon_move_is_seen(twilight);
  require_bare_horizon_move_is_seen(twilight);
  gfx::Device device;
  if (!open_device(device)) return;
  const f64 dry = sand_roughness();
  UnderFilm seen;
  switch_under_film(
      device, k_twilight_scene, "horizon",
      [&](f64 x, f64 z) { return horizon_move(twilight, x, z, dry, k_no_film); }, seen);
  // The switch was on: each pixel of the bare ground counted the way the references move it, its
  // highlight moved by at least half of what they say.
  REQUIRE(seen.bare_size > 0.0);
  REQUIRE(seen.bare_along > 0.5 * seen.bare_size);
  CHECK(seen.left == 0u);
}

TEST_CASE("wet reference: a scene with no record keeps its module and its bytes") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir tmp("wet_reference_dry");
  std::string error;
  ReferenceSettings settings = direct_only();
  settings.max_bounces = 2;
  settings.spp = 8;
  settings.batch = 4;
  std::string module;
  ReferenceFrame plain_direct;
  {
    SceneData data;
    load(tmp, "dry", k_dry_scene, data);
    ResolvedSettings day;
    resolve_for(device, data, WaterQuality::High, k_sun_up_deg, day);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, day, &error), error);
    REQUIRE(scene.water_shore_count() == 0u);
    REQUIRE(scene.water_live_count() == 0u);
    ReferenceFrame first;
    ReferenceFrame second;
    reference_of(device, scene, day, settings, first, module);
    CHECK(module == "path_trace");
    reference_of(device, scene, day, settings, second, module);
    REQUIRE(first.hdr.size() == second.hdr.size());
    REQUIRE(first.color.size() == second.color.size());
    CHECK(std::memcmp(first.hdr.data(), second.hdr.data(), first.hdr.size() * sizeof(f32)) == 0);
    CHECK(std::memcmp(first.color.data(), second.color.data(), first.color.size()) == 0);
    reference_of(device, scene, day, direct_only(), plain_direct, module);
  }
  // The wet module over a live body with no water in it: the plain scene's ground.
  SceneData data;
  load(tmp, "empty", k_wet_scene, data);
  ResolvedSettings day;
  resolve_for(device, data, WaterQuality::High, k_sun_up_deg, day);
  ReferenceFrame empty_direct;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, day, &error), error);
    REQUIRE(scene.water_live_count() == 1u);
    reference_of(device, scene, day, direct_only(), empty_direct, module);
  }
  CHECK(module == "path_trace_water");
  f64 worst = 0.0;
  u32 checked = 0;
  for (u32 py = 0; py < k_height; ++py) {
    for (u32 px = 0; px < k_width; ++px) {
      if (third_of(px, py) == Third::None) continue;
      const u32 p = (py * k_width + px) * 4;
      for (u32 ch = 0; ch < 3; ++ch)
        worst = std::max(worst, std::fabs(static_cast<f64>(plain_direct.hdr[p + ch]) -
                                          static_cast<f64>(empty_direct.hdr[p + ch])));
      ++checked;
    }
  }
  REQUIRE(checked > 1000u);
  MESSAGE("the wet module's dry ground against the dry module's: worst " << worst << " over "
                                                                         << checked << " px");
  CHECK(worst <= k_agree_no_water);
}

// The water's own parts of a vertex are chosen among by weight and divided by their chance
// (path_trace_wet.slang): in a closed environment of one radiance their mean is a reflectance. The
// volume tier's whole sheet is two parts, the mirror and the bed, whose sum the references give, so
// it is held from both sides: a part that lost its division comes back darker, one counted twice
// brighter. Everything else is held from above alone, no third returning more than it is given.
TEST_CASE("wet reference: a uniform environment comes back from wet ground as it should") {
  gfx::Device device;
  if (!open_device(device)) return;
  const test::TempDir tmp("wet_reference_furnace");
  SceneData data;
  load(tmp, "wet", k_wet_scene, data);
  const u32 pan = water_instance_of(data);
  REQUIRE(pan != ~0u);
  const SceneWater& water = *data.mesh_info[data.instances[pan].mesh].water;
  std::string error;
  for (const WaterQuality quality : {WaterQuality::High, WaterQuality::Low}) {
    ResolvedSettings day;
    resolve_for(device, data, quality, k_sun_up_deg, day);
    State state;
    state.upload(device);
    ReferenceFrame furnace;
    std::string module;
    {
      GpuScene scene;
      REQUIRE_MESSAGE(scene.create(device, data, day, &error), error);
      REQUIRE(scene.set_water_live_source(0, state.depth.address, state.bed.address));
      ReferenceSettings settings;
      settings.spp = 64;
      settings.batch = 16;
      settings.max_bounces = 3;
      settings.uniform_sky = true;
      settings.pixel_center = true;
      settings.seed = 11;
      reference_of(device, scene, day, settings, furnace, module);
    }
    state.destroy(device);
    REQUIRE(module == "path_trace_water");
    // The environment the furnace is closed by: the stand-in sky's colour in every direction.
    const f64 sky[3] = {static_cast<f64>(k_sky.x), static_cast<f64>(k_sky.y),
                        static_cast<f64>(k_sky.z)};
    f64 mean[3][3] = {};
    f64 sheet[3] = {};  // the whole sheet's, by the references, summed over the same pixels
    u32 count[3] = {};
    for (u32 py = 0; py < k_height; ++py) {
      for (u32 px = 0; px < k_width; ++px) {
        const Third third = third_of(px, py);
        if (third == Third::None) continue;
        const u32 r = static_cast<u32>(third);
        const u32 p = (py * k_width + px) * 4;
        for (u32 ch = 0; ch < 3; ++ch)
          mean[r][ch] += static_cast<f64>(furnace.hdr[p + ch]);
        ++count[r];
        if (third != Third::Whole) continue;
        f64 x = 0.0;
        f64 z = 0.0;
        REQUIRE(ground_point(px, py, x, z));
        const brdf_ref::Dvec3 back = sheet_return(water, x, z);
        sheet[0] += back.x * sky[0];
        sheet[1] += back.y * sky[1];
        sheet[2] += back.z * sky[2];
      }
    }
    for (u32 r = 0; r < 3; ++r) {
      REQUIRE(count[r] > 300u);
      MESSAGE(std::string(quality == WaterQuality::High ? "high" : "low")
              << " tier, third " << r << ": returned " << mean[r][0] / (count[r] * sky[0]) << ", "
              << mean[r][1] / (count[r] * sky[1]) << ", " << mean[r][2] / (count[r] * sky[2]));
      for (u32 ch = 0; ch < 3; ++ch) {
        CHECK(mean[r][ch] > 0.0);
        CHECK(mean[r][ch] <= count[r] * sky[ch]);
      }
    }
    if (quality != WaterQuality::High) continue;  // the low tier draws a film, not a sheet
    f64 worst = 0.0;
    for (u32 ch = 0; ch < 3; ++ch) {
      REQUIRE(sheet[ch] > 0.0);
      worst = std::max(worst, std::fabs(mean[0][ch] / sheet[ch] - 1.0));
    }
    MESSAGE("the whole sheet's return against the references': worst channel apart by " << worst);
    CHECK(worst <= k_agree_return);
  }
}

#endif  // ENGINE_WATER_TESTS_DUNES
