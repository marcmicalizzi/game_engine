// Lamps in the maps (lamp_shadow_maps.h, gfx/lamp_shadow_map.h; docs/subsystems/renderer.md, the
// section of that name; roadmap R461): off by default and then in no setting, no atlas and no
// pipeline; which of a frame's lamps get a map and how each is fit; the receiver's depth over a
// tile, which the shader reads by the same arithmetic — and on a device, a spot lamp over a cube
// held to the BSDF's CPU reference (brdf_reference.h) with the lamp taken away inside the cube's
// shadow, on both rasterizers, posed and rigid.

#include "shadow_fixture.h"

#include <core/base/macros.h>
#include <core/log/log.h>
#include <domain/gfx/lamp_shadow_map.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/lamp_shadow_maps.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings_swap.h>

#include <doctest/doctest.h>

#include <brdf_reference.h>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>

using namespace engine;
using namespace engine::renderer;

namespace {

namespace fx = engine::renderer::shadow_fixture;

// The switch, back at its default when the case leaves.
struct LampMaps {
  explicit LampMaps(u32 count) { set(count); }
  ~LampMaps() { (void)tunables::apply_overrides("renderer.shadow.lamp_maps=0"); }
  ENGINE_NON_COPYABLE(LampMaps);
  static void set(u32 count) {
    const std::string line = "renderer.shadow.lamp_maps=" + std::to_string(count);
    REQUIRE(tunables::apply_overrides(line.c_str()));
  }
};

gfx::DeviceFeatures maps_device() {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  return features;
}

gfx::DeviceFeatures ray_device() {
  gfx::DeviceFeatures features = maps_device();
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;
  return features;
}

ResolvedSettings resolved_for(ShadowMode mode, const gfx::DeviceFeatures& features,
                              u32 cascades = k_default_shadow_cascades,
                              u32 shadow_map = k_default_shadow_map) {
  RenderSettings asked;
  asked.shadows = mode;
  asked.shadow_cascades = cascades;
  asked.shadow_map = shadow_map;
  ResolvedSettings out;
  resolve_settings(asked, features, nullptr, out);
  return out;
}

constexpr f32 k_radians = 3.14159265f / 180.0f;

gfx::ResolveLight spot(Vec3 at, Vec3 axis, f32 outer_degrees, f32 reach) {
  gfx::ResolveLight light{};
  light.position_radius = Vec4{at, reach};
  light.color_intensity = Vec4{1.0f, 1.0f, 1.0f, 10.0f};
  light.direction_type = Vec4{normalize(axis), gfx::k_light_spot};
  light.spot = Vec4{std::cos(0.5f * outer_degrees * k_radians),
                    std::cos(outer_degrees * k_radians), 0.0f, 0.0f};
  return light;
}

bool has_constant(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return true;
  return false;
}

}  // namespace

TEST_CASE("renderer: lamps have no maps by default and only the cascaded maps may give them any") {
  CHECK(shadow_lamp_maps_tunable() == 0u);
  const ResolvedSettings off = resolved_for(ShadowMode::Cascaded, maps_device());
  REQUIRE(off.csm);
  CHECK(off.lamp_maps == 0u);
  CHECK(off.shadow_runs() == off.shadow_cascades);
  CHECK(shadow_atlas_tiles(off.shadow_cascades, off.lamp_maps) == off.shadow_cascades);

  const LampMaps on(3);
  const ResolvedSettings maps = resolved_for(ShadowMode::Cascaded, maps_device());
  REQUIRE(maps.csm);
  CHECK(maps.lamp_maps == 3u);
  CHECK(maps.shadow_runs() == maps.shadow_cascades + 3u);
  CHECK(shadow_atlas_tiles(maps.shadow_cascades, maps.lamp_maps) == maps.shadow_cascades + 1u);
  // `auto` on a card without ray queries draws the maps, and so the lamps'.
  CHECK(resolved_for(ShadowMode::Auto, maps_device()).lamp_maps == 3u);
  // A frame with no maps has none, nor one that traces: its lamps' shadows are the rays'.
  CHECK(resolved_for(ShadowMode::Off, maps_device()).lamp_maps == 0u);
  const ResolvedSettings rays = resolved_for(ShadowMode::RayTraced, ray_device());
  REQUIRE(rays.shadows);
  CHECK(rays.lamp_maps == 0u);
  CHECK(rays.shadow_runs() == 0u);
  const ResolvedSettings both = resolved_for(ShadowMode::Hybrid, ray_device());
  REQUIRE(both.hybrid);
  CHECK(both.lamp_maps == 0u);
  CHECK(both.shadow_runs() == both.shadow_cascades);
  // Four cascades of the largest map fill an image's width; the lamps' square would not fit.
  CHECK(resolved_for(ShadowMode::Cascaded, maps_device(), 4, k_max_shadow_map).lamp_maps == 0u);
  CHECK(resolved_for(ShadowMode::Cascaded, maps_device(), 3, k_max_shadow_map).lamp_maps == 3u);
}

