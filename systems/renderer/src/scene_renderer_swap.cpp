// A settings change swapped at a frame's boundary (roadmap R405, its second part; ADR-0087
// decision 9; renderer.md, "A settings change swapped at a frame's boundary";
// docs/experiments/pipelines-before-the-first-frame.md, section 8).
//
// Before R405 a host rebuilt the GPU scene and the renderer for any change of settings, and the
// frame waited for the whole new list. Now a change `settings_change` calls a swap (the shadow
// maps' mode or size and nothing else, settings_swap.h) is asked of the renderer instead: the
// descriptions the new settings give (`describe_scene_pipelines`, R383) are compared with the ones
// the drawn settings give, slot by slot, and those that differ are made on a runner of their own
// into a pending table while the frames draw the old one. `gfx::PipelineSwap` (part 1) keeps the
// books: the first frame's start that finds the region made swaps it in, and the old pipelines go
// once that frame's slot has come round again.
//
// **The swap's frame pays for the room** (the owner, 2026-12-20: the scene's buffers the cascades
// size are remade on the switch's frame, and no scene keeps their room for a mode it is not in):
// it waits for the device, as a resize does, and makes again the GPU scene's runs and blocks the
// count of cascades sizes (`GpuScene::fit_cascades`), each slot's cull and statistics blocks
// (`make_cascade_blocks`) and the atlas (`create_shadow_maps`). Memory and no pipeline: nothing is
// compiled on the frame's thread.
//
// **Only the maps' slots are made.** A difference anywhere else in the two lists — which a change
// of the maps alone does not make today — is refused before anything is asked, and the host
// rebuilds: the resolve and the fact sets' passes are the pipeline queue's (R402) and have a linear
// twin, and the cull's passes are bound into the instance cull at the load.
//
// **The frame's thread** asks (`request_settings`, between frames: the lists, the modules got
// from the library, one `want`), reads one region's state a frame while a change pends, and at the
// swap moves handles by slot. **The runner's thread** makes the entries into the pending table,
// which the frame's thread reads only once the runner's lock has said the region is made.

#include <core/hash/hash.h>
#include <core/log/log.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings_swap.h>

#include <renderer_log.h>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

namespace {

bool same_name(const char* a, const char* b) noexcept {
  if (a == nullptr || b == nullptr) return a == b;
  return std::strcmp(a, b) == 0;
}

bool same_specialization(const gfx::Specialization& a, const gfx::Specialization& b) noexcept {
  if (a.count != b.count) return false;
  for (u32 i = 0; i < a.count; ++i) {
    if (a.ids[i] != b.ids[i] || a.values[i] != b.values[i]) return false;
  }
  return true;
}

bool same_desc(const ScenePipelineDesc& a, const ScenePipelineDesc& b) noexcept {
  return a.slot == b.slot && a.index == b.index && a.kind == b.kind &&
         same_name(a.module, b.module) && same_name(a.entry, b.entry) &&
         same_name(a.fragment_module, b.fragment_module) &&
         same_name(a.fragment_entry, b.fragment_entry) && a.push_bytes == b.push_bytes &&
         a.bindless_set == b.bindless_set && a.color_format == b.color_format &&
         a.depth_format == b.depth_format && a.depth_test == b.depth_test &&
         a.depth_write == b.depth_write && same_specialization(a.specialization, b.specialization);
}

u64 hash_name(u64 h, const char* name) noexcept {
  return name == nullptr ? hash_combine(h, 0) : hash_bytes(name, std::strlen(name), h);
}

// A description's hash: what `same_desc` compares.
u64 desc_hash(const ScenePipelineDesc& d) noexcept {
  u64 h = hash_combine(static_cast<u64>(d.slot), static_cast<u64>(d.index));
  h = hash_combine(h, static_cast<u64>(d.kind));
  h = hash_name(h, d.module);
  h = hash_name(h, d.entry);
  h = hash_name(h, d.fragment_module);
  h = hash_name(h, d.fragment_entry);
  h = hash_combine(h, d.push_bytes);
  h = hash_combine(h, d.bindless_set ? 1u : 0u);
  h = hash_combine(h, static_cast<u64>(d.color_format));
  h = hash_combine(h, static_cast<u64>(d.depth_format));
  h = hash_combine(h, (d.depth_test ? 1u : 0u) | (d.depth_write ? 2u : 0u));
  h = hash_combine(h, d.specialization.count);
  for (u32 i = 0; i < d.specialization.count; ++i) {
    h = hash_combine(h, d.specialization.ids[i]);
    h = hash_combine(h, d.specialization.values[i]);
  }
  return h;
}

// The slots a change of the maps makes: the cascades' depth-only draws.
bool map_slot(ScenePipelineSlot slot) noexcept {
  return slot == ScenePipelineSlot::shadow || slot == ScenePipelineSlot::shadow_fallback ||
         slot == ScenePipelineSlot::shadow_masked ||
         slot == ScenePipelineSlot::shadow_fallback_masked;
}

// The list's key (`gfx::PipelineListKey`): the maps' descriptions in order, and the maps'
// settings, which a change of the count of cascades alone moves without moving a description. The
// other slots are left out: a change here never moves one, and the accumulation switched in play
// does (R496), which would make the maps drawn now read as a change of them. Never 0.
u64 list_key(const Vector<ScenePipelineDesc>& list, const ResolvedSettings& maps) noexcept {
  u64 h = hash_combine(maps.csm ? 1u : 0u, maps.shadow_cascades);
  h = hash_combine(h, maps.settings.shadow_map);
  h = hash_bytes(&maps.settings.shadow_distance, sizeof(f32), h);
  h = hash_combine(h, static_cast<u64>(maps.settings.shadows));
  for (const ScenePipelineDesc& d : list) {
    if (map_slot(d.slot)) h = hash_combine(h, desc_hash(d));
  }
  return h != 0 ? h : 1u;
}

const ScenePipelineDesc* find_slot(const Vector<ScenePipelineDesc>& list, ScenePipelineSlot slot,
                                   u8 index) noexcept {
  for (const ScenePipelineDesc& d : list) {
    if (d.slot == slot && d.index == index) return &d;
  }
  return nullptr;
}

}  // namespace

