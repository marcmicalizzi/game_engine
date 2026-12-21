// Which settings changes a running renderer swaps and which it rebuilds (roadmap R405, its second
// part; settings_swap.h; renderer.md, "A settings change swapped at a frame's boundary"). What
// must hold, off the device: a change of the shadow maps alone — on or off, how many cascades, how
// large, how far — on a path that draws maps is a swap; the same settings are unchanged; and any
// other difference, or a change of the maps that moves the rays, is a rebuild, today's path.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_swap.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/settings_swap.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;

// A heightfield with no water, no sky and no generated mesh, lit by the default sun: what the
// maps shadow.
SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

FrameDesc looking() {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.dt_s = 1.0 / 60.0;
  return frame;
}

// A device that can draw the maps and has no rays: what `--shadows auto` resolves to maps on.
gfx::DeviceFeatures maps_device() {
  gfx::DeviceFeatures features;
  features.mesh_shader = true;
  features.buffer_int64_atomics = true;
  return features;
}

// A device with ray queries as well, for a change that moves the rays.
gfx::DeviceFeatures ray_device() {
  gfx::DeviceFeatures features = maps_device();
  features.ray_query = true;
  features.acceleration_structure = true;
  features.cluster_acceleration_structure = true;  // what traced shadows ask of a device
  return features;
}

ResolvedSettings resolved_for(const RenderSettings& asked, const gfx::DeviceFeatures& features) {
  ResolvedSettings out;
  resolve_settings(asked, features, nullptr, out);
  return out;
}

RenderSettings with_shadows(ShadowMode mode) {
  RenderSettings asked;
  asked.shadows = mode;
  return asked;
}

}  // namespace

TEST_CASE("renderer: a change of the shadow maps alone is a swap") {
  const gfx::DeviceFeatures device = maps_device();
  const ResolvedSettings off = resolved_for(with_shadows(ShadowMode::Off), device);
  const ResolvedSettings csm = resolved_for(with_shadows(ShadowMode::Cascaded), device);
  REQUIRE_FALSE(off.csm);
  REQUIRE(csm.csm);
  CHECK(settings_change(off, off) == SettingsChange::unchanged);
  CHECK(settings_change(csm, csm) == SettingsChange::unchanged);
  CHECK(settings_change(off, csm) == SettingsChange::swap);
  CHECK(settings_change(csm, off) == SettingsChange::swap);

  // Another count of cascades, another size, another reach: a swap.
  RenderSettings two = with_shadows(ShadowMode::Cascaded);
  two.shadow_cascades = 2;
  const ResolvedSettings csm2 = resolved_for(two, device);
  REQUIRE(csm2.shadow_cascades == 2);
  CHECK(settings_change(csm, csm2) == SettingsChange::swap);
  RenderSettings small = with_shadows(ShadowMode::Cascaded);
  small.shadow_map = k_default_shadow_map / 2;
  CHECK(settings_change(csm, resolved_for(small, device)) == SettingsChange::swap);
  RenderSettings near = with_shadows(ShadowMode::Cascaded);
  near.shadow_distance = 40.0f;
  CHECK(settings_change(csm, resolved_for(near, device)) == SettingsChange::swap);
}

TEST_CASE("renderer: a change of anything but the maps is a rebuild") {
  const gfx::DeviceFeatures device = maps_device();
  const ResolvedSettings csm = resolved_for(with_shadows(ShadowMode::Cascaded), device);
  // The culling: the same maps, another pass.
  RenderSettings no_occlusion = with_shadows(ShadowMode::Cascaded);
  no_occlusion.occlusion = false;
  CHECK(settings_change(csm, resolved_for(no_occlusion, device)) == SettingsChange::rebuild);
  // The rasterizer: the vertex path draws the same maps with other pipelines and other runs.
  RenderSettings vertex = with_shadows(ShadowMode::Cascaded);
  vertex.raster = RasterMode::Vertex;
  CHECK(settings_change(csm, resolved_for(vertex, device)) == SettingsChange::rebuild);
}

// The rest is compared whole (`ResolvedSettings`' own equality): a field no list names — here the
// white balance's degree, what a tunable changed since the load would move — makes a rebuild, and
// the pair account, which the GPU scene's resolve alone carries, does not.
TEST_CASE("renderer: a change of the maps compares every other resolved field") {
  const gfx::DeviceFeatures device = maps_device();
  const ResolvedSettings off = resolved_for(with_shadows(ShadowMode::Off), device);
  const ResolvedSettings csm = resolved_for(with_shadows(ShadowMode::Cascaded), device);
  ResolvedSettings drawn = off;
  drawn.pairs.instances = 7;  // the scene's account; the caller's `csm` has none
  CHECK(settings_change(drawn, csm) == SettingsChange::swap);
  ResolvedSettings moved = csm;
  moved.white_degree = off.white_degree + 0.5f;
  CHECK(settings_change(drawn, moved) == SettingsChange::rebuild);
  ResolvedSettings provider = csm;
  provider.reconstruction_provider[0] = 'x';
  CHECK(settings_change(drawn, provider) == SettingsChange::rebuild);
}

