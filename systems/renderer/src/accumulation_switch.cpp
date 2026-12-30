// The accumulation switched on and off in a running session (roadmap R496;
// docs/subsystems/renderer.md, "The accumulation switched in play").
//
// The load makes the accumulation in one call (`create_motion`) because nothing draws yet. A
// session that is drawing cannot wait for pipelines, so the switch comes in two halves, after the
// settings change of R405 (scene_renderer_swap.cpp):
//
// 1. **The ask** (`request_accumulation`, the frame's thread) describes the pipelines the side not
//    drawn needs and hands them to a runner of the switch's own; asked inside a frame, as a host
//    that hands a game's word over with its overlay does, it is noted and begun at the next
//    frame's start. The frames go on as they were.
// 2. **The first frame's start that finds them made** (`adopt_accumulation_switch`) waits for the
//    device, which is what lets a pass, an image and a pipeline go: no frame in flight reads one.
//    Then it makes or gives back the inputs, the images and the frame pass, and puts the pipelines
//    in. Memory and no pipeline, but for the classes' linear twins (`renderer.resolve.classes`, a
//    diagnostic), which are made there. The frame that follows has new passes, so no history.
//
// **The table is always for the side not drawn**, so an ask taken back while it is being made ends
// nothing and waits for nothing: what was made stays for the next ask. A tile's facts (R402)
// adopted since make it stale, and a set of theirs being made was made against the side drawn, so
// the switch lets that one in first and then makes its own table again.
//
// Off is what a load with the accumulation off draws, and on what a load with it on draws, because
// both go through the functions the load and the fall use: `accumulation_on` and `accumulation_off`
// for the settings, `create_accumulation` and `leave_accumulation` for what is made of them.
#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <accumulation_pass.h>
#include <accumulation_switch.h>
#include <cstring>
#include <motion_pass.h>
#include <renderer_log.h>
#include <resolve_classes.h>
#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

namespace {

const ScenePipelineDesc* find_slot(const Vector<ScenePipelineDesc>& list,
                                   ScenePipelineSlot slot) noexcept {
  for (const ScenePipelineDesc& d : list) {
    if (d.slot == slot) return &d;
  }
  return nullptr;
}

// The two slots the accumulation moves hold one of two modules each, or nothing: their constants
// are the scene's facts, the same on both sides.
bool same_module(const ScenePipelineDesc* a, const ScenePipelineDesc* b) noexcept {
  if (a == nullptr || b == nullptr) return a == b;
  return std::strcmp(a->module, b->module) == 0 && std::strcmp(a->entry, b->entry) == 0;
}

}  // namespace

bool SceneRenderer::accumulation_switching() const noexcept {
  return switch_ != nullptr && switch_->asked != (accumulation_ != nullptr);
}

u64 SceneRenderer::accumulation_switches() const noexcept {
  return switch_ != nullptr ? switch_->switches : 0u;
}

void SceneRenderer::finish_accumulation_switch() {
  if (switch_ != nullptr && switch_->runner != nullptr) switch_->runner->drain();
}

