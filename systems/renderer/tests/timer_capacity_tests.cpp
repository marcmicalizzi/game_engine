// The GPU timer's room (roadmap T448; docs/subsystems/renderer.md, "The timer says when it is
// full"). `gfx::GpuTimer` holds a fixed number of zones a frame, and one begun past it is timed by
// nobody: its pass is missing from the buckets and the total is short. What is held here: the
// frame's record and the summary carry how many zones a frame opened and lost (no device); the
// fullest frame this module's tests can make loses none, which is what holds the sum the renderer
// sizes its timer by; and a timer one zone too small says so.

#include "test_device.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cstring>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 180;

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

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE_MESSAGE(tunable->set_from_text(value), name);
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

struct Rig {
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const SceneData& data, const RenderSettings& settings,
             u32 timer_zones = 0) {
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.accumulation_budget = renderer_test::unstated_budget();
    rd.width = k_width;
    rd.height = k_height;
    rd.timer_zones = timer_zones;
    return renderer.create(device, scene, resolved, rd, &error);
  }

  bool fly(const FrameDesc& frame) {
    renderer.begin_frame();
    return renderer.submit_frame(frame, &error) != 0;
  }
};

// The renderer's own hills, for the cases that need any frame at all.
SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

// At noon of the scene's first day, so a sky's sun is up and its passes trace.
FrameDesc looking(const SceneData& data, u32 f) {
  FrameDesc frame;
  const Vec3 back{0.6f * data.radius, 0.35f * data.radius, 0.6f * data.radius};
  frame.camera.position = absolute(data.center, back);
  frame.camera.target = data.center;
  frame.frame_index = f;
  frame.dt_s = 1.0 / 60.0;
  frame.world_time_s = static_cast<f64>(f) / 60.0;
  frame.sky_time_s = 12.0 * 3600.0 + frame.world_time_s;
  return frame;
}

// A host's passes stood in for: `zones` transfer passes writing a buffer of its own, a timer zone
// each. As a frame pass with six it is the medium's shape (systems/volumetrics, which this module
// does not link), as a frame step with one a host's step.
struct StandIn {
  const gfx::Device* device = nullptr;
  gfx::BufferResource buffer;
  const char* zone = "";
  u32 zones = 1;

  StandIn() = default;
  StandIn(const StandIn&) = delete;
  StandIn& operator=(const StandIn&) = delete;
  ~StandIn() {
    if (device != nullptr) gfx::destroy_buffer(*device, buffer);
  }
  bool create(const gfx::Device& on, const char* name, u32 count, std::string& error) {
    zone = name;
    zones = count;
    if (!gfx::create_buffer(on, 256, gfx::BufferUsage::TransferDst, false, buffer, &error))
      return false;
    device = &on;
    return true;
  }
  void record(gfx::RenderGraph& graph, gfx::GpuTimer* timer) {
    const gfx::RgBuffer target = graph.import_buffer(zone, buffer);
    for (u32 z = 0; z < zones; ++z) {
      graph.add_pass(
          zone, gfx::PassKind::Transfer,
          [target](gfx::PassBuilder& b) { b.write(target, gfx::Access::TransferWrite); },
          [this, timer](gfx::CommandList cb, gfx::RenderGraph&) {
            timer->begin(cb, zone);
            cb.fill_buffer(buffer.buffer, 0, buffer.size, 0u);
            timer->end(cb);
          });
    }
  }
};

bool stand_in_pass(const FramePassContext& context, void* user, std::string*) {
  static_cast<StandIn*>(user)->record(*context.graph, context.timer);
  return true;
}

bool stand_in_step(const FrameStepContext& context, void* user, std::string*) {
  static_cast<StandIn*>(user)->record(*context.graph, context.timer);
  return true;
}

// The scene the fullest frame is drawn from: the grove, whose trees sway (so the deformed-vertex
// pool's passes run) and are masked, where the flora capability is, the renderer's hills where it
// is not; under a sky where that capability is.
bool fullest_scene(SceneData& data, std::string& error) {
  SceneDesc desc = hills();
#if defined(ENGINE_RENDERER_TESTS_FLORA)
  desc = SceneDesc{};
  desc.cache = false;
  const std::string file =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/grove/scene.json",
                      "content/test-scenes/grove/scene.json");
  if (!read_scene_file(file, desc, error)) return false;
