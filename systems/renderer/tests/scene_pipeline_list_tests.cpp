// A scene's pipelines as one list (roadmap R377; scene_pipeline_list.h; renderer.md, "Where
// pipelines are created"; docs/experiments/pipelines-before-the-first-frame.md, section 1). What
// must hold, by counts and names and never by a clock: the device's creations at a load are the
// list the scene's facts, the resolved settings and the load's settings give, entry for entry;
// none is made after the first frame; and a frame pass registered after it is counted late, by
// exactly what its registration adds to the list. The off-device cases hold the list's own rules.

#include "test_device.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline_batch.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 144;

// The early compile's case's heightfield: no water, no layered ground, no generated mesh, no sky.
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

bool before(const ScenePipeline& a, const ScenePipeline& b) {
  return a.shader != b.shader ? a.shader < b.shader : a.entry < b.entry;
}

void sort_list(Vector<ScenePipeline>& list) { std::sort(list.begin(), list.end(), &before); }

u32 count_of(const Vector<ScenePipeline>& list, const char* shader) {
  u32 n = 0;
  for (const ScenePipeline& p : list)
    n += p.shader == shader ? 1u : 0u;
  return n;
}

// A frame pass that draws nothing: what a host's late registration looks like to the renderer.
bool nothing(const FramePassContext& /*context*/, void* /*user*/, std::string* /*error*/) {
  return true;
}

}  // namespace

TEST_CASE("renderer: a scene's pipeline list follows its facts and its settings") {
  ResolvedSettings resolved;  // the defaults: no chain, no ray path, no maps
  ScenePipelineOptions options;
  ScenePipelineFacts plain;
  const Vector<ScenePipeline> base = scene_pipeline_list(plain, resolved, options);
  CHECK(count_of(base, "sky_luts") == 0);
  CHECK(count_of(base, "overlay") == 2);
  CHECK(count_of(base, "cluster_cull") == 8);

  // A sky adds its five tables and nothing else.
  ScenePipelineFacts sky = plain;
  sky.sky = true;
  const Vector<ScenePipeline> with_sky = scene_pipeline_list(sky, resolved, options);
  CHECK(with_sky.size() == base.size() + 5);
  CHECK(count_of(with_sky, "sky_luts") == 5);
  // A sky that declares a glow adds its transfer and its rows (W350); a glow with no sky, none.
  ScenePipelineFacts glow = sky;
  glow.sky_glow = true;
  CHECK(count_of(scene_pipeline_list(glow, resolved, options), "sky_luts") == 7);
  ScenePipelineFacts no_sky_glow = plain;
  no_sky_glow.sky_glow = true;
  CHECK(count_of(scene_pipeline_list(no_sky_glow, resolved, options), "sky_luts") == 0);

  // The chain's records: the cached variant and the cache's four beside the plain variant.
  ResolvedSettings chain = resolved;
  chain.rt_chain = true;
  const Vector<ScenePipeline> plain_chain = scene_pipeline_list(plain, chain, options);
  ScenePipelineFacts cached = plain;
  cached.rt_cache = true;
  const Vector<ScenePipeline> cached_chain = scene_pipeline_list(cached, chain, options);
  CHECK(count_of(plain_chain, "clas_records") == 9);
  CHECK(count_of(cached_chain, "clas_records") == 9 + 8 + 4);

  // A frame pass adds the linear resolve and the encode.
  ScenePipelineOptions passes = options;
  passes.frame_passes = true;
  const Vector<ScenePipeline> with_passes = scene_pipeline_list(plain, resolved, passes);
  CHECK(with_passes.size() == base.size() + 2);
  CHECK(count_of(with_passes, "frame_encode") == 1);
}

