// The frame-step registration point (frame_step.h; docs/subsystems/renderer.md, "Frame steps";
// ADR-0081, roadmap R252): a step armed once is recorded once and committed once whatever the
// renderer records the frame for, its pass is the graph's first, and the frame's bytes are the
// bytes without it.

#include "test_device.h"

#include <core/memory/memory.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <cstring>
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

SceneDesc hills() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool unavailable = false;

  // `dynamic`: a scene that takes a tail (renderer.md, "Instances that come and go").
  bool build(const gfx::Device& device, RenderSettings settings = {}, bool dynamic = false) {
    if (!load_scene(hills(), data, error)) return false;
    data.dynamic = dynamic;
    settings.shadows = ShadowMode::Off;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      unavailable = true;
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// Low over the hills towards the horizon, so the frame has ground and an uncovered sky.
FrameDesc looking(u64 frame_index, u32 view_mode = ~u32{0}) {
  FrameDesc frame;
  const Vec3 eye{0.0f, 3.0f, 0.0f};
  const Vec3 towards = normalize(Vec3{0.35f, -0.12f, -1.0f});
  frame.camera.position = absolute(WorldPos::origin(), eye);
  frame.camera.target = absolute(WorldPos::origin(), eye + towards * 100.0f);
  frame.camera.fov_y = 60.0f * 3.14159265f / 180.0f;
  frame.camera.znear = 0.05f;
  frame.frame_index = frame_index;
  frame.view_mode = view_mode;
  return frame;
}

// **A step as ADR-0081 decision 4 has it**: armed by its host once a handed-over frame, it records
// its work into the next recording only, and its commit disarms it. Its work is one transfer pass
// that writes a word of its own buffer, under its zone.
struct Step {
  gfx::BufferResource buffer;
  gfx::RgBuffer rg{};
  bool armed = false;
  bool pending = false;         // recorded into the latest recording, not yet committed
  u32 word = 0;                 // what the armed recording writes
  u32 calls = 0;                // the renderer's calls, one a recording
  u32 recorded = 0;             // recordings that carried the step's pass
  u32 committed = 0;            // commits that found the step's pass in their recording
  u32 commits = 0;              // the renderer's commits, one an accepted recording
  u32 passes_before = ~u32{0};  // the graph's passes when the step was called last
  u64 frame_index = 0;
  u32 frames_in_flight = 0;
  bool bindless = false;
  bool device = false;
};

constexpr const char* k_step_zone = "test step";

bool step_fn(const FrameStepContext& context, void* user, std::string*) {
  Step& step = *static_cast<Step*>(user);
  ++step.calls;
  step.passes_before = context.graph->pass_count();
  step.frame_index = context.frame_index;
  step.frames_in_flight = context.frames_in_flight;
  step.bindless = context.bindless != nullptr;
  step.device = context.device != nullptr;
  step.pending = false;
  if (!step.armed) return true;  // nothing to do: no pass, no import, no zone
  step.pending = true;
  ++step.recorded;
  step.rg = context.graph->import_buffer("test step word", step.buffer);
  gfx::GpuTimer* timer = context.timer;
  context.graph->add_pass(
      "test step", gfx::PassKind::Transfer,
      [&step](gfx::PassBuilder& b) { b.write(step.rg, gfx::Access::TransferWrite); },
      [&step, timer](gfx::CommandList cb, gfx::RenderGraph&) {
        timer->begin(cb, k_step_zone);
        cb.fill_buffer(step.buffer.buffer, 0, step.buffer.size, step.word);
        timer->end(cb);
      });
  return true;
}

void step_commit(const FrameStepCommit&, void* user) {
  Step& step = *static_cast<Step*>(user);
  ++step.commits;
  if (!step.pending) return;
  step.pending = false;
  step.armed = false;
  ++step.committed;
}

u32 word_of(const Step& step) {
  u32 value = 0;
  std::memcpy(&value, step.buffer.mapped, sizeof(value));
  return value;
}

bool shoot(Rig& rig, const FrameDesc& frame, CapturedFrame& out) {
  CaptureChannels channels;
  channels.color = true;
  return rig.renderer.capture(frame, channels, out, &rig.error);
}

// The step's buffer: host-visible, so the test reads the word its pass wrote; `bytes` large enough
// that the fill takes a measurable time under the step's zone.
bool make_step(const gfx::Device& device, Step& step, u64 bytes, std::string& error) {
  if (!gfx::create_buffer(device, bytes, gfx::BufferUsage::TransferDst, true, step.buffer,
                          &error)) {
    return false;
  }
  std::memset(step.buffer.mapped, 0, bytes);
  return true;
}

void arm(Step& step, u32 word) {
  step.armed = true;
  step.word = word;
}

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

// One frame as a host draws it in flight: begun, submitted, and not waited for here.
bool flown(Rig& rig, u64 frame_index) {
  rig.renderer.begin_frame();
  return rig.renderer.submit_frame(looking(frame_index), &rig.error) != 0;
}

}  // namespace