#endif
#if defined(ENGINE_FRAME_PASS_TESTS_SKY)
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.turbidity = 1.6f;
  desc.sky = entry;
#endif
  if (!load_scene(desc, data, error)) return false;
  data.dynamic = true;  // it takes a tail, so a frame that changes it writes its tables
  return true;
}

// A zone the fullest frame is there to open: `due` where the device and the build have its feature.
struct Wanted {
  const char* zone;
  bool due;
  bool seen = false;
};

}  // namespace

// ---- the record and the summary, no device -----------------------------------------------------

TEST_CASE("timer capacity: the frame's record carries the zones opened and lost") {
  FrameStats stats;
  stats.gpu.valid = true;
  stats.gpu.span_ms = 1.0;
  stats.gpu.timer_zones = 81;
  stats.gpu.timer_zones_lost = 3;
  const std::string text = write_json(schema::to_json(frame_record(stats, 0, 0, 0.0)),
                                      JsonWriteOptions{.pretty = false});
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  scene::FrameRecord record;
  schema::ReadContext ctx;
  REQUIRE(schema::from_json(record, json, ctx));
  REQUIRE(ctx.ok());
  REQUIRE(record.gpu_frame.has_value());
  CHECK(record.gpu_frame->timer_zones == 81u);
  CHECK(record.gpu_frame->timer_zones_lost == 3u);
  CHECK_FALSE(record.gpu_frame->zones_ns.has_value());  // the record's own drops are another count

  // A record written before them reads, and says neither.
  JsonValue before;
  REQUIRE(
      parse_json(R"({"repeat":0,"frame":3,"gpu_frame":{"span_ms":20.4,"untimed_ms":0.1}})", before)
          .ok);
  scene::FrameRecord old;
  schema::ReadContext old_ctx;
  REQUIRE(schema::from_json(old, before, old_ctx));
  REQUIRE(old_ctx.ok());
  REQUIRE(old.gpu_frame.has_value());
  CHECK(old.gpu_frame->timer_zones == 0u);
  CHECK(old.gpu_frame->timer_zones_lost == 0u);
}

TEST_CASE("timer capacity: the summary carries the most a frame opened and lost beside the room") {
  Stats stats;
  stats.timer.capacity = 78;
  stats.timer.most_zones = 81;
  stats.timer.most_lost = 3;
  scene::FlythroughSummary summary;
  CHECK_FALSE(summary.timer.has_value());  // a run with no renderer
  summarize_stats(stats, summary);
  REQUIRE(summary.timer.has_value());
  CHECK(summary.timer->capacity == 78u);
  CHECK(summary.timer->most_zones == 81u);
  CHECK(summary.timer->most_lost == 3u);
}

// ---- on a device -------------------------------------------------------------------------------

