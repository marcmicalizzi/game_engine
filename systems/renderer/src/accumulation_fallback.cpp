// A card with no room for the accumulation plays without it (accumulation_off.h; roadmap R495;
// docs/subsystems/renderer.md, "A card with no room for the accumulation"): what off is in the
// settings, the accumulation's screen-sized parts at a resize, and the one place that decides.
#include <core/log/log.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <accumulation_pass.h>
#include <accumulation_switch.h>
#include <motion_pass.h>
#include <renderer_log.h>
#include <string>
#include <sun_alternate.h>

namespace engine::renderer {

const char* accumulation_off_reason_name(AccumulationOffReason reason) noexcept {
  switch (reason) {
    case AccumulationOffReason::NotOff:
      return "";
    case AccumulationOffReason::NotAsked:
      return "not asked";
    case AccumulationOffReason::NoMemory:
      return "no memory";
    case AccumulationOffReason::Failed:
      return "failed";
  }
  return "";
}

// What `resolve_settings` gives these with the accumulation off (settings.cpp); the case
// "accumulation memory: off is what a load that never asked resolves to" holds the two together.
void accumulation_off(ResolvedSettings& resolved) noexcept {
  resolved.accumulation = Accumulation::Off;
  resolved.reconstruction_inputs = resolved.reconstruction_inputs_asked;
  resolved.reconstruction_phases = k_sample_phases;
  resolved.accumulation_fade_turn = false;
  resolved.sun_alternate = false;
}

void copy_accumulation(ResolvedSettings& to, const ResolvedSettings& from) noexcept {
  to.accumulation = from.accumulation;
  to.reconstruction_inputs = from.reconstruction_inputs;
  to.reconstruction_phases = from.reconstruction_phases;
  to.accumulation_fade_turn = from.accumulation_fade_turn;
  to.sun_alternate = from.sun_alternate;
}

AccumulationOffReason SceneRenderer::accumulation_off_reason() const noexcept {
  if (accumulation_ != nullptr) return AccumulationOffReason::NotOff;
  if (switch_ != nullptr && switch_->failed) return AccumulationOffReason::Failed;  // R496
  return accumulation_refusal_.any() ? AccumulationOffReason::NoMemory
                                     : AccumulationOffReason::NotAsked;
}

// Every image and buffer of the accumulation's that is the target's size, the frame passes' linear
// image among them. The device is idle, and `resize_accumulation` or the fall comes next.
void SceneRenderer::release_accumulation_screen() noexcept {
  if (motion_ != nullptr) motion_->release_screen(*device_);
  if (accumulation_ != nullptr) accumulation_->release_screen();
  if (sun_alternate_ != nullptr) sun_alternate_->release_screen();
  destroy_linear_target();
}

bool SceneRenderer::resize_accumulation(std::string* error) {
  linear_refusal_ = MemoryRefusal{};
  return motion_->resize(*device_, views_, error) &&
         accumulation_->resize(width_, height_, error) &&
         (sun_alternate_ == nullptr || sun_alternate_->resize(views_, error)) &&
         create_linear_target(error);
}

// The linear resolve, the encode and the classes' linear twins, where nothing draws through them
// any more. `ensure_ui_layer` and the first `add_frame_pass` make them again, as in a renderer that
// never had them.
void SceneRenderer::destroy_linear_pipelines() noexcept {
  const auto drop = [&](gfx::PipelineHandle& pipeline) {
    if (pipeline.valid()) gfx::destroy_pipeline(*device_, pipeline);
    pipeline = {};
  };
  drop(pipelines_.resolve_linear);
  drop(pipelines_.encode);
  drop(pipelines_.resolve_class[1]);
  drop(pipelines_.resolve_class_plain[1]);
  for (gfx::PipelineHandle& folded : pipelines_.resolve_class_folded[1])
    drop(folded);
}

// What the device would not give the last making of it, whichever part asked; empty where it failed
// for another reason.
MemoryRefusal SceneRenderer::accumulation_refused() const noexcept {
  if (motion_ != nullptr && motion_->refusal().any()) return motion_->refusal();
  if (accumulation_ != nullptr && accumulation_->refusal().any()) return accumulation_->refusal();
  if (sun_alternate_ != nullptr && sun_alternate_->refusal().any())
    return sun_alternate_->refusal();
  return linear_refusal_;
}

// Everything made for it given back, whole or half made, and the renderer's own settings to off.
// The device is idle. The caller makes the inputs again where they are asked for by themselves,
// and fills the sun pass's slot where the alternating module was in it.
void SceneRenderer::leave_accumulation() noexcept {
  if (accumulation_ != nullptr) remove_frame_pass(&AccumulationPass::record_thunk, accumulation_);
  destroy_sun_alternate();
  if (accumulation_ != nullptr) {
    accumulation_->destroy();
    delete accumulation_;  // engine-lint: allow-raw-new create_accumulation's, as in destroy()
    accumulation_ = nullptr;
  }
  leave_inputs();
  if (!linear_wanted()) {
    destroy_linear_target();
    destroy_linear_pipelines();
  }
  accumulation_off(resolved_);
}

void SceneRenderer::leave_inputs() noexcept {
  if (motion_ == nullptr) return;
  motion_->destroy(*device_);
  delete motion_;  // engine-lint: allow-raw-new create_inputs', as in destroy()
  motion_ = nullptr;
}

// **The one place that decides this renderer does not accumulate, and why.** `create_motion` and
// `resize` come here with whatever had been made before the refusal still made, no batch open and
// nothing of the frame being recorded. It gives all of it back in this call, turns the renderer's
// own settings to off, and says so once. A frame then finds null passes and settings that never
// asked, which is the frame of a load with the accumulation off.
bool SceneRenderer::fall_from_accumulation(const std::string& why, std::string* error) {
  const MemoryRefusal refused = accumulation_refused();
  // A shader or a pipeline that failed is a fault and not a full card; and `mean` is the reference
  // a picture is held to, which off cannot stand in for.
  if (!refused.any() || resolved_.accumulation != Accumulation::On) {
    if (error != nullptr) *error = why;
    return false;
  }
  frames_.wait_idle();
  // A set of the pipeline queue's asked for under the accumulation carries its variants (R402): a
  // mesh still held asks again, for a frame without it.
  drop_fact_set();
  if (switch_ != nullptr) {  // R496: what a game's ask was making stood against this accumulation
    drop_accumulation_switch();
    switch_->asked = false;
  }
  const bool alternated = resolved_.sun_alternate && pipelines_.sun_pass.pipeline.valid();
  leave_accumulation();
  accumulation_refusal_ = refused;
  ENGINE_LOG_WARN(log_renderer, "no memory for the accumulation; it is off for this session",
                  log::field("image", refused.image), log::field("bytes", refused.bytes),
                  log::field("width", width_), log::field("height", height_),
                  log::field("error", why));
  // The inputs asked for by themselves stay, without what the accumulation kept beside them.
  if (resolved_.reconstruction_inputs) {
    if (!create_inputs(error)) return false;
  } else {
    gfx::destroy_compute_pipeline(*device_, pipelines_.motion);
  }
  if (!alternated) return true;
  // The sun pass's slot holds the alternating module (R162), which reads a history that is gone:
  // the plain one, from the description a load with the accumulation off creates.
  gfx::destroy_compute_pipeline(*device_, pipelines_.sun_pass);
  ScenePipelineOptions options;
  options.diagnose = resolve_diagnose_;
  options.classes = resolve_classes_tunable();
  for (const ScenePipelineDesc& entry :
       describe_scene_pipelines(pipeline_facts(), resolved_, options, desc_.color_format)) {
    if (entry.slot == ScenePipelineSlot::sun_pass) return create_described(entry, error);
  }
  return true;
}

}  // namespace engine::renderer