TEST_CASE(
    "frame step: a step armed once is recorded and committed once, and the frame is its "
    "bytes without it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  Step step;
  REQUIRE_MESSAGE(gfx::create_buffer(gpu.device, 256, gfx::BufferUsage::TransferDst, true,
                                     step.buffer, &rig.error),
                  rig.error);
  std::memset(step.buffer.mapped, 0, 256);

  CapturedFrame before;
  REQUIRE_MESSAGE(shoot(rig, looking(1), before), rig.error);

  REQUIRE_MESSAGE(rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error),
                  rig.error);
  CHECK(rig.renderer.frame_step_count() == 1);
  CHECK(rig.renderer.frame_pass_count() == 0);  // no picture's stage, no linear image

  // Armed once: however many recordings the capture makes, one carries the step.
  step.armed = true;
  step.word = 0x5eedu;
  CapturedFrame with;
  REQUIRE_MESSAGE(shoot(rig, looking(2), with), rig.error);
  CHECK(step.calls >= 1);
  CHECK(step.commits == step.calls);
  CHECK(step.recorded == 1);
  CHECK(step.committed == 1);
  CHECK_FALSE(step.armed);
  CHECK(step.passes_before == 0);  // called before the frame's first pass
  CHECK(step.frame_index == 2);
  CHECK(step.frames_in_flight == rig.renderer.frames_in_flight());
  CHECK(step.bindless);
  CHECK(step.device);
  CHECK(word_of(step) == 0x5eedu);  // the step's pass ran on the card
  CHECK(with.color == before.color);

  // Not armed: called, adds nothing, and the frame is the same bytes.
  const u32 calls = step.calls;
  CapturedFrame idle;
  REQUIRE_MESSAGE(shoot(rig, looking(3), idle), rig.error);
  CHECK(step.calls > calls);
  CHECK(step.recorded == 1);
  CHECK(step.committed == 1);
  CHECK(idle.color == before.color);

  rig.renderer.remove_frame_step(step_fn, &step);
  CHECK(rig.renderer.frame_step_count() == 0);
  gfx::destroy_buffer(gpu.device, step.buffer);
}

TEST_CASE("frame step: the registration is refused past the limit and without a function or zone") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  std::string error;
  Step steps[k_max_frame_steps + 1];
  CHECK_FALSE(rig.renderer.add_frame_step(nullptr, step_commit, &steps[0], k_step_zone, &error));
  CHECK_FALSE(error.empty());
  error.clear();
  CHECK_FALSE(rig.renderer.add_frame_step(step_fn, step_commit, &steps[0], nullptr, &error));
  CHECK_FALSE(error.empty());
  CHECK(rig.renderer.frame_step_count() == 0);
  // A commit is optional: a step with nothing to mark on the card registers without one.
  CHECK(rig.renderer.add_frame_step(step_fn, nullptr, &steps[0], k_step_zone, &error));
  for (u32 i = 1; i < k_max_frame_steps; ++i)
    CHECK(rig.renderer.add_frame_step(step_fn, step_commit, &steps[i], k_step_zone, &error));
  error.clear();
  CHECK_FALSE(rig.renderer.add_frame_step(step_fn, step_commit, &steps[k_max_frame_steps],
                                          k_step_zone, &error));
  CHECK_FALSE(error.empty());
  CHECK(rig.renderer.frame_step_count() == k_max_frame_steps);
  CHECK(rig.renderer.frame_pass_count() == 0);
  // Called in the order registered: each sees the passes the steps before it added (none here,
  // since none is armed) and the frame's first pass after all of them.
  CapturedFrame shot;
  REQUIRE_MESSAGE(shoot(rig, looking(1), shot), rig.error);
  for (u32 i = 0; i < k_max_frame_steps; ++i) {
    CHECK(steps[i].calls > 0);
    CHECK(steps[i].passes_before == 0);
  }
  CHECK(steps[0].commits == 0);  // registered with no commit
  CHECK(steps[1].commits == steps[1].calls);
  rig.renderer.remove_frame_step(step_fn,
                                 &steps[2]);  // from the middle: the order of the rest kept
  CHECK(rig.renderer.frame_step_count() == k_max_frame_steps - 1);
  rig.renderer.remove_frame_step(step_fn, &steps[k_max_frame_steps]);  // never registered: nothing
  CHECK(rig.renderer.frame_step_count() == k_max_frame_steps - 1);
  for (u32 i = 0; i < k_max_frame_steps; ++i)
    rig.renderer.remove_frame_step(step_fn, &steps[i]);
  CHECK(rig.renderer.frame_step_count() == 0);
}

