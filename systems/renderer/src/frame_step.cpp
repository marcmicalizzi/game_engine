// The frame steps (frame_step.h; docs/subsystems/renderer.md, "Frame steps"; ADR-0081): the
// registration, the call at the top of every recorded frame and the commit after an accepted
// submission. Kept out of scene_renderer.cpp so `record_frame` and `submit_recorded` grow by a line
// each.

#include <core/base/assert.h>
#include <domain/gfx/device.h>
#include <systems/renderer/scene_renderer.h>

#include <cstring>

namespace engine::renderer {

bool SceneRenderer::add_frame_step(FrameStepFn fn, FrameStepCommitFn commit, void* user,
                                   const char* zone, std::string* error) {
  ENGINE_ASSERT(!recording_, "add_frame_step between begin_frame and submit_frame");
  if (fn == nullptr || zone == nullptr) {
    if (error != nullptr) *error = "a frame step needs a function and a timer zone";
    return false;
  }
  if (frame_step_count_ >= k_max_frame_steps) {
    if (error != nullptr) *error = "the renderer holds no more frame steps";
    return false;
  }
  for (u32 s = 0; s < frame_step_count_; ++s) {
    // Registered twice, a step would step twice a frame; and `GpuTimer::ms` sums every zone of a
    // name, so two steps under one name would each be counted with the other's time.
    if (frame_steps_[s].fn == fn && frame_steps_[s].user == user) {
      if (error != nullptr) *error = "the frame step is registered already";
      return false;
    }
    if (std::strcmp(frame_steps_[s].zone, zone) == 0) {
      if (error != nullptr) *error = "another frame step records under that timer zone";
      return false;
    }
  }
  // Nothing is made and nothing waited for: a step is not a picture's stage (ADR-0081 decision 3),
  // so registering one leaves every target and pipeline of the frame as it was.
  frame_steps_[frame_step_count_++] = FrameStepEntry{fn, commit, user, zone};
  return true;
}

void SceneRenderer::remove_frame_step(FrameStepFn fn, void* user) noexcept {
  ENGINE_ASSERT(!recording_, "remove_frame_step between begin_frame and submit_frame");
  for (u32 i = 0; i < frame_step_count_; ++i) {
    if (frame_steps_[i].fn != fn || frame_steps_[i].user != user) continue;
    // The frames in flight may still read the step's buffers: they finish before it goes.
    frames_.wait_idle();
    for (u32 j = i + 1; j < frame_step_count_; ++j)
      frame_steps_[j - 1] = frame_steps_[j];
    frame_steps_[--frame_step_count_] = FrameStepEntry{};
    return;
  }
}

bool SceneRenderer::record_frame_steps(gfx::RenderGraph& graph, gfx::BindlessSet& bindless,
                                       u32 slot, u64 frame_index, std::string* error) {
  if (frame_step_count_ == 0) return true;
  FrameStepContext context;
  context.graph = &graph;
  context.timer = &timer_;
  context.device = device_;
  context.bindless = &bindless;
  context.slot = slot;
  context.place = places_.write();
  context.frames_in_flight = desc_.frames_in_flight;
  context.frame_index = frame_index;
  for (u32 s = 0; s < frame_step_count_; ++s) {
    if (!frame_steps_[s].fn(context, frame_steps_[s].user, error)) return false;
  }
  return true;
}

void SceneRenderer::commit_frame_steps(u32 slot, u64 frame_index, u64 value) noexcept {
  if (frame_step_count_ == 0) return;
  FrameStepCommit commit;
  commit.slot = slot;
  commit.frame_index = frame_index;
  commit.value = value;
  for (u32 s = 0; s < frame_step_count_; ++s) {
    if (frame_steps_[s].commit != nullptr) frame_steps_[s].commit(commit, frame_steps_[s].user);
  }
}

// The registered steps' zones in the timer's last results (the slot's previous frame).
f64 SceneRenderer::frame_step_zones_ms() const noexcept {
  f64 ms = 0.0;
  for (u32 s = 0; s < frame_step_count_; ++s)
    ms += timer_.ms(frame_steps_[s].zone);
  return ms;
}

}  // namespace engine::renderer