// **What holds the renderer's sum** (`SceneRenderer::create`): the features that add a frame its
// zones, together, for one view — traced shadows near and the cascades far, the bounce, the sun's
// own pass beside the half-rate one, a sky, the exposure, the white balance, the accumulation, its
// head and its inputs, the glare (R473), the resolve by class, the cull by nodes, the occlusion
// term's Hi-Z, a medium's four zones and its shafts' two (R465, which a frame with maps never
// opens: stood in for all the same, since the room is one sum), the rain's two, the collision's
// drawing and the textures' feedback, stood in for, four frame steps, a swaying scene and a tail
// that changes every frame — and no zone lost. On the vertex path, whose index expansion is a zone
// more for the picture and one for the cascades than the mesh path has. Flown with the frame's
// zones published, which gives the timer a class's draw each and names what ran, and without, which
// is the room a player's frame has. Not here: live water and its reflection, the reflections' far
// field, a moving terrain's upload and the textures' residency, which want scenes of their own.
//
// A red here after a pass is added is the sum's to answer: add the pass's zones to it.
TEST_CASE("timer capacity: the fullest frame of one view loses no zone") {
  Gpu gpu;  // first: the scene's load is the case's longest part in a debug build
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  const ScopedTunable gi("renderer.gi.mode", "bounce");
  const ScopedTunable sun("renderer.shadow.sun_pass", "true");
  const ScopedTunable half("renderer.resolve.half_rate_centre", "true");
  const ScopedTunable occluded("renderer.lod.occluded_scale", "4");
  const ScopedTunable nodes("renderer.cull.nodes", "true");
  const ScopedTunable classes("renderer.resolve.classes", "draws");
  const ScopedTunable exposure("renderer.exposure.adapt", "true");
  // The sky's white, the one a dispatch writes: a named illuminant's is copied by the CPU, no zone.
  const ScopedTunable white("renderer.display.white", "sky");
  const ScopedTunable accumulation("renderer.reconstruction.accumulation", "on");
  const ScopedTunable head("renderer.reconstruction.accumulate_head_rows", "4");
  const ScopedTunable glare("renderer.display.glare", "lens");

  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(fullest_scene(data, error), error);
  RenderSettings settings;
  settings.raster = RasterMode::Vertex;
  settings.shadows = ShadowMode::Hybrid;  // the maps alone on a device that traces nothing
  SceneInstance tail[2];
  for (u32 t = 0; t < 2; ++t) {
    tail[t].mesh = 0;
    tail[t].transform.position = Vec3{4.0f + 3.0f * static_cast<f32>(t), 0.0f, 4.0f};
    tail[t].transform.scale = Vec3{0.25f, 0.25f, 0.25f};
  }

  for (const char* published : {"true", "false"}) {
    CAPTURE(std::string(published));
    const ScopedTunable zones("renderer.frame.zones", published);
    // The stand-ins before the renderer, so that they outlive its frames.
    constexpr const char* k_steps[] = {"test step 0", "test step 1", "test step 2", "test step 3"};
    static_assert(sizeof(k_steps) / sizeof(k_steps[0]) == k_max_frame_steps);
    // The medium's four zones and its shafts' two, the rain's two (its map's copy and its
    // dispatches), and one each for the collision's drawing and the textures' feedback.
    constexpr const char* k_passes[] = {"medium", "rain", "collision", "feedback"};
    constexpr u32 k_pass_zones[] = {6, 2, 1, 1};
    constexpr u32 k_pass_count = sizeof(k_passes) / sizeof(k_passes[0]);
    StandIn passes[k_pass_count];
    StandIn steps[k_max_frame_steps];
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, data, settings), rig.error);
    REQUIRE(rig.scene.dynamic());
    REQUIRE(rig.resolved.accumulation == Accumulation::On);
    for (u32 p = 0; p < k_pass_count; ++p) {
      REQUIRE_MESSAGE(passes[p].create(gpu.device, k_passes[p], k_pass_zones[p], rig.error),
                      rig.error);
      REQUIRE_MESSAGE(rig.renderer.add_frame_pass(FramePassStage::AfterResolve, stand_in_pass,
                                                  &passes[p], passes[p].zone, &rig.error),
                      rig.error);
    }
    // The renderer's own four beside them, every pass there is today: the exposure, the white
    // balance, the accumulation and the glare. The table is full (frame_pass.h).
    CHECK(rig.renderer.frame_pass_count() == 4 + k_pass_count);
    CHECK(rig.renderer.frame_pass_count() == k_max_frame_passes);
    for (u32 s = 0; s < k_max_frame_steps; ++s) {
      REQUIRE_MESSAGE(steps[s].create(gpu.device, k_steps[s], 1, rig.error), rig.error);
      REQUIRE_MESSAGE(
          rig.renderer.add_frame_step(stand_in_step, nullptr, &steps[s], steps[s].zone, &rig.error),
          rig.error);
    }

    const bool traced = rig.resolved.hybrid;
#if defined(ENGINE_FRAME_PASS_TESTS_SKY)
    constexpr bool k_with_sky = true;
#else
    constexpr bool k_with_sky = false;