// **Every frame mode calls it, and none draws otherwise for it** (ADR-0081 decisions 2 and 3):
// under each rasterizer the device has, the ray path and `--raster direct`, in the shaded view and
// every debug view, a registered step that adds nothing leaves every capture's bytes as they were
// before it was registered, and an armed step is recorded once, its pass the graph's first, and the
// frame is still the same bytes (its pass writes its own buffer and nothing of the picture; a frame
// through the frame passes' linear image would move by the half's rounding, frame_pass_tests.cpp).
// The frame after the last removal is the bytes of the frame before the first registration.
TEST_CASE("frame step: every rasterizer, the ray path, the direct path and every view call it") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  struct Mode {
    const char* name;
    RasterMode raster;
  };
  const Mode modes[] = {{"hw", RasterMode::Hardware},
                        {"vertex", RasterMode::Vertex},
                        {"sw", RasterMode::Software},
                        {"rt", RasterMode::RayTrace},
                        {"direct", RasterMode::Direct}};
  constexpr u32 k_views = static_cast<u32>(gfx::ResolveMode::SunSpecularLegacy) + 1;
  u32 modes_run = 0;
  for (const Mode& mode : modes) {
    RenderSettings settings;
    settings.raster = mode.raster;
    Rig rig;
    if (!rig.build(gpu.device, settings)) {
      REQUIRE_MESSAGE(rig.unavailable, rig.error);
      MESSAGE(std::string(mode.name) << " skipped: not on this device");
      continue;
    }
    ++modes_run;
    // The view modes this path draws, each captured before any step is registered.
    CapturedFrame before[k_views];
    bool drawn[k_views] = {};
    u32 views_drawn = 0;
    for (u32 v = 0; v < k_views; ++v) {
      drawn[v] = shoot(rig, looking(1, v), before[v]);
      views_drawn += drawn[v] ? 1u : 0u;
    }
    REQUIRE(drawn[static_cast<u32>(gfx::ResolveMode::Shaded)]);
    Step step;
    REQUIRE_MESSAGE(make_step(gpu.device, step, 256, rig.error), rig.error);
    REQUIRE_MESSAGE(
        rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error),
        rig.error);
    u32 moved = 0;
    for (u32 v = 0; v < k_views; ++v) {
      if (!drawn[v]) continue;
      const u32 calls = step.calls;
      arm(step, 0x100u + v);
      CapturedFrame with;
      REQUIRE_MESSAGE(shoot(rig, looking(2, v), with), rig.error);
      CHECK_MESSAGE(step.calls > calls, std::string(mode.name)
                                            << " view " << v << ": the step was not called");
      CHECK(step.passes_before == 0);
      CHECK(word_of(step) == 0x100u + v);
      CHECK_FALSE(step.armed);
      if (with.color != before[v].color) ++moved;
      CapturedFrame idle;  // registered and not armed
      REQUIRE_MESSAGE(shoot(rig, looking(3, v), idle), rig.error);
      if (idle.color != before[v].color) ++moved;
    }
    CHECK(step.recorded == views_drawn);
    CHECK(step.committed == views_drawn);
    CHECK(step.commits == step.calls);
    CHECK_MESSAGE(moved == 0, std::string(mode.name) << ": " << moved << " captures moved");
    CHECK(rig.renderer.frame_pass_count() == 0);
    rig.renderer.remove_frame_step(step_fn, &step);
    const u32 calls = step.calls;
    CapturedFrame after;
    REQUIRE_MESSAGE(shoot(rig, looking(1), after), rig.error);
    CHECK(after.color == before[static_cast<u32>(gfx::ResolveMode::Shaded)].color);
    CHECK(step.calls == calls);  // removed: never called again
    MESSAGE(std::string(mode.name)
            << ": " << views_drawn << " views drawn, " << step.calls << " recordings called, "
            << step.recorded << " carried the step");
    gfx::destroy_buffer(gpu.device, step.buffer);
  }
  CHECK(modes_run >= 2);  // the vertex tier and the direct path run on every device that draws
}