TEST_CASE("renderer: a change of the lamps' maps is a rebuild and one of the cascades is not") {
  const ResolvedSettings none = resolved_for(ShadowMode::Cascaded, maps_device());
  const LampMaps on(2);
  const ResolvedSettings four = resolved_for(ShadowMode::Cascaded, maps_device());
  const ResolvedSettings two = resolved_for(ShadowMode::Cascaded, maps_device(), 2);
  REQUIRE(four.lamp_maps == 2u);
  REQUIRE(two.lamp_maps == 2u);
  CHECK(settings_change(none, four) == SettingsChange::rebuild);
  CHECK(settings_change(four, two) == SettingsChange::swap);
}

TEST_CASE("renderer: kept cascades are refused in one line while the lamps have maps") {
  constexpr const char* k_cache = "renderer.shadow.cascade_cache";
  // The switch is R49's: a build without it has this one for the length of the case.
  std::optional<tunables::Bool> stand_in;
  if (tunables::find(k_cache) == nullptr) stand_in.emplace(k_cache, false, "a case's stand-in");
  struct CacheOff {
    ~CacheOff() { (void)tunables::apply_overrides("renderer.shadow.cascade_cache=false"); }
  } cache_off;
  struct CaptureLog {
    log::RingSink sink{256};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  const auto refusals = [&capture] {
    u32 lines = 0;
    capture.sink.for_each(0, [&lines](const log::RingSink::Entry& entry) {
      if (entry.message.find("renderer.shadow.cascade_cache") == std::string_view::npos) return;
      ++lines;
      CHECK(entry.level == log::Level::Warn);
      CHECK(entry.message.find("renderer.shadow.lamp_maps") != std::string_view::npos);
    });
    return lines;
  };

  const LampMaps on(2);
  const ResolvedSettings lamps = resolved_for(ShadowMode::Cascaded, maps_device());
  REQUIRE(lamps.lamp_maps == 2u);
  CHECK_FALSE(lamps.may_keep_cascades());
  CHECK(refusals() == 0u);  // nobody asked for the cache

  // The cache asked for second: one line, and what is drawn is what was drawn.
  REQUIRE(tunables::apply_overrides("renderer.shadow.cascade_cache=true"));
  const ResolvedSettings both = resolved_for(ShadowMode::Cascaded, maps_device());
  CHECK(refusals() == 1u);
  CHECK(both.lamp_maps == 2u);
  CHECK(both.shadow_runs() == lamps.shadow_runs());
  CHECK_FALSE(both.may_keep_cascades());
  CHECK(settings_change(lamps, both) == SettingsChange::unchanged);

  // The cache alone may keep, and nothing is said; nor is it where no lamp can have a map.
  LampMaps::set(0);
  CHECK(resolved_for(ShadowMode::Cascaded, maps_device()).may_keep_cascades());
  CHECK(refusals() == 1u);
  LampMaps::set(1);
  CHECK(resolved_for(ShadowMode::RayTraced, ray_device()).may_keep_cascades());
  CHECK(refusals() == 1u);
  // The lamps asked for second: the cache yields all the same.
  const ResolvedSettings second = resolved_for(ShadowMode::Cascaded, maps_device());
  CHECK(refusals() == 2u);
  CHECK(second.lamp_maps == 1u);
  CHECK_FALSE(second.may_keep_cascades());
}

TEST_CASE("renderer: the lamps' maps move no pipeline while off and never a traced one") {
  ScenePipelineFacts facts;
  for (const bool water : {false, true}) {
    for (const bool shadows : {false, true}) {
      CAPTURE(water);
      CAPTURE(shadows);
      facts.water = water;
      const ResolvePipelineChoice off = resolve_pipeline_choice(facts, shadows, 0);
      const LampMaps maps(1);
      const ResolvePipelineChoice on = resolve_pipeline_choice(facts, shadows, 0);
      CHECK_FALSE(has_constant(off.specialization, gfx::k_spec_scene_lamp_maps));
      CHECK(has_constant(on.specialization, gfx::k_spec_scene_lamp_maps) == !shadows);
      CHECK(on.specialization.count == off.specialization.count + (shadows ? 0u : 1u));
      CHECK(std::string(on.module) == std::string(off.module));
    }
  }
}

TEST_CASE("renderer: a spot lamp's map holds its cone from near to far inside the filter's guard") {
  constexpr u32 k_map = 2048;
  const Vec3 at{1.0f, 3.0f, -5.0f};
  const Vec3 axis = normalize(Vec3{0.3f, -1.0f, 0.2f});
  const gfx::ResolveLight light = spot(at, axis, 40.0f, 12.0f);
  LampShadowMaps lamps;
  fit_lamp_shadow_maps(std::span<const gfx::ResolveLight>(&light, 1), 0, 4, 4, k_map, lamps);
  REQUIRE(lamps.count == 1u);
  CHECK(lamps.too_wide == 0u);
  CHECK(lamps.side == k_map / 2);
  const gfx::LampShadowMap& map = lamps.maps[0];
  CHECK(map.owner == 1u);
  CHECK(map.x == 4 * k_map);
  CHECK(map.y == 0u);
  const f32 res = static_cast<f32>(lamps.side);
  const Mat4 view_proj = gfx::lamp_map_view_proj(map);
  const Vec3 right = map.right.xyz();
  const Vec3 up = map.up.xyz();
  // The axes are a frame with the cascades' winding: right by up points back at the lamp.
  CHECK(dot(cross(right, up), axis) == doctest::Approx(-1.0f).epsilon(1e-4));

  // Along the axis: the middle of the tile, depth 1 where the map begins and 0 at the reach.
  for (const f32 d : {k_lamp_map_min_near_m, 1.0f, 12.0f}) {
    CAPTURE(d);
    const Vec4 clip = view_proj * Vec4{at + axis * d, 1.0f};
    CHECK(clip.w == doctest::Approx(d).epsilon(1e-3));
    CHECK(std::fabs(clip.x / clip.w) < 1e-3f);
    CHECK(std::fabs(clip.y / clip.w) < 1e-3f);
    const f32 want = d == k_lamp_map_min_near_m ? 1.0f : d == 12.0f ? 0.0f : -1.0f;
    if (want >= 0.0f) CHECK(clip.z / clip.w == doctest::Approx(want).epsilon(1e-3));
  }
  // The cone's edge, all round, three texels inside the tile: the filter reads two past a point,
  // and the point moves by under half of one.
  for (u32 k = 0; k < 8; ++k) {
    const f32 turn = static_cast<f32>(k) * 45.0f * k_radians;
    const Vec3 across = right * std::cos(turn) + up * std::sin(turn);
    const Vec3 p = at + (axis + across * std::tan(40.0f * k_radians)) * 4.0f;
    const gfx::LampMapLookup look =
        gfx::lamp_map_lookup(map, lamps.side, p, axis * -1.0f, k_shadow_max_slope);
    CAPTURE(k);
    CHECK(look.inside);
    CHECK(look.u >= 2.4f);
    CHECK(look.v >= 2.4f);
    CHECK(look.u <= res - 3.4f);
    CHECK(look.v <= res - 3.4f);
  }
  // The shader's place is the matrix's, texel for texel, rows from the top.
  const Vec3 p = at + axis * 5.0f + right * 1.7f + up * 0.9f;
  const Vec4 clip = view_proj * Vec4{p, 1.0f};
  const gfx::LampMapLookup look =
      gfx::lamp_map_lookup(map, lamps.side, p, axis * -1.0f, k_shadow_max_slope);
  CHECK(look.u == doctest::Approx((clip.x / clip.w * 0.5f + 0.5f) * res - 0.5f).epsilon(1e-4));
  CHECK(look.v == doctest::Approx((0.5f - clip.y / clip.w * 0.5f) * res - 0.5f).epsilon(1e-4));
  CHECK(look.z == doctest::Approx(clip.z / clip.w).epsilon(1e-3));
}

TEST_CASE("renderer: a flat receiver's depth over a lamp's tile is a plane its normal gives") {
  const Vec3 at{0.5f, 2.5f, -3.0f};
  const gfx::ResolveLight light = spot(at, Vec3{0.4f, -1.0f, 0.1f}, 50.0f, 9.0f);
  LampShadowMaps lamps;
  fit_lamp_shadow_maps(std::span<const gfx::ResolveLight>(&light, 1), 0, 1, 2, 1024, lamps);
  REQUIRE(lamps.count == 1u);
  const Vec3 normal = normalize(Vec3{0.1f, 1.0f, -0.2f});
  const Vec3 t0 = normalize(cross(normal, Vec3{1.0f, 0.0f, 0.0f}));
  const Vec3 t1 = cross(normal, t0);
  const Vec3 origin{1.2f, 0.0f, -2.8f};
  const gfx::LampMapLookup a =
      gfx::lamp_map_lookup(lamps.maps[0], lamps.side, origin, normal, 1.0e6f);
  REQUIRE(a.inside);
  for (u32 k = 0; k < 6; ++k) {
    const f32 turn = static_cast<f32>(k) * 60.0f * k_radians;
    const Vec3 p = origin + t0 * (0.4f * std::cos(turn)) + t1 * (0.4f * std::sin(turn));
    const gfx::LampMapLookup b =
        gfx::lamp_map_lookup(lamps.maps[0], lamps.side, p, normal, 1.0e6f);
    CAPTURE(k);
    REQUIRE(b.inside);
    const f32 predicted = a.z + a.dzdu * (b.u - a.u) + a.dzdv * (b.v - a.v);
    // Exact in the reals; f32 leaves a few thousandths of what the depth changed by.
    CHECK(std::fabs(predicted - b.z) <= 5e-3f * std::fabs(b.z - a.z) + 1e-7f);
  }
}

TEST_CASE("renderer: the nearest spot lamps get the maps past those that cannot have one") {
  const Vec3 down{0.0f, -1.0f, 0.0f};
  gfx::ResolveLight lights[8] = {
      spot(Vec3{0.0f, 1.0f, 0.0f}, down, 30.0f, 8.0f),    // 0: before the lamps, not one of them
      spot(Vec3{0.0f, 3.0f, -40.0f}, down, 30.0f, 8.0f),  // 1: far
      spot(Vec3{0.0f, 3.0f, -20.0f}, down, 30.0f, 8.0f),  // 2
      spot(Vec3{0.0f, 3.0f, -2.0f}, down, 80.0f, 8.0f),   // 3: too wide for one map
      spot(Vec3{0.0f, 3.0f, -1.0f}, down, 30.0f, 8.0f),   // 4: a point lamp, below
      spot(Vec3{0.0f, 3.0f, -6.0f}, down, 30.0f, 8.0f),   // 5: the eye is in its reach
      spot(Vec3{0.0f, 3.0f, -5.0f}, down, 30.0f, 8.0f),   // 6: and in this one's, which is nearer
      spot(Vec3{0.0f, 3.0f, -20.0f}, down, 30.0f, 8.0f),  // 7: the same place as 2
  };
  lights[4].direction_type.w = 0.0f;
  LampShadowMaps lamps;
  const std::span<const gfx::ResolveLight> all(lights, 8);
  fit_lamp_shadow_maps(all, 1, 4, 3, 512, lamps);
  REQUIRE(lamps.count == 4u);
  CHECK(lamps.too_wide == 1u);
  CHECK(lamps.maps[0].owner == 7u);  // the index plus one
  CHECK(lamps.maps[1].owner == 6u);
  CHECK(lamps.maps[2].owner == 3u);
  CHECK(lamps.maps[3].owner == 8u);  // a tie keeps the array's order
  // The four quarters of the square right of the three cascades', none over another.
  const u32 side = 256;
  CHECK(lamps.side == side);
  for (u32 m = 0; m < 4; ++m) {
    CAPTURE(m);
    CHECK(lamps.maps[m].x == 3u * 512u + (m & 1u) * side);
    CHECK(lamps.maps[m].y == (m >> 1) * side);
  }
  // Fewer asked: the nearest of them. None asked, or no lamps: none.
  fit_lamp_shadow_maps(all, 1, 1, 3, 512, lamps);
  REQUIRE(lamps.count == 1u);
  CHECK(lamps.maps[0].owner == 7u);
  fit_lamp_shadow_maps(all, 1, 0, 3, 512, lamps);
  CHECK(lamps.count == 0u);
  fit_lamp_shadow_maps(all, 8, 4, 3, 512, lamps);
  CHECK(lamps.count == 0u);
  // An unlit spot, and one that ends inside its own globe, are no candidates.
  gfx::ResolveLight unlit = lights[6];
  unlit.color_intensity.w = 0.0f;
  CHECK_FALSE(lamp_map_candidate(unlit));
  gfx::ResolveLight globe = lights[6];
  globe.spot.z = 5.0f;
  CHECK_FALSE(lamp_map_candidate(globe));
  CHECK(lamp_map_candidate(lights[6]));
  // The kind is a range, as the shader reads it: a value a little over a spot's is a spot, and a
  // light at infinity is none.
  gfx::ResolveLight kind = lights[6];
  kind.direction_type.w = 1.001f;
  CHECK(lamp_map_candidate(kind));
  kind.direction_type.w = gfx::k_light_directional;
  CHECK_FALSE(lamp_map_candidate(kind));
}

TEST_CASE("renderer: the lamps' runs follow the cascades' with a view and a tile of their own") {
  const Vec3 down{0.0f, -1.0f, 0.0f};
  const gfx::ResolveLight light = spot(Vec3{0.0f, 3.0f, -6.0f}, down, 30.0f, 8.0f);
  LampShadowMaps lamps;
  fit_lamp_shadow_maps(std::span<const gfx::ResolveLight>(&light, 1), 0, 2, 4, 1024, lamps);
  REQUIRE(lamps.count == 1u);
  // A frame that drew three of its four cascades: the lamp's run is the fourth, its tile where the
  // atlas keeps it.
  ShadowCascades cascades;
  cascades.count = 3;
  cascades.cascades[2].texel_world = 0.25f;
  CHECK(shadow_run_view(cascades, lamps, 2).texel_world == 0.25f);
  CHECK(shadow_run_view(cascades, lamps, 3).texel_world == 0.0f);
  const ShadowTile sun = shadow_run_tile(cascades, lamps, 1024, 2);
  CHECK(sun.x == 2048u);
  CHECK(sun.y == 0u);
  CHECK(sun.side == 1024u);
  const ShadowTile lamp = shadow_run_tile(cascades, lamps, 1024, 3);
  CHECK(lamp.x == 4096u);
  CHECK(lamp.y == 0u);
  CHECK(lamp.side == 512u);
  // The block, and the word in the cascades' that says it follows.
  gfx::ShadowMapParams maps;
  shadow_map_params(cascades, 0, shadow_atlas_tiles(4, 2), 0, maps);
  CHECK(maps.light_right.w == 0.0f);  // with the switch off nothing touches it
  CHECK(maps.tiles == 5u);
  gfx::LampMapParams params;
  lamp_map_params(lamps, maps, params);
  CHECK(maps.light_right.w == 1.0f);
  CHECK(params.count == 1u);
  CHECK(params.side == 512u);
  CHECK(params.bias_texels == k_shadow_bias_texels);
  CHECK(params.maps[0].owner == 1u);
  CHECK(params.maps[1].owner == 0u);  // no light's: `shadow_visibility` names them from 1
}

namespace {

// The lamp and the cube, in the fixture's own frame (shadow_fixture.h): the cube floats from half a
// metre to a metre and a half over the ground, and the lamp hangs behind it as the camera sees it,
// so the shadow lies on the ground in front.
constexpr f32 k_cube_lo[3] = {-0.5f, 0.5f, -0.5f};
constexpr f32 k_cube_hi[3] = {0.5f, 1.5f, 0.5f};
const Vec3 k_lamp_local{1.5f, 3.0f, 0.3f};
const Vec3 k_aim_local{-0.8f, 0.0f, 0.0f};
constexpr f32 k_albedo = 0.5f;
constexpr f32 k_fov_y = 60.0f * k_radians;

// Whether the segment from `a` to `b` meets the cube grown by `margin`.
bool meets_cube(brdf_ref::Dvec3 a, brdf_ref::Dvec3 b, f64 margin) {
  const f64 from[3] = {a.x, a.y, a.z};
  const f64 to[3] = {b.x, b.y, b.z};
  f64 enter = 0.0;
  f64 leave = 1.0;
  for (u32 k = 0; k < 3; ++k) {
    const f64 lo = static_cast<f64>(k_cube_lo[k]) - margin;
    const f64 hi = static_cast<f64>(k_cube_hi[k]) + margin;
    const f64 step = to[k] - from[k];
    if (std::fabs(step) < 1e-12) {
      if (from[k] < lo || from[k] > hi) return false;
      continue;
    }
    const f64 t0 = (lo - from[k]) / step;
    const f64 t1 = (hi - from[k]) / step;
    enter = std::fmax(enter, std::fmin(t0, t1));
    leave = std::fmin(leave, std::fmax(t0, t1));
  }
  return enter <= leave;
}

FireDesc fixture_lamp() {
  const Mat4 frame = fx::fixture_frame();  // a turn about y: a direction goes through it as well
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "spot";
  lamp.position = absolute(WorldPos::origin(), fx::to_world(frame, k_lamp_local));
  lamp.intensity = 40.0f;
  lamp.radius_m = 0.05f;
  lamp.direction = normalize(fx::to_world(frame, k_aim_local - k_lamp_local));
  lamp.cos_inner = std::cos(25.0f * k_radians);
  lamp.cos_outer = std::cos(35.0f * k_radians);
  return lamp;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, RasterMode raster, bool deform, const FireDesc* lamp) {
    if (!fx::make_scene(fx::Caster::cube, data, error)) return false;
    assets::Material grey;
    grey.base_color = Vec4{k_albedo, k_albedo, k_albedo, 1.0f};
    grey.metallic = 0.0f;
    grey.roughness = 1.0f;
    for (SourceMesh& source : data.sources) {
      source.data.materials.push_back(grey);
      source.part_material[0] = 0;
    }
    if (lamp != nullptr) data.lamps.push_back(*lamp);
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::Cascaded;
    settings.lights = false;  // the stand-in's two lights out: the lamp is the only one
    settings.dither = false;
    settings.deform = deform;
    settings.deform_kind = gfx::k_deform_identity;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc desc;
    desc.width = fx::k_width;
    desc.height = fx::k_height;
    desc.color_format = gfx::Format::R16G16B16A16Sfloat;
    desc.display = gfx::DisplayEncoding::Linear;
    return renderer.create(device, scene, resolved, desc, &error);
  }

  void light(CapturedFrame& out) {
    const Mat4 rotation = fx::fixture_frame();
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), fx::to_world(rotation, fx::k_eye_local));
    frame.camera.target = absolute(WorldPos::origin(), fx::to_world(rotation, fx::k_target_local));
    frame.camera.fov_y = k_fov_y;
    frame.camera.znear = 0.05f;
    CaptureChannels channels;
    channels.color = false;
    channels.light = true;
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    REQUIRE(out.light.size() == size_t{fx::k_width} * fx::k_height * 3);
  }
};

