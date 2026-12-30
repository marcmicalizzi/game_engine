// A card with no room for the accumulation plays without it (accumulation_off.h; roadmap R495;
// docs/subsystems/renderer.md, "A card with no room for the accumulation"): what off is in the
// settings, the question the card's budget is asked first, the accumulation's screen-sized parts at
// a resize, and the one place that decides.
#include <core/log/log.h>
#include <domain/gfx/device.h>
#include <domain/gfx/gi_cache.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <accumulation_need.h>
#include <accumulation_pass.h>
#include <accumulation_switch.h>
#include <algorithm>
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

// **The one question** (renderer.md, "The budget asked first"), on the renderer's thread, before
// anything is made: what would be made, against what the driver lets this process hold on the
// card's largest heap. Three callers and no frame among them: the query is the driver's. `mean` is
// never asked: it is a reference that fails where it has no memory, and falls to nothing.
bool SceneRenderer::accumulation_fits(const ResolvedSettings& wanted, bool screen_only,
                                      std::string* why) {
  accumulation_fit_ = AccumulationFit{};
  if (wanted.accumulation != Accumulation::On) return true;
  AccumulationExtent extent = accumulation_extent(views_);
  extent.width = width_;
  extent.height = height_;
  extent.pool_bytes = scene_->deform_pool.buffer.valid() ? scene_->deform_pool.size : 0;
  extent.frames_in_flight = desc_.frames_in_flight;
  extent.light_samples = AccumulationPass::keeps_samples(wanted.accumulation_light_follow, false);
  extent.light_moments = AccumulationPass::keeps_moments(wanted.accumulation_light_moments, false);
  extent.sun = sun_alternates(wanted);
  // What the last question's screen-sized parts came to, which a resize has just given back.
  const u64 given_back = screen_only ? accumulation_screen_bytes_ : 0;
  extent.linear = true;
  accumulation_screen_bytes_ = accumulation_need(extent, true);
  extent.linear = !linear_.image.valid();  // another frame pass or the overlay may have made it
  u64 needed = accumulation_need(extent, screen_only);
  // The inputs drawn by themselves are given back before the accumulation makes its own (R496).
  if (!screen_only && motion_ != nullptr) needed -= std::min(needed, motion_->device_bytes());
  // The load makes the light cache after this (`create`), and fails where it cannot: its bytes are
  // known, so they are kept free beside the reserve. Later it is held already.
  u64 reserve = wanted.accumulation_reserve_bytes;
  if (pipelines_.gi_sample.pipeline.valid() && !gi_cache_.buffer.valid()) {
    reserve += gfx::gi_buffer_bytes(gfx::gi_cell_count(wanted.gi_cache_bytes), wanted.gi_guide) +
               wanted.gi_cache_pad_bytes;
    if (wanted.gi_split)
      reserve += gfx::gi_hit_block_bytes(wanted.gi_rays_per_frame) * view_count();
  }
  gfx::MemoryBudget budget;
  const AccumulationBudgetSource& source = desc_.accumulation_budget;
  const bool told = source.ask != nullptr ? source.ask(source.context, *device_, budget)
                                          : device_->memory_budget(budget);
  if (!told) budget = gfx::MemoryBudget{};
  accumulation_fit_ = accumulation_room(budget, needed, given_back, reserve);
  if (accumulation_fit_.room == AccumulationRoom::DoesNotFit) {
    if (why != nullptr) *why = "the card's memory budget has no room for it; nothing was made";
    return false;
  }
  ENGINE_LOG_INFO(log_renderer, "the accumulation's room on the card",
                  log::field("room", accumulation_room_name(accumulation_fit_.room)),
                  log::field("needed", accumulation_fit_.needed),
                  log::field("held", accumulation_fit_.held),
                  log::field("budget", accumulation_fit_.budget),
                  log::field("reserve", accumulation_fit_.reserve));
  return true;
}

bool SceneRenderer::resize_accumulation(std::string* error) {
  linear_refusal_ = MemoryRefusal{};
  return accumulation_fits(resolved_, true, error) && motion_->resize(*device_, views_, error) &&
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

// What the device would not give the last making of it, whichever part asked, or all of it where
// the card's budget said no first; empty where it failed for another reason.
MemoryRefusal SceneRenderer::accumulation_refused() const noexcept {
  if (accumulation_fit_.room == AccumulationRoom::DoesNotFit)
    return MemoryRefusal{"the accumulation", accumulation_fit_.needed};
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
// `resize` come here with whatever had been made before the refusal still made (nothing, where the
// budget said no at the load), no batch open and nothing of the frame being recorded. It gives all
// of it back in this call, turns the renderer's own settings to off, and says so once. A frame then
// finds null passes and settings that never asked, which is the frame of a load with the
// accumulation off.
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
                  log::field("error", why),
                  log::field("budget_said", accumulation_room_name(accumulation_fit_.room)),
                  log::field("needed", accumulation_fit_.needed),
                  log::field("held", accumulation_fit_.held),
                  log::field("budget", accumulation_fit_.budget),
                  log::field("reserve", accumulation_fit_.reserve));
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