// **Recorded once a handed-over frame** (ADR-0081 decision 4), wherever the renderer records one
// frame more than once: `render_offscreen` growing the runs a frame filled and drawing it again,
// `submit_frame` measuring the runs at a first bound, and a capture under the accumulation's `mean`
// (one whole cycle of offsets) with its normals frame. The step armed once is recorded into the
// first recording and committed once; every recording after it calls it and records nothing.
TEST_CASE("frame step: a frame recorded again records the step once") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  SUBCASE("render_offscreen grows the runs and draws again") {
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
    CapturedFrame before;
    REQUIRE_MESSAGE(shoot(rig, looking(1), before), rig.error);
    const u32 fullest = rig.renderer.stats().run_high;
    REQUIRE(fullest > 1);
    rig.renderer.wait_idle();
    REQUIRE_MESSAGE(rig.scene.fit_runs(fullest / 2, nullptr, &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.scene.relayout(&rig.error, nullptr), rig.error);
    Step step;
    REQUIRE_MESSAGE(make_step(gpu.device, step, 256, rig.error), rig.error);
    REQUIRE(rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error));
    const u64 redraws = rig.renderer.stats().run_redraws;
    arm(step, 7u);
    CapturedFrame with;
    REQUIRE_MESSAGE(shoot(rig, looking(2), with), rig.error);
    MESSAGE("growth: " << rig.renderer.stats().run_redraws - redraws << " redraws, " << step.calls
                       << " recordings");
    CHECK(rig.renderer.stats().run_redraws > redraws);
    CHECK(step.calls >= 2);
    CHECK(step.commits == step.calls);
    CHECK(step.recorded == 1);
    CHECK(step.committed == 1);
    CHECK(word_of(step) == 7u);
    CHECK(with.color == before.color);
    rig.renderer.remove_frame_step(step_fn, &step);
    gfx::destroy_buffer(gpu.device, step.buffer);
  }
  SUBCASE("submit_frame measures the runs at a first bound and draws again") {
    ScopedTunable first("renderer.runs.first_entries", "1");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device, RenderSettings{}, true), rig.error);
    REQUIRE(rig.scene.dynamic());
    SceneInstance tail;
    tail.mesh = 0;
    tail.transform.position = Vec3{20.0f, 0.0f, -60.0f};
    tail.transform.scale = Vec3{0.25f, 0.25f, 0.25f};
    REQUIRE_MESSAGE(
        rig.renderer.set_dynamic_instances(std::span<const SceneInstance>(&tail, 1), &rig.error),
        rig.error);
    REQUIRE(rig.scene.runs_unmeasured());
    Step step;
    REQUIRE_MESSAGE(make_step(gpu.device, step, 256, rig.error), rig.error);
    REQUIRE(rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error));
    const u64 measured = rig.renderer.stats().run_measured;
    const u64 redraws = rig.renderer.stats().run_redraws;
    arm(step, 9u);
    REQUIRE_MESSAGE(flown(rig, 1), rig.error);
    rig.renderer.wait_idle();
    MESSAGE("measured: " << rig.renderer.stats().run_measured - measured << " measured, "
                         << rig.renderer.stats().run_redraws - redraws << " redraws, " << step.calls
                         << " recordings");
    CHECK(rig.renderer.stats().run_measured == measured + 1);
    CHECK(rig.renderer.stats().run_redraws > redraws);
    CHECK(step.calls >= 2);
    CHECK(step.commits == step.calls);
    CHECK(step.recorded == 1);
    CHECK(step.committed == 1);
    CHECK(word_of(step) == 9u);
    rig.renderer.remove_frame_step(step_fn, &step);
    gfx::destroy_buffer(gpu.device, step.buffer);
  }
  SUBCASE("a capture under the accumulation's mean, with its normals") {
    ScopedTunable mode("renderer.reconstruction.accumulation", "mean");
    ScopedTunable phases("renderer.reconstruction.phases", "8");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
    REQUIRE(rig.resolved.accumulation == Accumulation::Mean);
    CaptureChannels channels;
    channels.color = true;
    channels.normals = true;
    CapturedFrame before;
    REQUIRE_MESSAGE(rig.renderer.capture(looking(1), channels, before, &rig.error), rig.error);
    Step step;
    REQUIRE_MESSAGE(make_step(gpu.device, step, 256, rig.error), rig.error);
    REQUIRE(rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error));
    arm(step, 11u);
    CapturedFrame with;
    REQUIRE_MESSAGE(rig.renderer.capture(looking(1), channels, with, &rig.error), rig.error);
    MESSAGE("mean and normals: " << step.calls << " recordings");
    CHECK(step.calls >= 9);  // the cycle's eight and the normals frame
    CHECK(step.commits == step.calls);
    CHECK(step.recorded == 1);
    CHECK(step.committed == 1);
    CHECK(word_of(step) == 11u);
    CHECK(with.color == before.color);
    CHECK(with.normals == before.normals);
    rig.renderer.remove_frame_step(step_fn, &step);
    gfx::destroy_buffer(gpu.device, step.buffer);
  }
}