// What one ground pixel is to the lamp.
enum class Side : u8 { none, lit, shadowed, edge };

struct GroundPixel {
  Side side = Side::none;
  brdf_ref::Dvec3 lamp{};  // what the lamp adds to an unshadowed pixel, the reference's
};

// The pixel's ray against the ground, the lamp's own cone and light by the reference, and the cube
// between. **The band left out** round the shadow's edge is the filter's footprint on the ground,
// as the cascades' reference case leaves out theirs: three of the map's texels (two the taps
// reach, the point's own move, and the rest slack) at the lamp's depth, stretched by the ground's
// tilt to the lamp, and a centimetre for the positions' grid and the pixel.
GroundPixel ground_pixel(u32 px, u32 py, const FireDesc& lamp, const LampShadowMaps& maps) {
  GroundPixel out;
  const brdf_ref::Dvec3 eye = brdf_ref::dvec3(fx::k_eye_local);
  const brdf_ref::Dvec3 f = brdf_ref::normalize(brdf_ref::dvec3(fx::k_target_local) - eye);
  const brdf_ref::Dvec3 s = brdf_ref::normalize(brdf_ref::cross(f, brdf_ref::Dvec3{0.0, 1.0, 0.0}));
  const brdf_ref::Dvec3 u = brdf_ref::cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(k_fov_y));
  const f64 aspect = static_cast<f64>(fx::k_width) / fx::k_height;
  const f64 xn = (2.0 * (px + 0.5) / fx::k_width - 1.0) * t * aspect;
  const f64 yn = (1.0 - 2.0 * (py + 0.5) / fx::k_height) * t;
  const brdf_ref::Dvec3 ray = brdf_ref::normalize(f + s * xn + u * yn);
  if (ray.y > -1e-3) return out;
  const brdf_ref::Dvec3 p = eye + ray * (-eye.y / ray.y);
  // The ground's own extent (`ground_mesh`), and nothing of the cube in front of it.
  if (p.x < -3.8 || p.x > 2.8 || std::fabs(p.z) > 2.8 || meets_cube(eye, p, 0.05)) return out;
  const brdf_ref::Dvec3 at = brdf_ref::dvec3(k_lamp_local);
  const brdf_ref::Dvec3 axis = brdf_ref::normalize(brdf_ref::dvec3(k_aim_local - k_lamp_local));
  const brdf_ref::Dvec3 to_light = at - p;
  const f64 d2 = brdf_ref::dot(to_light, to_light);
  const brdf_ref::Dvec3 l = brdf_ref::normalize(to_light);
  const f64 cos_axis = brdf_ref::dot(-l, axis);
  if (cos_axis < static_cast<f64>(lamp.cos_outer) + 0.01) return out;
  const f64 along = std::sqrt(d2) * cos_axis;
  const f64 band = 3.0 * static_cast<f64>(maps.maps[0].up.w) * along / l.y + 0.01;
  u32 blocked = 0;
  for (u32 k = 0; k < 9; ++k) {
    const f64 turn = static_cast<f64>(k) * brdf_ref::k_pi / 4.0;
    const f64 r = k == 8 ? 0.0 : band;
    const brdf_ref::Dvec3 q = p + brdf_ref::Dvec3{std::cos(turn) * r, 0.0, std::sin(turn) * r};
    blocked += meets_cube(q, at, 0.0) ? 1u : 0u;
  }
  out.side = blocked == 0 ? Side::lit : blocked == 9 ? Side::shadowed : Side::edge;
  brdf_ref::Surface surface;
  surface.position = p;
  surface.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
  surface.view = brdf_ref::normalize(eye - p);
  surface.albedo = brdf_ref::splat(static_cast<f64>(k_albedo));
  surface.roughness = 1.0;
  const f64 reach = static_cast<f64>(fire_light_reach(lamp.intensity));
  const f64 cone = brdf_ref::spot_attenuation(-l, axis, static_cast<f64>(lamp.cos_inner),
                                              static_cast<f64>(lamp.cos_outer));
  out.lamp = brdf_ref::direct(
      surface, l,
      brdf_ref::splat(static_cast<f64>(lamp.intensity) * brdf_ref::distance_attenuation(d2, reach) *
                      cone));
  return out;
}