#endif
    Wanted wanted[] = {{"cull", true},
                       {"cull nodes", true},
                       {"hiz", true},
                       {"resolve classify", true},
                       {"resolve", true},
                       {"frame encode", true},
                       {"medium", true},
                       {"rain", true},
                       {"collision", true},
                       {"feedback", true},
                       {"test step 3", true},
                       {"motion", true},
                       {"accumulate head", true},
                       {"accumulate", true},
                       {"exposure", true},
                       {"white balance", k_with_sky},
                       {"glare", true},
                       {"table copy", true},
                       {"shadow cull", rig.resolved.csm},
                       {"shadow cull nodes", rig.resolved.csm},
                       {"deform", rig.resolved.deform_pass},
                       {"motion pool", rig.resolved.deform_pass},
                       {"tlas", traced},
                       {"half sun", traced},
                       {"gi sample", traced},
                       {"gi fold", traced},
                       {"sky", k_with_sky}};
    // Each frame's counts come back `frames_in_flight` frames later, at the fold in `begin_frame`.
    constexpr u32 k_frames = 12;
    std::string names;
    for (u32 f = 0; f < k_frames; ++f) {
      REQUIRE_MESSAGE(rig.renderer.set_dynamic_instances(
                          std::span<const SceneInstance>(tail, 1 + f % 2), &rig.error),
                      rig.error);
      REQUIRE_MESSAGE(rig.fly(looking(data, f)), rig.error);
      names.clear();
      for (const gfx::GpuTimer::Zone& zone : rig.renderer.stats().last.gpu.zones) {
        names += names.empty() ? "" : ", ";
        names += zone.name;
        for (Wanted& w : wanted)
          w.seen = w.seen || std::strcmp(w.zone, zone.name) == 0;
      }
    }
    rig.renderer.wait_idle();
    const TimerStats timer = rig.renderer.stats().timer;
    MESSAGE("zones opened " << timer.most_zones << " of capacity " << timer.capacity << ", lost "
                            << timer.most_lost << std::string(traced ? " (traced" : " (maps alone")
                            << ", renderer.frame.zones " << std::string(published) << ")");
    CHECK(timer.most_zones > 0u);
    CHECK(timer.most_lost == 0u);
    if (names.empty()) continue;  // published nothing: the names are the other flight's
    MESSAGE("the last frame's zones: " << names);
    // A feature that did not run would leave the case passing over a frame that is not the fullest.
    for (const Wanted& w : wanted)
      CHECK_MESSAGE((w.seen || !w.due), "no frame opened the zone '" << std::string(w.zone) << "'");
  }
}

// The count itself, through the renderer: a timer with one zone fewer than a plain frame opens
// (`SceneRenderer::Desc::timer_zones`) loses at least one, in the frame's stats and in the run's,
// which a reset of the stats keeps.
TEST_CASE("timer capacity: a timer one zone too small says what it lost") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  std::string error;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(hills(), data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;
  constexpr u32 k_frames = 6;
  u32 opened = 0;
  {
    Rig whole;
    REQUIRE_MESSAGE(whole.build(gpu.device, data, settings), whole.error);
    for (u32 f = 0; f < k_frames; ++f)
      REQUIRE_MESSAGE(whole.fly(looking(data, f)), whole.error);
    whole.renderer.wait_idle();
    const FrameGpu& last = whole.renderer.stats().last.gpu;
    opened = last.timer_zones;
    CHECK(last.timer_zones_lost == 0u);
    CHECK(whole.renderer.stats().timer.capacity > opened);
  }
  REQUIRE(opened > 1u);

  Rig tight;
  REQUIRE_MESSAGE(tight.build(gpu.device, data, settings, opened - 1), tight.error);
  for (u32 f = 0; f < k_frames; ++f)
    REQUIRE_MESSAGE(tight.fly(looking(data, f)), tight.error);
  tight.renderer.wait_idle();
  const FrameGpu& last = tight.renderer.stats().last.gpu;
  MESSAGE("a frame of " << last.timer_zones << " zones through a timer of " << opened - 1
                        << " lost " << last.timer_zones_lost);
  CHECK(tight.renderer.stats().timer.capacity == opened - 1);
  CHECK(last.timer_zones == opened);
  CHECK(last.timer_zones_lost >= 1u);
  CHECK(tight.renderer.stats().timer.most_lost >= 1u);
  tight.renderer.reset_stats();
  CHECK(tight.renderer.stats().timer.most_lost >= 1u);
  CHECK(tight.renderer.stats().timer.capacity == opened - 1);
}