TEST_CASE("renderer: the resolve is chosen in one place") {
  ScenePipelineFacts facts;
  const ResolvePipelineChoice plain = resolve_pipeline_choice(facts, false, 0);
  REQUIRE(plain.module != nullptr);
  CHECK(std::string(plain.module) == "visibility_resolve");
  CHECK(std::string(resolve_pipeline_choice(facts, true, 0).module) == "visibility_resolve_rt");
  facts.water = true;
  CHECK(std::string(resolve_pipeline_choice(facts, true, 0).module) ==
        "visibility_resolve_rt_water");
  // A specialization fact moves the word and not the module.
  ScenePipelineFacts foliage;
  foliage.foliage = true;
  const ResolvePipelineChoice leaf = resolve_pipeline_choice(foliage, false, 0);
  CHECK(std::string(leaf.module) == "visibility_resolve");
  const bool same_word = leaf.specialization.count == plain.specialization.count &&
                         std::memcmp(leaf.specialization.values, plain.specialization.values,
                                     sizeof(u32) * plain.specialization.count) == 0;
  CHECK_FALSE(same_word);
}

TEST_CASE("renderer: a load creates its pipeline list, and none after the first frame") {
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
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("skipped: the default settings are unavailable on this device");
    return;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);

  Vector<gfx::PipelineCreation> creations;
  gfx::pipeline_creations(device, creations);
  const u32 first = creations.size();  // the scene's own, before the renderer
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = k_width;
  rd.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);

  // The renderer's creations, but for the bakes, which are made and used at once and are not the
  // list's (scene_pipeline_list.h).
  creations.clear();
  gfx::pipeline_creations(device, creations);
  Vector<ScenePipeline> made;
  for (u32 i = first; i < creations.size(); ++i) {
    const gfx::PipelineCreation& c = creations[i];
    if (c.shader == "alpha_coverage" || c.shader == "opacity_micromap_bake") continue;
    CHECK_MESSAGE(c.ok, c.shader << " " << c.entry);
    made.push_back(ScenePipeline{c.shader, c.entry});
  }
  Vector<ScenePipeline> listed = renderer.pipeline_list();
  sort_list(made);
  sort_list(listed);
  CHECK(made.size() == listed.size());
  for (u32 i = 0; i < std::min(made.size(), listed.size()); ++i) {
    CHECK_MESSAGE(made[i] == listed[i], "made " << made[i].shader << " " << made[i].entry
                                                << ", listed " << listed[i].shader << " "
                                                << listed[i].entry);
  }

  // Two frames: the second's start marks the first frame done, and nothing was made in play.
  CaptureChannels channels;
  channels.color = true;
  CapturedFrame frame;
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
  REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
  REQUIRE(gfx::first_frame_marked(device));
  const gfx::PipelineLateCounts played = gfx::pipeline_late_counts(device);
  CHECK(played.after_first_frame == 0);
  CHECK(played.reloaded == 0);

  // A frame pass registered now is a late creation, counted by exactly what it adds to the list.
  const usize listed_before = listed.size();
  int user = 0;
  REQUIRE_MESSAGE(
      renderer.add_frame_pass(FramePassStage::AfterResolve, &nothing, &user, "nothing", &error),
      error);
  const Vector<ScenePipeline> grown = renderer.pipeline_list();
  REQUIRE(grown.size() > listed_before);
  const gfx::PipelineLateCounts late = gfx::pipeline_late_counts(device);
  CHECK(late.after_first_frame == grown.size() - listed_before);
  CHECK(late.reloaded == 0);
  renderer.remove_frame_pass(&nothing, &user);
}

// The first-frame mark is the load's, not the device's (pipeline_batch.h, `begin_pipeline_load`):
// a second renderer made on a device that has drawn frames — engine-view's `--verify-occlusion`,
// engine-host's next `render.load` — counts its own load before its own first frame.
TEST_CASE("renderer: two loads on one device each make none after their first frame") {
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
  ResolvedSettings resolved;
  resolve_settings(RenderSettings{}, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE("skipped: the default settings are unavailable on this device");
    return;
  }
  CaptureChannels channels;
  channels.color = true;
  CapturedFrame frame;
  for (u32 load = 0; load < 2; ++load) {
    CAPTURE(load);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
    REQUIRE_MESSAGE(renderer.capture(looking(), channels, frame, &error), error);
    REQUIRE(gfx::first_frame_marked(device));
    const gfx::PipelineLateCounts counts = gfx::pipeline_late_counts(device);
    CHECK(counts.after_first_frame == 0);
    CHECK(counts.reloaded == 0);
    CHECK(counts.before_first_frame > 0);
  }
}