// **Its zone is the frame's, under its own name** (ADR-0081 decision 11), and a steady frame with a
// step recorded allocates nothing more than one without: the record and the commit make no engine
// allocation and no device buffer (the frame loop's rule, renderer.md "The frame loop allocates
// nothing").
TEST_CASE("frame step: its zone reaches the stats and it allocates nothing in a flight") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  Rig rig;
  REQUIRE_MESSAGE(rig.build(gpu.device), rig.error);
  constexpr u32 k_warm = 8;
  constexpr u32 k_counted = 24;
  u64 frame = 1;
  for (u32 f = 0; f < k_warm; ++f)
    REQUIRE_MESSAGE(flown(rig, frame++), rig.error);
  u64 allocations = mem::allocations_on_thread();
  u64 buffers = gfx::buffers_created_on_thread();
  for (u32 f = 0; f < k_counted; ++f)
    REQUIRE_MESSAGE(flown(rig, frame++), rig.error);
  const u64 plain_allocations = mem::allocations_on_thread() - allocations;
  const u64 plain_buffers = gfx::buffers_created_on_thread() - buffers;
  rig.renderer.wait_idle();
  CHECK(rig.renderer.stats().gpu_frame_steps == 0.0);  // nothing registered: nothing timed

  Step step;
  REQUIRE_MESSAGE(make_step(gpu.device, step, u64{1} << 20, rig.error), rig.error);
  REQUIRE(rig.renderer.add_frame_step(step_fn, step_commit, &step, k_step_zone, &rig.error));
  for (u32 f = 0; f < k_warm; ++f) {
    arm(step, f);
    REQUIRE_MESSAGE(flown(rig, frame++), rig.error);
  }
  rig.renderer.reset_stats();
  allocations = mem::allocations_on_thread();
  buffers = gfx::buffers_created_on_thread();
  for (u32 f = 0; f < k_counted; ++f) {
    arm(step, f);
    REQUIRE_MESSAGE(flown(rig, frame++), rig.error);
  }
  const u64 step_allocations = mem::allocations_on_thread() - allocations;
  const u64 step_buffers = gfx::buffers_created_on_thread() - buffers;
  MESSAGE("a counted flight of " << k_counted << " frames: " << plain_allocations
                                 << " allocations and " << plain_buffers << " buffers without the "
                                 << "step, " << step_allocations << " and " << step_buffers
                                 << " with it");
  CHECK(step_allocations == plain_allocations);
  CHECK(step_buffers == plain_buffers);
  CHECK(step.recorded == k_warm + k_counted);
  CHECK(step.committed == k_warm + k_counted);
  // Folded as each slot came round again: the step's zone, named and inside the total.
  const Stats& stats = rig.renderer.stats();
  MESSAGE("frame_steps " << stats.gpu_frame_steps << " ms over " << stats.timed_frames
                         << " timed frames, total " << stats.gpu_total << " ms, unbucketed "
                         << stats.gpu_unbucketed << " ms");
  if (stats.timed_frames > 0) {
    CHECK(stats.gpu_frame_steps > 0.0);
    CHECK(stats.gpu_frame_steps <= stats.gpu_total);
    CHECK(stats.last.gpu_frame_steps > 0.0);
  }
  rig.renderer.wait_idle();
  rig.renderer.remove_frame_step(step_fn, &step);
  gfx::destroy_buffer(gpu.device, step.buffer);
}