void lamp_casts(RasterMode raster, bool deform) {
  const fx::Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const FireDesc lamp = fixture_lamp();
  const LampMaps on(1);
  Rig lit;
  if (!lit.build(gpu.device, raster, deform, &lamp)) {
    REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
    MESSAGE("skipped: this rasterizer draws no cascaded maps here");
    return;
  }
  REQUIRE(lit.resolved.csm);
  REQUIRE(lit.resolved.lamp_maps == 1u);
  Rig dark;
  REQUIRE_MESSAGE(dark.build(gpu.device, raster, deform, nullptr), dark.error);
  CapturedFrame a, again, b;
  lit.light(a);
  CHECK(lit.renderer.stats().lamp_lights == 1u);
  CHECK(lit.renderer.stats().lamp_maps == 1u);
  CHECK(lit.renderer.stats().lamp_map_pairs > 0u);
  CHECK(lit.renderer.stats().lamp_map_pairs < lit.renderer.stats().shadow_pairs);
  const LampShadowMaps maps = lit.renderer.lamp_shadow_maps();
  REQUIRE(maps.count == 1u);
  lit.light(again);
  CHECK(std::memcmp(a.light.data(), again.light.data(), a.light.size() * sizeof(a.light[0])) == 0);
  dark.light(b);
  CHECK(dark.renderer.stats().lamp_maps == 0u);
  CHECK(dark.renderer.stats().lamp_map_pairs == 0u);

  // A renderer let go keeps no map: made again with the switch off it would draw their runs.
  lit.renderer.destroy();
  CHECK(lit.renderer.lamp_shadow_maps().count == 0u);
  CHECK(lit.renderer.stats().lamp_maps == 0u);

  // The other side: the same scene with the switch off, where the lamp shines through the cube.
  LampMaps::set(0);
  Rig through;
  REQUIRE_MESSAGE(through.build(gpu.device, raster, deform, &lamp), through.error);
  REQUIRE(through.resolved.lamp_maps == 0u);
  CapturedFrame c;
  through.light(c);
  // And with no lamp at all: the atlas wider by the lamps' square and the pipeline's constant leave
  // the sun's shadow and everything else its bytes.
  Rig plain;
  REQUIRE_MESSAGE(plain.build(gpu.device, raster, deform, nullptr), plain.error);
  CapturedFrame d;
  plain.light(d);
  CHECK(std::memcmp(b.light.data(), d.light.data(), b.light.size() * sizeof(b.light[0])) == 0);

  u32 held = 0, shadowed = 0, edge = 0, leaked = 0, wrong = 0, not_through = 0;
  f64 worst = 0.0;
  for (u32 py = 0; py < fx::k_height; ++py) {
    for (u32 px = 0; px < fx::k_width; ++px) {
      const GroundPixel pixel = ground_pixel(px, py, lamp, maps);
      if (pixel.side == Side::none) continue;
      if (pixel.side == Side::edge) {
        ++edge;
        continue;
      }
      const u32 i = (py * fx::k_width + px) * 3;
      const f64 expected[3] = {pixel.lamp.x, pixel.lamp.y, pixel.lamp.z};
      const auto error_of = [&](const CapturedFrame& with, u32 ch, f64 want) {
        const f64 got = static_cast<f64>(with.light[i + ch]) - static_cast<f64>(b.light[i + ch]);
        return std::fabs(got - want) / (std::fabs(want) * 0.02 + 4e-3);
      };
      for (u32 ch = 0; ch < 3; ++ch) {
        if (pixel.side == Side::shadowed) {
          // The reference with the lamp taken away: it adds nothing, to the bit.
          leaked += a.light[i + ch] != b.light[i + ch] ? 1u : 0u;
          not_through += error_of(c, ch, expected[ch]) > 1.0 ? 1u : 0u;
        } else {
          const f64 err = error_of(a, ch, expected[ch]);
          worst = std::fmax(worst, err);
          wrong += err > 1.0 ? 1u : 0u;
        }
      }
      (pixel.side == Side::shadowed ? shadowed : held) += 1;
    }
  }
  const std::string what = std::string(raster_name(raster)) + (deform ? ", posed" : ", rigid");
  MESSAGE(what << ": " << held << " lit ground pixels held to the reference (worst at " << worst
               << " of the allowance), " << shadowed << " in the cube's shadow, " << edge
               << " in the band; " << leaked << " values leaked, " << not_through
               << " not lit through with the switch off");
  CHECK(held > 3000);
  CHECK(shadowed > 800);
  CHECK(wrong == 0);
  CHECK(leaked == 0);
  CHECK(not_through == 0);
}

}  // namespace

TEST_CASE("renderer: a spot lamp's map shadows what the reference says on the hardware path") {
  lamp_casts(RasterMode::Hardware, false);
}

TEST_CASE("renderer: a spot lamp's map shadows what the reference says on the vertex path") {
  lamp_casts(RasterMode::Vertex, false);
}

TEST_CASE("renderer: a posed caster and ground cast into a spot lamp's map from the pool") {
  lamp_casts(RasterMode::Hardware, true);
}