TEST_CASE("renderer: a change of the maps that moves the rays is a rebuild") {
  const gfx::DeviceFeatures device = ray_device();
  const ResolvedSettings off = resolved_for(with_shadows(ShadowMode::Off), device);
  const ResolvedSettings rays = resolved_for(with_shadows(ShadowMode::RayTraced), device);
  REQUIRE(rays.shadows);
  CHECK(settings_change(off, rays) == SettingsChange::rebuild);
  CHECK(settings_change(rays, off) == SettingsChange::rebuild);
}

TEST_CASE("renderer: the maps' settings are copied whole and nothing else") {
  const gfx::DeviceFeatures device = maps_device();
  ResolvedSettings to = resolved_for(with_shadows(ShadowMode::Off), device);
  RenderSettings asked = with_shadows(ShadowMode::Cascaded);
  asked.shadow_cascades = 3;
  asked.occlusion = false;
  const ResolvedSettings from = resolved_for(asked, device);
  copy_map_settings(to, from);
  CHECK(to.csm == from.csm);
  CHECK(to.shadow_cascades == 3);
  CHECK(to.settings.shadows == ShadowMode::Cascaded);
  CHECK(to.settings.shadow_cascades == 3);
  CHECK(to.settings.occlusion);  // not the maps'
  CHECK(std::string(settings_change_name(SettingsChange::swap)) == "swap");
}

// On the device: a renderer loaded with no maps and asked for them draws, from the swap on, what a
// renderer loaded with them draws; asked back, what one loaded without them draws. Frames before
// the ask are drawn so the swap happens in play, with the cascades' room made on its frame.
TEST_CASE("renderer: a renderer swapped to the maps draws what one loaded with them draws") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  // The hardware rasterizer, so the maps are drawn whatever the device's rays.
  RenderSettings asked_off = with_shadows(ShadowMode::Off);
  RenderSettings asked_csm = with_shadows(ShadowMode::Cascaded);
  ResolvedSettings off;
  ResolvedSettings csm;
  resolve_settings(asked_off, device.features(), &data, off);
  resolve_settings(asked_csm, device.features(), &data, csm);
  if (check_availability(csm, device.features()) != RenderAvailability::Ok || !csm.csm) {
    MESSAGE("skipped: the cascaded maps are unavailable on this device");
    return;
  }
  REQUIRE(settings_change(off, csm) == SettingsChange::swap);
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;

  // The pictures of renderers loaded each way, two frames each.
  const auto loaded_picture = [&](const ResolvedSettings& resolved, CapturedFrame& out) {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, out, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, out, &error), error);
    renderer.destroy();
    scene.destroy();
  };
  CapturedFrame want_off;
  CapturedFrame want_csm;
  loaded_picture(off, want_off);
  loaded_picture(csm, want_csm);
  REQUIRE(want_off.color != want_csm.color);  // the maps darken something

  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, off, &error), error);
  SceneRenderer renderer;
  REQUIRE_MESSAGE(renderer.create(device, scene, off, rd, &error), error);
  // Asked before any frame: the first frame's start swaps, and the two frames are the maps'.
  REQUIRE_MESSAGE(renderer.request_settings(csm, &error), error);
  renderer.finish_settings_swap();
  CHECK(renderer.settings_swap_state() == gfx::PipelineSwapState::pending);
  CapturedFrame got;
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
  CHECK(renderer.settings_swaps() == 1);
  CHECK(renderer.settings_swap_state() == gfx::PipelineSwapState::idle);
  CHECK(renderer.settings().csm);
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
  CHECK(got.ids == want_csm.ids);
  CHECK(got.color == want_csm.color);

  // Asked back to none in play, after frames drawn with them: the next two are the plain ones'.
  REQUIRE_MESSAGE(renderer.request_settings(off, &error), error);
  renderer.finish_settings_swap();
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
  CHECK(renderer.settings_swaps() == 2);
  CHECK_FALSE(renderer.settings().csm);
  CHECK(got.ids == want_off.ids);
  CHECK(got.color == want_off.color);

  // A change that is not the maps' is refused, and the renderer draws on as it was. The cull's
  // occlusion pass, because it is a change on every device: the vertex path asked of a device with
  // no mesh shaders is the path it already draws, a request that changes nothing and is taken.
  RenderSettings asked_other = asked_off;
  asked_other.occlusion = !asked_off.occlusion;
  ResolvedSettings other;
  resolve_settings(asked_other, device.features(), &data, other);
  REQUIRE(settings_change(off, other) == SettingsChange::rebuild);
  std::string why;
  CHECK_FALSE(renderer.request_settings(other, &why));
  CHECK_FALSE(why.empty());
  CHECK(renderer.settings_swaps() == 2);
  renderer.destroy();
  scene.destroy();
}

