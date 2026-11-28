// The frame-step registration point (frame_step.h; docs/subsystems/renderer.md, "Frame steps";
// ADR-0081, roadmap R252): a step armed once is recorded once and committed once whatever the
// renderer records the frame for, its pass is the graph's first, and the frame's bytes are the
// bytes without it.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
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

  bool build(const gfx::Device& device, RenderSettings settings = {}) {
    if (!load_scene(hills(), data, error)) return false;
    settings.shadows = ShadowMode::Off;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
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
        cb.fill_buffer(step.buffer.buffer, 0, sizeof(u32), step.word);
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