bool SceneRenderer::request_accumulation(bool on, std::string* error) {
  const auto refuse = [&](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (device_ == nullptr || scene_ == nullptr) return refuse("no scene is loaded");
  if (resolved_.direct) return refuse("the direct path keeps no history");
  if (resolved_.reconstruction_provider[0] != '\0')
    return refuse("a named provider stands in the accumulation's place");
  if (resolved_.accumulation == Accumulation::Mean)
    return refuse("the run named mean, the reference");
  const bool drawn = accumulation_ != nullptr;
  if (switch_ == nullptr) {
    if (on == drawn && !accumulation_refusal_.any()) return true;  // and nothing made for it
    switch_ = new AccumulationSwitch;  // engine-lint: allow-raw-new end_accumulation_switch's
  }
  // Asked anew: what an earlier ask could not have is told no longer, and is tried again.
  switch_->failed = false;
  accumulation_refusal_ = MemoryRefusal{};
  switch_->asked = on;
  if (on == drawn || switch_->stage != AccumulationSwitch::Stage::none) return true;
  if (recording_) return true;  // inside a frame: begun at the next one's start, by the adoption
  if (start_accumulation_switch(error)) return true;
  switch_->asked = drawn;
  return false;
}

// The side not drawn's pipelines, described on the frame's thread and wanted of the runner.
bool SceneRenderer::start_accumulation_switch(std::string* error) {
  AccumulationSwitch& s = *switch_;
  using EntryKind = AccumulationSwitch::EntryKind;
  const bool on = accumulation_ == nullptr;
  ResolvedSettings target = resolved_;
  if (on)
    accumulation_on(target);
  else
    accumulation_off(target);
  ScenePipelineOptions options;
  options.diagnose = resolve_diagnose_;
  options.classes = resolve_classes_tunable();
  const ScenePipelineFacts facts = pipeline_facts();
  const Vector<ScenePipelineDesc> drawn =
      describe_scene_pipelines(facts, resolved_, options, desc_.color_format);
  const Vector<ScenePipelineDesc> wanted =
      describe_scene_pipelines(facts, target, options, desc_.color_format);
  Vector<AccumulationSwitch::Entry> entries;
  for (const ScenePipelineSlot slot : {ScenePipelineSlot::motion, ScenePipelineSlot::sun_pass}) {
    const ScenePipelineDesc* d = find_slot(wanted, slot);
    if (d == nullptr || same_module(find_slot(drawn, slot), d)) continue;
    AccumulationSwitch::Entry entry;
    entry.slot.desc = *d;
    entry.slot.stage = entry.shader = shaders_.get(d->module, error);
    if (entry.shader == nullptr) return false;
    entries.push_back(entry);
  }
  // Named at the load and never here: a new name may move the library's list, and with it every
  // module the entries above and another runner's work hold (shader_library.h, `get`).
  if (on) {
    AccumulationSwitch::Entry entry;
    entry.kind = EntryKind::accumulate;
    entry.shader = shaders_.get("accumulate", error);
    if (entry.shader == nullptr) return false;
    entries.push_back(entry);
  }
  // With another frame pass or the overlay's layer the pair is there and drawn through already.
  if (on && !linear_.image.valid()) {
    AccumulationSwitch::Entry resolve;
    AccumulationSwitch::Entry encode;
    resolve.kind = EntryKind::resolve;
    encode.kind = EntryKind::encode;
    if (!describe_frame_pass_pipelines(resolve.desc, encode.desc, error)) return false;
    entries.push_back(resolve);
    entries.push_back(encode);
  }
  s.target = target;
  s.facts = made_facts_;
  s.error.clear();
  if (entries.empty()) {  // off, with the plain sun pass or none: nothing to compile
    s.stage = AccumulationSwitch::Stage::made;
    return true;
  }
  s.region = ++s.regions;
  Vector<gfx::PipelineQueueEntryDesc> descs;
  descs.reserve(entries.size());
  for (u32 i = 0; i < static_cast<u32>(entries.size()); ++i) {
    AccumulationSwitch::Entry& entry = entries[i];
    entry.key = hash_combine(s.region, i + 1u);
    gfx::PipelineQueueEntryDesc desc;
    desc.key = entry.key;
    if (entry.shader != nullptr) {
      desc.spirv_bytes = static_cast<u64>(entry.shader->spirv.size()) * sizeof(u32);
      desc.shader = entry.shader->name;
    }
    switch (entry.kind) {
      case EntryKind::slot: desc.entry = entry.slot.desc.entry; break;
      case EntryKind::resolve: desc.entry = entry.desc.fragment_entry; break;
      case EntryKind::encode: desc.entry = entry.desc.fragment_entry; break;
      case EntryKind::accumulate: desc.entry = "accumulate_main"; break;
    }
    descs.push_back(desc);
  }
  s.entries = std::move(entries);  // before `want`: the runner reads them from its first job
  if (s.runner == nullptr) {
    gfx::PipelineQueueConfig config;
    config.max_jobs = 1;              // one switch at a time
    config.cold_allowance_bytes = 0;  // one cold compile at a time (ADR-0087 decision 4)
    config.cache_control = device_->features().pipeline_cache_control;
    s.runner = std::make_unique<gfx::PipelineRunner>(
        config, gfx::PipelineMaker{this, &SceneRenderer::make_switch_entry});
  }
  s.stage = AccumulationSwitch::Stage::making;
  s.runner->want(s.region, descs.data(), static_cast<u32>(descs.size()),
                 gfx::PipelineWantKind::settings);
  ENGINE_LOG_INFO(log_renderer, "the accumulation's switch is being made", log::field("on", on),
                  log::field("pipelines", static_cast<u64>(descs.size())));
  return true;
}

// On the runner's thread, inside the job's scope. A cache-only ask the driver refused made nothing,
// so the cold job that follows starts from an empty slot.
bool SceneRenderer::make_switch_entry(void* context, const gfx::PipelineJob& job) {
  SceneRenderer& self = *static_cast<SceneRenderer*>(context);
  AccumulationSwitch& s = *self.switch_;
  using EntryKind = AccumulationSwitch::EntryKind;
  for (const AccumulationSwitch::Entry& entry : s.entries) {
    if (entry.key != job.key) continue;
    switch (entry.kind) {
      case EntryKind::slot: return self.create_swap_entry(s.table, entry.slot, &s.error);
      case EntryKind::resolve:
        return gfx::create_graphics_pipeline(*self.device_, entry.desc, s.table.resolve_linear,
                                             &s.error);
      case EntryKind::encode:
        return gfx::create_graphics_pipeline(*self.device_, entry.desc, s.table.encode, &s.error);
      case EntryKind::accumulate:
        return AccumulationPass::make_pipeline(*self.device_, *self.scene_, *entry.shader,
                                               s.accumulate, &s.error);
    }
  }
  return false;  // a dropped table's: `drop_accumulation_switch` drains before it forgets one
}

// At a frame's start, after its slot's wait and before its first command. A frame with nothing to
// switch makes no string and allocates nothing: one comparison, and while the runner works one look
// at a region.
void SceneRenderer::adopt_accumulation_switch() {
  AccumulationSwitch& s = *switch_;
  using Stage = AccumulationSwitch::Stage;
  const bool drawn = accumulation_ != nullptr;
  const auto give_up = [&](std::string_view why) {
    s.failed = true;
    s.asked = drawn;
    ENGINE_LOG_WARN(log_renderer, "the accumulation's switch failed; the picture stays as it was",
                    log::field("on", !drawn), log::field("error", why));
  };
  if (s.stage == Stage::none) {
    if (s.asked == drawn) return;
    // Asked inside a frame, or dropped since it was asked: by a shader reload, or below.
    if (std::string why; !start_accumulation_switch(&why)) give_up(why);
    return;
  }
  if (s.stage == Stage::making) {
    const gfx::PipelineRegionState state = s.runner->region_state(s.region);
    if (state == gfx::PipelineRegionState::failed) {
      s.runner->release(s.region);
      s.runner->drain();  // the region's other job in flight, at most one
      const std::string why = s.error;
      drop_accumulation_switch();
      give_up(why);
      return;
    }
    if (state != gfx::PipelineRegionState::ready) return;
    s.stage = Stage::made;
  }
  if (s.asked == drawn) return;  // taken back: the table waits for the next ask
  if (pending_.facts != 0 && !pending_.refused && !pending_.failed) return;
  if (s.facts != made_facts_) {  // a tile's facts since: made again from the next frame's start
    drop_accumulation_switch();
    return;
  }
  switch_accumulation(s.asked);
}

// The device idles once, ahead of anything made or given back: from there to the end nothing is in
// flight, so what goes can go in this call, as at a resize. `resolved_` moves with what is made, so
// a frame never finds one side's settings beside the other's passes.
void SceneRenderer::switch_accumulation(bool on) {
  ENGINE_ASSERT(!recording_, "the accumulation switched inside a frame");
  AccumulationSwitch& s = *switch_;
  std::string why;
  const auto stays_off = [&](const MemoryRefusal& refused) {
    accumulation_refusal_ = refused;
    s.failed = !refused.any();
    s.asked = false;
    ENGINE_LOG_WARN(log_renderer, "the accumulation could not be switched on; it stays off",
                    log::field("reason", accumulation_off_reason_name(accumulation_off_reason())),
                    log::field("image", refused.image), log::field("bytes", refused.bytes),
                    log::field("width", width_), log::field("height", height_),
                    log::field("error", why),
                    log::field("budget_said", accumulation_room_name(accumulation_fit_.room)),
                    log::field("needed", accumulation_fit_.needed),
                    log::field("held", accumulation_fit_.held),
                    log::field("budget", accumulation_fit_.budget),
                    log::field("reserve", accumulation_fit_.reserve));
  };
  // The card's budget first (R495): with no room there the frame waits for nothing, and what is
  // drawn, the inputs asked for by themselves among it, stays as it is.
  if (on && !accumulation_fits(s.target, false, &why)) {
    stays_off(accumulation_refused());
    drop_accumulation_switch();
    return;
  }
  frames_.wait_idle();
  if (on) {
    linear_refusal_ = MemoryRefusal{};
    copy_accumulation(resolved_, s.target);  // `accumulation_on`'s, as the table was made for
    bool made = true;
    if (!linear_.image.valid() && s.table.resolve_linear.valid() && s.table.encode.valid()) {
      std::swap(pipelines_.resolve_linear, s.table.resolve_linear);
      std::swap(pipelines_.encode, s.table.encode);
      made = create_resolve_class_pipelines(true, &why) && create_linear_target(&why);
    }
    if (!pipelines_.motion.pipeline.valid()) std::swap(pipelines_.motion, s.table.motion);
    if (made) {
      leave_inputs();  // asked for by themselves: made again with what the accumulation keeps
      made = create_accumulation(&why);
    }
    if (!made) {
      const MemoryRefusal refused = accumulation_refused();
      leave_accumulation();
      stays_off(refused);
    }
  } else {
    leave_accumulation();
  }
  if (accumulation_ == nullptr) {
    // The inputs asked for by themselves stay, without what the accumulation kept beside them.
    if (resolved_.reconstruction_inputs && motion_ == nullptr && !create_inputs(&why)) {
      leave_inputs();
      resolved_.reconstruction_inputs = false;
      ENGINE_LOG_WARN(log_renderer, "sampling over time's inputs could not be made again",
                      log::field("error", why));
    }
    if (!resolved_.reconstruction_inputs)
      gfx::destroy_compute_pipeline(*device_, pipelines_.motion);
  }
  // The sun pass's slot follows the side drawn (R162): the table holds the other module only where
  // the two sides differ, and a failed switch on leaves the plain one where it was.
  if (on == (accumulation_ != nullptr)) {
    if (s.table.sun_pass.pipeline.valid()) std::swap(pipelines_.sun_pass, s.table.sun_pass);
    ++s.switches;
    ENGINE_LOG_INFO(log_renderer, "the accumulation is switched", log::field("on", on),
                    log::field("frame", frames_ever_));
  }
  drop_accumulation_switch();  // what was drawn, and what was made and not needed
}

// The table and its work forgotten: its entries not started never start, the job in flight ends,
// and what was made goes. Nothing in it is drawn, or the device is idle.
void SceneRenderer::drop_accumulation_switch() noexcept {
  if (switch_ == nullptr) return;
  AccumulationSwitch& s = *switch_;
  if (s.region != 0) {
    s.runner->release(s.region);
    s.runner->drain();
  }
  if (device_ != nullptr) {
    s.table.destroy(*device_);
    gfx::destroy_compute_pipeline(*device_, s.accumulate);
  }
  s.table = Pipelines{};
  s.accumulate = gfx::ComputePipeline{};
  s.entries.clear();
  s.region = 0;
  s.stage = AccumulationSwitch::Stage::none;
}

void SceneRenderer::end_accumulation_switch() noexcept {
  drop_accumulation_switch();
  delete switch_;  // engine-lint: allow-raw-new request_accumulation's
  switch_ = nullptr;
}

}  // namespace engine::renderer