// On the device, the vertex path (the indexed draw's headers, records and indices where the device
// has them) and, in the second round, every instance deformed (the pool's per-run blocks, slots and
// dispatch arguments and the mesh table): a renderer loaded with four cascades and swapped to two
// draws what one loaded with two draws, and swapped back what one loaded with four draws by then.
// Four first, so the pool the load made fits both counts. The rounds draw on with the clock, so
// the second change is compared with a renderer that drew four frames.
TEST_CASE("renderer: a renderer on the vertex path swapped between cascade counts draws the same") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("skipped: no Vulkan device: " << error);
    return;
  }
  if (!device.features().buffer_int64_atomics) {
    MESSAGE("skipped: " << device.adapter().name << " has no 64-bit buffer atomics");
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  for (const bool deform : {false, true}) {
    CAPTURE(deform);
    RenderSettings asked4 = with_shadows(ShadowMode::Cascaded);
    asked4.raster = RasterMode::Vertex;
    asked4.shadow_cascades = 4;
    if (deform) {
      asked4.deform = true;
      asked4.deform_kind = gfx::k_deform_wave;
      asked4.deform_amplitude = 0.04f;
    }
    RenderSettings asked2 = asked4;
    asked2.shadow_cascades = 2;
    ResolvedSettings csm4;
    ResolvedSettings csm2;
    resolve_settings(asked4, device.features(), &data, csm4);
    resolve_settings(asked2, device.features(), &data, csm2);
    if (check_availability(csm4, device.features()) != RenderAvailability::Ok || !csm4.csm ||
        !csm4.vertex_path) {
      MESSAGE("skipped: the cascaded maps on the vertex path are unavailable on this device");
      return;
    }
    MESSAGE("vertex path, indexed draw " << csm4.vertex_indexed << ", deform pass "
                                         << csm4.deform_pass);
    // The round holds what it is for: the pool's pass in the deformed round and not in the plain
    // one, and the indexed draw wherever the device can make it.
    REQUIRE(csm4.deform_pass == deform);
    if (device.features().geometry_shader && device.features().full_draw_index_uint32)
      REQUIRE(csm4.vertex_indexed);
    REQUIRE(csm4.shadow_cascades == 4);
    REQUIRE(csm2.shadow_cascades == 2);
    REQUIRE(settings_change(csm4, csm2) == SettingsChange::swap);

    const auto loaded_picture = [&](const ResolvedSettings& resolved, u32 frames,
                                    CapturedFrame& out) {
      GpuScene scene;
      REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
      SceneRenderer renderer;
      REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
      for (u32 f = 0; f < frames; ++f)
        REQUIRE_MESSAGE(renderer.capture(looking(), channels, out, &error), error);
      renderer.destroy();
      scene.destroy();
    };
    CapturedFrame want2;
    CapturedFrame want4;
    loaded_picture(csm2, 2, want2);
    loaded_picture(csm4, 4, want4);
    if (want2.color == want4.color) MESSAGE("two and four cascades draw the same bytes here");

    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, csm4, &error), error);
    SceneRenderer renderer;
    REQUIRE_MESSAGE(renderer.create(device, scene, csm4, rd, &error), error);
    REQUIRE_MESSAGE(renderer.request_settings(csm2, &error), error);
    renderer.finish_settings_swap();
    CapturedFrame got;
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
    CHECK(renderer.settings_swaps() == 1);
    CHECK_FALSE(renderer.settings_swap_failed());
    CHECK(renderer.settings().shadow_cascades == 2);
    CHECK(scene.shadow_cascades() == 2);
    CHECK(got.ids == want2.ids);
    CHECK(got.color == want2.color);

    REQUIRE_MESSAGE(renderer.request_settings(csm4, &error), error);
    renderer.finish_settings_swap();
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, got, &error), error);
    CHECK(renderer.settings_swaps() == 2);
    CHECK_FALSE(renderer.settings_swap_failed());
    CHECK(renderer.settings().shadow_cascades == 4);
    CHECK(scene.shadow_cascades() == 4);
    CHECK(got.ids == want4.ids);
    CHECK(got.color == want4.color);
    renderer.destroy();
    scene.destroy();
  }
}