bool SceneRenderer::request_settings(const ResolvedSettings& asked, std::string* error) {
  // A host resolves its settings from the tunables each time, so after a fall it still asks for
  // the accumulation this renderer has no room for (R495): the same change without it, or a change
  // of the maps alone would read as one of the accumulation and be refused for a rebuild.
  ResolvedSettings next = asked;
  if (accumulation_refusal_.any() && next.accumulation == Accumulation::On) accumulation_off(next);
  // R496: nor does a host's resolution know what a game switched since the load.
  if (switch_ != nullptr && next.accumulation != Accumulation::Mean &&
      next.reconstruction_provider[0] == '\0') {
    copy_accumulation(next, resolved_);
  }
  const auto refuse = [&](const char* why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (device_ == nullptr || scene_ == nullptr) return refuse("no scene is loaded");
  if (recording_) return refuse("a settings change is asked between frames, not inside one");
  if (swap_broken_) return refuse("an earlier settings change could not be put in: a rebuild");
  const SettingsChange change = settings_change(resolved_, next);
  if (change == SettingsChange::rebuild)
    return refuse("the change is more than the shadow maps': a rebuild");
  const u32 cascades = next.csm ? next.shadow_cascades : 0u;
  if (!scene_->cascades_fit_pool(cascades))
    return refuse("the deformed-vertex pool's worst case grows with the cascades: a rebuild");
  // The two lists from the facts drawn now (the fact sets adopted since the load included) and the
  // options the load read, under the drawn settings and under the drawn settings with `next`'s
  // maps, so what the scene resolved for itself at its creation is kept.
  ResolvedSettings target = resolved_;
  copy_map_settings(target, next);
  ScenePipelineOptions options;
  options.diagnose = resolve_diagnose_;
  options.classes = resolve_classes_tunable();
  const ScenePipelineFacts facts = pipeline_facts();
  const Vector<ScenePipelineDesc> drawn =
      describe_scene_pipelines(facts, resolved_, options, desc_.color_format);
  const Vector<ScenePipelineDesc> wanted =
      describe_scene_pipelines(facts, target, options, desc_.color_format);
  Vector<SwapEntry> entries;
  Vector<ScenePipelineDesc> dropped;
  std::string why;
  for (const ScenePipelineDesc& d : wanted) {
    const ScenePipelineDesc* was = find_slot(drawn, d.slot, d.index);
    if (was != nullptr && same_desc(*was, d)) continue;
    if (!map_slot(d.slot)) return refuse("a pipeline other than the maps' differs: a rebuild");
    SwapEntry entry;
    entry.desc = d;
    entry.stage = shaders_.get(d.module, &why);
    entry.fragment = d.fragment_module != nullptr ? shaders_.get(d.fragment_module, &why) : nullptr;
    if (entry.stage == nullptr || (d.fragment_module != nullptr && entry.fragment == nullptr)) {
      if (error != nullptr) *error = why;
      return false;
    }
    entries.push_back(entry);
  }
  for (const ScenePipelineDesc& d : drawn) {
    if (find_slot(wanted, d.slot, d.index) != nullptr) continue;
    if (!map_slot(d.slot)) return refuse("a pipeline other than the maps' is dropped: a rebuild");
    dropped.push_back(d);
  }
  // One runner and one book for the renderer's life (part 1's rule: a table's id is dealt once).
  if (swap_ == nullptr) {
    gfx::PipelineQueueConfig config;
    config.max_jobs = 1;              // one change at a time
    config.cold_allowance_bytes = 0;  // one cold compile at a time (ADR-0087 decision 4)
    config.cache_control = device_->features().pipeline_cache_control;
    swap_runner_ = std::make_unique<gfx::PipelineRunner>(
        config, gfx::PipelineMaker{this, &SceneRenderer::make_swap_entry});
    gfx::PipelineSwapConfig swap_config;
    swap_config.frames_in_flight = frames_.frames_in_flight();
    swap_ = std::make_unique<gfx::PipelineSwap>(list_key(drawn, resolved_), swap_config);
  }
  const gfx::PipelineSwapAsk ask = swap_->ask(list_key(wanted, target));
  if (ask.release != 0) {
    // Superseded: its entries not started never start, and its job in flight ends before its
    // table goes (the host's call waits for that one job; never a frame).
    if (!swap_entries_.empty()) swap_runner_->release(ask.release);
    swap_runner_->drain();
    pending_table_.destroy(*device_);
    pending_table_ = Pipelines{};
    swap_entries_.clear();
    swap_dropped_.clear();
  }
  swap_failed_ = false;             // a change asked anew: what an earlier one failed is told
  if (ask.table == 0) return true;  // the drawn list again, or the pending one
  pending_settings_ = target;
  swap_dropped_ = dropped;
  swap_failed_said_ = false;
  swap_error_.clear();
  // Keyed by the region (part 1's rule): a list asked again after it retired is made again.
  for (SwapEntry& entry : entries)
    entry.key = hash_combine(desc_hash(entry.desc), ask.want);
  swap_entries_ = entries;  // before `want`: the runner reads them from its first job
  if (swap_entries_.empty()) {
    // A change of the count of cascades, their size or reach alone: no pipeline to make, and the
    // next frame's start makes the room.
    ENGINE_LOG_INFO(log_renderer, "a settings change asks for no pipeline",
                    log::field("cascades", cascades));
    return true;
  }
  Vector<gfx::PipelineQueueEntryDesc> descs;
  descs.reserve(swap_entries_.size());
  for (const SwapEntry& entry : swap_entries_) {
    gfx::PipelineQueueEntryDesc desc;
    desc.key = entry.key;
    desc.spirv_bytes = static_cast<u64>(entry.stage->spirv.size()) * sizeof(u32);
    desc.shader = entry.stage->name;
    desc.entry = entry.desc.entry;
    descs.push_back(desc);
  }
  swap_runner_->want(ask.want, descs.data(), static_cast<u32>(descs.size()),
                     gfx::PipelineWantKind::settings);
  ENGINE_LOG_INFO(log_renderer, "a settings change is being made",
                  log::field("pipelines", static_cast<u64>(swap_entries_.size())),
                  log::field("dropped", static_cast<u64>(swap_dropped_.size())),
                  log::field("cascades", cascades));
  return true;
}

// Between frames (a host's call): the runner's work ends, and a table the last swap took out that
// frames in flight may still read is let go once the device is idle, so the next frame's start
// swaps a made change rather than wait for that table (one retires at a time). The swap's clock
// moves on by the frames in flight, which the wait has completed.
void SceneRenderer::finish_settings_swap() {
  if (swap_runner_ == nullptr) return;
  swap_runner_->drain();
  if (swap_->retiring() != 0) {
    frames_.wait_idle();
    swap_clock_skip_ += frames_.frames_in_flight();
  }
}

gfx::PipelineSwapState SceneRenderer::settings_swap_state() const noexcept {
  return swap_ != nullptr ? swap_->state() : gfx::PipelineSwapState::idle;
}

u64 SceneRenderer::settings_swaps() const noexcept {
  return swap_ != nullptr ? swap_->counts().swapped : 0u;
}

// On the runner's thread, inside the job's scope: the entry the job's key names, into the pending
// table. A cache-only ask the driver refused made nothing, so the cold job that follows starts
// from an empty slot.
bool SceneRenderer::make_swap_entry(void* context, const gfx::PipelineJob& job) {
  SceneRenderer& self = *static_cast<SceneRenderer*>(context);
  for (const SwapEntry& entry : self.swap_entries_) {
    if (entry.key == job.key)
      return self.create_swap_entry(self.pending_table_, entry, &self.swap_error_);
  }
  return false;  // a superseded change's: `request_settings` drains before it forgets one
}

// Into `table`, which nothing draws yet: a settings change's, or the accumulation switch's (R496).
bool SceneRenderer::create_swap_entry(Pipelines& table, const SwapEntry& entry,
                                      std::string* error) {
  const gfx::Device& device = *device_;
  const PipelineSlotRef slot = slot_in(table, entry.desc.slot, entry.desc.index);
  const ScenePipelineDesc& d = entry.desc;
  switch (d.kind) {
    case ScenePipelineKind::compute: {
      if (slot.compute == nullptr) return false;
      if (slot.compute->pipeline.valid()) gfx::destroy_compute_pipeline(device, *slot.compute);
      const gfx::DescriptorSetLayoutHandle set_layout = scene_->bindless().layout();
      const std::span<const gfx::DescriptorSetLayoutHandle> sets =
          d.bindless_set ? std::span<const gfx::DescriptorSetLayoutHandle>(&set_layout, 1)
                         : std::span<const gfx::DescriptorSetLayoutHandle>();
      return gfx::create_compute_pipeline(device, entry.stage->module, d.entry, sets, d.push_bytes,
                                          d.specialization, *slot.compute, error);
    }
    case ScenePipelineKind::graphics: {
      if (slot.pipeline == nullptr) return false;
      if (slot.pipeline->valid()) gfx::destroy_pipeline(device, *slot.pipeline);
      gfx::GraphicsPipelineDesc desc;
      desc.vertex = entry.stage->module;
      desc.vertex_entry = d.entry;
      if (entry.fragment != nullptr) desc.fragment = entry.fragment->module;
      if (d.fragment_entry != nullptr) desc.fragment_entry = d.fragment_entry;
      desc.layout = scene_->bindless().pipeline_layout();
      desc.color_format = d.color_format;
      desc.depth_format = d.depth_format;
      desc.depth_test = d.depth_test;
      desc.depth_write = d.depth_write;
      desc.specialization = d.specialization;
      return gfx::create_graphics_pipeline(device, desc, *slot.pipeline, error);
    }
    case ScenePipelineKind::mesh: {
      if (slot.pipeline == nullptr) return false;
      if (slot.pipeline->valid()) gfx::destroy_pipeline(device, *slot.pipeline);
      gfx::MeshPipelineDesc desc;
      desc.mesh = entry.stage->module;
      desc.mesh_entry = d.entry;
      if (entry.fragment != nullptr) {
        desc.fragment = entry.fragment->module;
        desc.fragment_entry = d.fragment_entry;
      }
      desc.layout = scene_->bindless().pipeline_layout();
      desc.color_format = d.color_format;
      desc.depth_format = d.depth_format;
      desc.depth_test = d.depth_test;
      desc.depth_write = d.depth_write;
      return gfx::create_mesh_pipeline(device, desc, *slot.pipeline, error);
    }
  }
  return false;
}

// At a frame's start, after its slot's wait and before its first command. A failure is logged here
// and told by `settings_swap_failed`; a frame with nothing to swap makes no string.
void SceneRenderer::adopt_settings_swap() {
  const gfx::PipelineRegionId region = swap_->pending_region();
  gfx::PipelineRegionState state = gfx::PipelineRegionState::unknown;
  if (region != 0) {
    state = swap_entries_.empty() ? gfx::PipelineRegionState::ready
                                  : swap_runner_->region_state(region);
  }
  const gfx::PipelineSwapStep step = swap_->boundary(frames_ever_ + swap_clock_skip_, state);
  if (step.retire != 0) {
    // The frames that drew the last swap's old pipelines have completed (part 1's rule).
    retiring_table_.destroy(*device_);
    retiring_table_ = Pipelines{};
  }
  if (step.failed != 0) {
    if (!swap_entries_.empty() && step.release != 0) swap_runner_->release(step.release);
    swap_runner_->drain();  // a failed region's other job in flight, at most one
    pending_table_.destroy(*device_);
    pending_table_ = Pipelines{};
    swap_entries_.clear();
    swap_dropped_.clear();
    swap_failed_ = true;  // the old settings draw, not the asked ones: the caller's to learn
    if (!swap_failed_said_) {
      swap_failed_said_ = true;
      ENGINE_LOG_WARN(log_renderer, "a settings change's pipelines failed; the old ones draw",
                      log::field("error", std::string_view(swap_error_)));
    }
    return;
  }
  if (!step.swapped) return;
  if (!swap_entries_.empty() && step.release != 0) swap_runner_->release(step.release);
  // The room: memory and no pipeline, once, with the device idle, as a resize makes its targets.
  // The error's text is made here, on the swap's frame alone: a string on every frame's path is a
  // heap proxy a frame in a debug build (renderer.md, "The frame loop allocates nothing").
  std::string why;
  frames_.wait_idle();
  const u32 cascades = pending_settings_.csm ? pending_settings_.shadow_cascades : 0u;
  const u32 cascades_before = resolved_.csm ? resolved_.shadow_cascades : 0u;
  ResolvedSettings before = resolved_;
  bool ok = scene_->fit_cascades(pending_settings_, &why);
  if (ok && cascades != cascades_before && !make_cascade_blocks(cascades, &why)) {
    // Back to the count the blocks are sized by. Should that fail too, the scene keeps the new
    // count and the blocks the old, so the maps go off: no pass sizes a write by a count the
    // blocks do not hold (the invariant stated in `fold_visible`, where the count is read).
    if (!scene_->fit_cascades(before, nullptr)) resolved_.csm = false;
    ok = false;
  }
  if (!ok) {
    // None of the change's pipelines is in: the old ones draw in the old room, or, where the room
    // could not be put back, with no maps; any later change is a rebuild (`swap_broken_`), since
    // the book says the new list is drawn, and the caller learns of it (`settings_swap_failed`).
    swap_broken_ = true;
    swap_failed_ = true;
    pending_table_.destroy(*device_);
    pending_table_ = Pipelines{};
    swap_entries_.clear();
    swap_dropped_.clear();
    ENGINE_LOG_ERROR(log_renderer, "a settings change could not be put in",
                     log::field("error", std::string_view(why)), log::field("maps", resolved_.csm));
    return;
  }
  destroy_shadow_maps();
  copy_map_settings(resolved_, pending_settings_);
  if (!create_shadow_maps(&why)) {
    // No atlas to draw the maps into: the new pipelines go in and the frames draw no maps (the
    // cascades' room stays made at the new count, which the blocks hold).
    resolved_.csm = false;
    swap_broken_ = true;
    swap_failed_ = true;
    ENGINE_LOG_ERROR(log_renderer, "a settings change's atlas could not be made; no maps draw",
                     log::field("error", std::string_view(why)));
  }
  // The new pipelines in by slot; the drawn ones into the pending table, which retires.
  const auto exchange = [this](ScenePipelineSlot slot, u8 index) {
    const PipelineSlotRef drawn_slot = slot_in(pipelines_, slot, index);
    const PipelineSlotRef made_slot = slot_in(pending_table_, slot, index);
    if (drawn_slot.compute != nullptr) std::swap(*drawn_slot.compute, *made_slot.compute);
    if (drawn_slot.pipeline != nullptr) std::swap(*drawn_slot.pipeline, *made_slot.pipeline);
  };
  for (const SwapEntry& entry : swap_entries_)
    exchange(entry.desc.slot, entry.desc.index);
  for (const ScenePipelineDesc& d : swap_dropped_)
    exchange(d.slot, d.index);
  retiring_table_ = pending_table_;
  pending_table_ = Pipelines{};
  ENGINE_LOG_INFO(log_renderer, "a settings change is in",
                  log::field("pipelines", static_cast<u64>(swap_entries_.size())),
                  log::field("dropped", static_cast<u64>(swap_dropped_.size())),
                  log::field("cascades", cascades), log::field("frame", frames_ever_));
  swap_entries_.clear();
  swap_dropped_.clear();
}

// Before the pipelines are made again (a shader reload) and at `destroy`: a pending change is let
// go first, so its entries not started never start, then the job in flight ends, and its table is
// destroyed, never drawn. The book forgets it at the next ask (its region is released).
void SceneRenderer::drop_settings_swap() noexcept {
  if (swap_ == nullptr) return;
  const gfx::PipelineRegionId region = swap_->pending_region();
  if (region != 0 && !swap_entries_.empty()) swap_runner_->release(region);
  swap_runner_->drain();
  if (device_ != nullptr) pending_table_.destroy(*device_);
  pending_table_ = Pipelines{};
  swap_entries_.clear();
  swap_dropped_.clear();
  // The book's pending change is asked away by asking for the drawn list: its region is released
  // above, so the ask hands back a region the queue no longer knows, which is harmless.
  (void)swap_->ask(swap_->drawn_list());
}

}  // namespace engine::renderer
