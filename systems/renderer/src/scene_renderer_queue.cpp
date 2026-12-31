// The pipeline queue in the renderer (roadmap R402, its third part; ADR-0087 decisions 4 to 6 and
// 10; docs/subsystems/renderer.md, "A tile's mesh waits for its pipelines").
//
// A tile's mesh can bring four facts the load's pipelines were not made for (a stochastic, a
// projected, a declared-specular or a smooth material: `GpuScene::admit_mesh`). Before R402 the
// mesh drew by a fallback for them and the fact was recorded for the next load (R378). With
// `renderer.pipelines.queue` on, the mesh is held instead: the tile goes on drawing what it drew
// (its last build, or nothing of that tile's placements, as while a mesh is still being built),
// the pipelines whose choice those facts change are made by a `gfx::PipelineRunner` on its own
// thread, cache-only first where the device offers it, and the frame that finds them made swaps
// them in at its start and turns the scene's facts on, after which the mesh is admitted with its
// own materials. Nothing is drawn wrong and nothing is made on the frame's thread.
//
// **One set at a time.** The facts only grow (a load's, then what tiles bring), there are four of
// them, and the set is one queue entry made by one job: the resolve's module is the cost (a cold
// compile of 95 s on the development desktop for the stochastic resolve), and the four small
// passes beside it come from the driver's cache in milliseconds. A fact that arrives while a set
// is being made waits for that set to be put in and is asked for then (`mesh_held`).
//
// **What the frame's thread does**: forms the set and asks for it once (a module may be loaded and
// names are copied: once a set, never in a steady frame), asks one region's state a frame under
// the runner's lock while a set is pending, and swaps five handles at a frame's boundary. The
// pipelines a swap takes out are destroyed once the frames that drew with them are done.

#include <core/hash/hash.h>
#include <core/log/log.h>
#include <domain/gfx/gi_cache.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/scene_facts.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sun_disc.h>

#include <renderer_log.h>
#include <resolve_classes.h>
#include <string>
#include <string_view>
#include <utility>

namespace engine::renderer {

void SceneRenderer::FactPipelines::destroy(const gfx::Device& device) noexcept {
  if (resolve.valid()) gfx::destroy_pipeline(device, resolve);
  if (resolve_linear.valid()) gfx::destroy_pipeline(device, resolve_linear);
  resolve = resolve_linear = {};
  if (half_sun.pipeline.valid()) gfx::destroy_compute_pipeline(device, half_sun);
  if (sun_pass.pipeline.valid()) gfx::destroy_compute_pipeline(device, sun_pass);
  if (gi_sample.pipeline.valid()) gfx::destroy_compute_pipeline(device, gi_sample);
  if (water_reflect.pipeline.valid()) gfx::destroy_compute_pipeline(device, water_reflect);
  if (gi_shade.pipeline.valid()) gfx::destroy_compute_pipeline(device, gi_shade);
  half_sun = sun_pass = gi_sample = gi_shade = water_reflect = {};
}

// The resolve's pipeline as every maker of it describes it: the frame's own, its linear twin and
// the queue's (the module and its specialization from `resolve_pipeline_choice`).
gfx::GraphicsPipelineDesc SceneRenderer::resolve_desc_of(
    const gfx::Shader& resolve, const gfx::Specialization& specialization, gfx::Format format,
    gfx::PipelineLayoutHandle layout) noexcept {
  gfx::GraphicsPipelineDesc desc;
  desc.vertex = resolve.module;
  desc.vertex_entry = "vs_fullscreen";
  desc.fragment = resolve.module;
  desc.fragment_entry = "fs_resolve";
  desc.layout = layout;
  desc.color_format = format;
  desc.specialization = specialization;
  return desc;
}

// The constants the half-rate sun pass, the sun pass and the bounce share with the resolve (R126,
// R283, R69): of the facts a tile can bring, the declared reflectance and the projection. R383: the
// load's list describes them by the same functions (scene_pipeline_descs.h), with the renderer's
// own light cap, which `pipeline_facts` carries.
gfx::Specialization SceneRenderer::fact_specialization(const ScenePipelineFacts& facts) const {
  ScenePipelineFacts capped = facts;
  capped.light_cap = light_cap_;
  return scene_fact_specialization(capped);
}

// The bounce's sample (R347, R389): the one bit of the resolve's word it reads, the lamps at its
// hits and their webs, only where its hits are lit by lamps at all.
gfx::Specialization SceneRenderer::gi_sample_specialization(const ScenePipelineFacts& facts) const {
  ScenePipelineFacts capped = facts;
  capped.light_cap = light_cap_;
  return scene_gi_sample_specialization(capped, resolve_diagnose_, resolved_.gi_sample_word());
}

// At the load, after its own list: only with the tunable on and a mesh room (the one way a fact
// arrives after the load), and only where the resolve is one draw and nothing else — the resolve
// by pixel class (R151, a diagnostic) makes pipelines this set does not name, `cycle` among them
// (it draws them every few blocks of frames), so the queue stays off under every mode but `off`.
bool SceneRenderer::create_pipeline_queue(std::string* error) {
  (void)error;  // nothing here fails: a runner that cannot start a thread is the platform's abort
  if (!pipeline_queue_tunable() || scene_ == nullptr || scene_->mesh_room().slots == 0) return true;
  const bool one_draw = resolve_class_mode_for(resolve_classes_tunable(), scene_->has_masked()) ==
                            ResolveClassMode::Off ||
                        resolved_.direct;
  if (!one_draw) {
    ENGINE_LOG_INFO(log_renderer, "the pipeline queue stays off",
                    log::field("reason",
                               "renderer.resolve.classes draws the resolve by class, "
                               "whose pipelines the queue's set does not name"));
    return true;
  }
  gfx::PipelineQueueConfig config;
  config.max_jobs = 1;              // one set at a time (above)
  config.cold_allowance_bytes = 0;  // one cold compile at a time (ADR-0087 decision 4)
  config.cache_control = device_->features().pipeline_cache_control;  // decision 10
  runner_ = std::make_unique<gfx::PipelineRunner>(
      config, gfx::PipelineMaker{this, &SceneRenderer::make_fact_set});
  held_.clear();
  held_.resize(scene_->mesh_room().slots);  // never grows after this
  scene_->set_fact_gate(GpuScene::FactGate{this, &SceneRenderer::hold_for_facts});
  ENGINE_LOG_INFO(log_renderer, "the pipeline queue is on",
                  log::field("cache_only_first", config.cache_control),
                  log::field("mesh_slots", static_cast<u64>(held_.size())));
  return true;
}

// `GpuScene::admit_mesh`'s gate, on the frame's thread between frames: holds a mesh whose facts
// the drawn pipelines lack, and asks for them when no set is being made.
bool SceneRenderer::hold_for_facts(void* context, u32 facts) {
  SceneRenderer& self = *static_cast<SceneRenderer*>(context);
  if (self.runner_ == nullptr) return false;
  const u32 lack = facts & ~self.made_facts_;
  if (lack == 0) return false;  // adopted already: the scene's flags say so, and this is not asked
  const FactSet& before = self.pending_;
  if ((before.refused || before.failed) && (lack & ~before.facts) != 0) {
    // A set that could not be made holds what it covers for good (decision 6) and nothing more:
    // a fact it does not cover draws by its fallback, as with the queue off (R378).
    if (!before.fallback_said) {
      self.pending_.fallback_said = true;
      ENGINE_LOG_WARN(log_renderer, "a tile's mesh draws its fallback: the set before it failed",
                      log::field("facts", static_cast<u64>(facts)),
                      log::field("failed_set", static_cast<u64>(before.facts)));
    }
    return false;
  }
  ++self.holds_;
  if (self.pending_.facts == 0) self.request_fact_set(lack);
  return true;
}

void SceneRenderer::request_fact_set(u32 lack) {
  FactSet& set = pending_;
  set = FactSet{};
  set.facts = made_facts_ | lack;
  ScenePipelineFacts& facts = set.pipeline_facts;
  facts = pipeline_facts();  // the load's and what was adopted since
  facts.stochastic = facts.stochastic || (lack & k_scene_fact_stochastic) != 0;
  facts.projection = facts.projection || (lack & k_scene_fact_projection) != 0;
  facts.specular = facts.specular || (lack & k_scene_fact_specular) != 0;
  facts.reflect = facts.reflect || (lack & k_scene_fact_reflect) != 0;
  const ResolvePipelineChoice choice =
      resolve_pipeline_choice(facts, resolved_.shadows, resolve_diagnose_);
  std::string why;
  set.resolve = shaders_.get(choice.module, &why);
  if (set.resolve != nullptr && resolved_.shadows)
    set.half = shaders_.get("resolve_half_sun", &why);
  // R162: the sun pass's slot made from the alternating module, by the renderer's own test.
  const bool sun_alternates = sun_alternate_ != nullptr;
  if (set.half != nullptr && sun_alternates)
    set.sun_alternate = shaders_.get("sun_alternate", &why);
  if (set.resolve != nullptr && resolved_.gi_mode != GiMode::Off)
    set.gi = shaders_.get(
        scene_gi_sample_module(scene_->has_terrain_materials(), resolved_.gi_split), &why);
  const bool reflect_pass = water_reflect_pass_made(facts, resolved_.shadows) && !resolved_.direct;
  if (set.resolve != nullptr && reflect_pass)  // R380: a stochastic fact picks its module too
    set.water_reflect =
        shaders_.get(water_reflect_pass_choice(facts, resolve_diagnose_).module, &why);
  set.one_draw = true;  // `create_pipeline_queue` keeps the queue off otherwise
  set.linear = linear_wanted();
  if (set.resolve == nullptr || (resolved_.shadows && set.half == nullptr) ||
      (sun_alternates && set.sun_alternate == nullptr) ||
      (resolved_.gi_mode != GiMode::Off && set.gi == nullptr) ||
      (reflect_pass && set.water_reflect == nullptr)) {
    set.refused = true;  // the meshes stay held, as for a failed entry (decision 6)
    set.error = why;
    return;
  }
  // Every module the set makes from, the facts, and the drops so far: a set asked again after a
  // reload is a new entry, never the forgotten one's, which may stand `ready` with nothing made.
  set.key = hash_combine(set.resolve->hash, set.half != nullptr ? set.half->hash : 0u);
  set.key = hash_combine(set.key, set.gi != nullptr ? set.gi->hash : 0u);
  if (set.water_reflect != nullptr) set.key = hash_combine(set.key, set.water_reflect->hash);
  if (set.sun_alternate != nullptr) set.key = hash_combine(set.key, set.sun_alternate->hash);
  set.key = hash_combine(set.key, static_cast<u64>(set.facts));
  set.key = hash_combine(set.key, fact_generation_);
  gfx::PipelineQueueEntryDesc entry;
  entry.key = set.key;
  entry.spirv_bytes = static_cast<u64>(set.resolve->spirv.size()) * sizeof(u32);
  entry.cold_peak_bytes = 0;  // no estimate yet: the allowance's default is one at a time
  entry.shader = set.resolve->name;
  entry.entry = "vs_fullscreen/fs_resolve";
  const gfx::PipelineRegionId region = set.facts;
  runner_->want(region, &entry, 1);
  // The mesh is built and its textures are in: its region waits from now, so it is counted late
  // and its entry goes ahead of anything nobody waits on (decision 4). Asked ahead of the
  // content, from the regions of R378's record, is the next part's.
  (void)runner_->wait(region);
  ENGINE_LOG_INFO(log_renderer, "a tile's mesh waits for its pipelines",
                  log::field("facts", static_cast<u64>(set.facts)),
                  log::field("lacked", static_cast<u64>(lack)),
                  log::field("shader", std::string_view(set.resolve->name)));
}

// On the runner's thread, inside the job's scope: the set the job's key names.
bool SceneRenderer::make_fact_set(void* context, const gfx::PipelineJob& job) {
  SceneRenderer& self = *static_cast<SceneRenderer*>(context);
  FactSet& set = self.pending_;
  if (job.key != set.key) return false;  // never: `drop_fact_set` waits before it forgets a set
  // A cache-only ask the driver refused part-way leaves what it made before the refusal; the cold
  // job that follows makes the whole set again (those come from the cache).
  set.made.destroy(*self.device_);
  set.error.clear();
  return self.make_fact_pipelines(set);
}

bool SceneRenderer::make_fact_pipelines(FactSet& set) const {
  const gfx::Device& device = *device_;
  gfx::BindlessSet& bindless = scene_->bindless();
  const ResolvePipelineChoice choice =
      resolve_pipeline_choice(set.pipeline_facts, resolved_.shadows, resolve_diagnose_);
  gfx::Specialization spec = fact_specialization(set.pipeline_facts);  // the two sun passes'
  // R455: as the load's list describes them.
  sun_disc_specialize(spec, resolved_.shadows && set.pipeline_facts.sun_disc);
  const gfx::DescriptorSetLayoutHandle set_layout = bindless.layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> layouts(&set_layout, 1);
  std::string* error = &set.error;
  if (set.one_draw && !gfx::create_graphics_pipeline(
                          device,
                          resolve_desc_of(*set.resolve, choice.specialization, desc_.color_format,
                                          bindless.pipeline_layout()),
                          set.made.resolve, error)) {
    return false;
  }
  if (set.linear && !gfx::create_graphics_pipeline(
                        device,
                        resolve_desc_of(*set.resolve, choice.specialization, k_frame_pass_format,
                                        bindless.pipeline_layout()),
                        set.made.resolve_linear, error)) {
    return false;
  }
  if (set.half != nullptr) {
    if (!gfx::create_compute_pipeline(device, set.half->module, "half_sun_main", layouts,
                                      sizeof(u64), spec, set.made.half_sun, error)) {
      return false;
    }
    // One creation for both modules (R162), as `describe_scene_pipelines` has one description:
    // whatever specializes the sun pass specializes the alternating one.
    if ((resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u &&
        !gfx::create_compute_pipeline(
            device, set.sun_alternate != nullptr ? set.sun_alternate->module : set.half->module,
            set.sun_alternate != nullptr ? "sun_alternate_main" : "sun_pass_main", layouts,
            sizeof(u64), sun_pass_specialization(spec, set.pipeline_facts), set.made.sun_pass,
            error)) {
      return false;
    }
  }
  // R380: beside the resolve that reads it, so the two shade a hit by the same facts.
  if (set.water_reflect != nullptr &&
      !gfx::create_compute_pipeline(
          device, set.water_reflect->module, "water_reflect_main", layouts, sizeof(u64),
          water_reflect_pass_choice(set.pipeline_facts, resolve_diagnose_).specialization,
          set.made.water_reflect, error)) {
    return false;
  }
  if (set.gi == nullptr) return true;
  const gfx::Specialization gi = gi_sample_specialization(set.pipeline_facts);
  if (!gfx::create_compute_pipeline(device, set.gi->module,
                                    scene_gi_sample_entry(resolved_.gi_split), layouts,
                                    sizeof(gfx::GiStepPush), gi, set.made.gi_sample, error)) {
    return false;
  }
  return !resolved_.gi_split ||
         gfx::create_compute_pipeline(device, set.gi->module, "gi_shade_main", layouts,
                                      sizeof(gfx::GiStepPush), gi, set.made.gi_shade, error);
}

// At a frame's start, after its slot's wait and before anything is recorded: the pipelines a swap
// took out go once the frames that drew with them are done, and a set made since is put in.
void SceneRenderer::adopt_fact_set() {
  if (runner_ == nullptr) return;
  if (retired_held_ && frames_ever_ >= retired_at_ + frames_.frames_in_flight()) {
    retired_set_.destroy(*device_);
    retired_held_ = false;
  }
  if (pending_.facts == 0) return;
  if (pending_.refused) {
    if (!pending_.said) {
      pending_.said = true;
      ENGINE_LOG_WARN(log_renderer, "a tile's pipelines cannot be made; its meshes stay held",
                      log::field("facts", static_cast<u64>(pending_.facts)),
                      log::field("error", std::string_view(pending_.error)));
    }
    return;
  }
  const gfx::PipelineRegionState state = runner_->region_state(pending_.facts);
  if (state == gfx::PipelineRegionState::failed) {
    pending_.failed = true;
    if (!pending_.said) {
      pending_.said = true;
      ENGINE_LOG_WARN(log_renderer, "a tile's pipelines failed; its meshes stay held",
                      log::field("facts", static_cast<u64>(pending_.facts)),
                      log::field("error", std::string_view(pending_.error)));
    }
    return;
  }
  if (state != gfx::PipelineRegionState::ready) return;
  if (retired_held_) return;  // the last swap's are still in flight: the frame after
  // The set's handles in, the drawn ones into the set, which becomes the retired set.
  FactPipelines& made = pending_.made;
  if (pending_.one_draw) std::swap(pipelines_.resolve, made.resolve);
  if (pending_.linear) std::swap(pipelines_.resolve_linear, made.resolve_linear);
  if (pending_.half != nullptr) {
    std::swap(pipelines_.half_sun, made.half_sun);
    std::swap(pipelines_.sun_pass, made.sun_pass);
  }
  if (pending_.gi != nullptr) {
    std::swap(pipelines_.gi_sample, made.gi_sample);
    std::swap(pipelines_.gi_shade, made.gi_shade);
  }
  if (pending_.water_reflect != nullptr) std::swap(pipelines_.water_reflect, made.water_reflect);
  retired_set_ = made;
  made = FactPipelines{};
  retired_at_ = frames_ever_;
  retired_held_ = true;
  scene_->adopt_facts(pending_.facts & ~made_facts_);
  made_facts_ = pending_.facts;
  ++swaps_;
  runner_->release(pending_.facts);
  const gfx::PipelineQueueCounts counts = runner_->counts();
  ENGINE_LOG_INFO(log_renderer, "a tile's pipelines are in",
                  log::field("facts", static_cast<u64>(made_facts_)),
                  log::field("from_cache", counts.from_cache),
                  log::field("compiled_cold", counts.compiled_cold),
                  log::field("longest_wait_ms", static_cast<f64>(counts.longest_wait_us) / 1.0e3));
  pending_ = FactSet{};
}

// Before the pipelines are made again (a shader reload) and at `destroy`: the set's region is let
// go first, so an entry not yet started (a cache-only ask the driver refused and the cold compile
// it would start among them) is never started; then the job in flight ends, since it makes from
// modules a reload replaces and on the device `destroy` ends — the longest wait is that one job,
// a cold compile at worst, which cannot be cut short. The set is forgotten and its key with it
// (`fact_generation_`), and a mesh still held asks again at its next admission.
void SceneRenderer::drop_fact_set() noexcept {
  if (runner_ == nullptr) return;
  if (pending_.facts != 0 && !pending_.refused) runner_->release(pending_.facts);
  runner_->drain();  // released: what is pending is the job in flight, if any
  pending_.made.destroy(*device_);
  pending_ = FactSet{};
  ++fact_generation_;
}

bool SceneRenderer::mesh_held(u32 mesh, const PlacementMeshData& data) const noexcept {
  if (runner_ == nullptr || scene_ == nullptr) return false;
  const u32 first = scene_->mesh_room().first_mesh;
  if (mesh < first || mesh - first >= held_.size()) return false;
  const HeldMesh& held = held_[mesh - first];
  if (held.facts == 0 || held.source != data.source.source_hash) return false;
  const u32 lack = held.facts & ~made_facts_;
  // Held while a set is alive (the mesh is asked once it is in), or behind one that failed and
  // covers it; behind a failed set that does not, the admission runs and the gate lets it draw
  // by its fallback.
  if (lack == 0 || pending_.facts == 0) return false;
  return !(pending_.refused || pending_.failed) || (lack & ~pending_.facts) == 0;
}

void SceneRenderer::drain_pipeline_queue() {
  if (runner_ != nullptr) runner_->drain();
}

JsonValue SceneRenderer::pipeline_queue_json() const {
  JsonValue out = JsonValue::object();
  out.set("on", JsonValue(runner_ != nullptr));
  if (runner_ == nullptr) return out;
  const gfx::PipelineQueueCounts c = runner_->counts();
  out.set("cache_asks", JsonValue(c.cache_asks));
  out.set("from_cache", JsonValue(c.from_cache));
  out.set("compile_required", JsonValue(c.compile_required));
  out.set("compiled_cold", JsonValue(c.compiled_cold));
  out.set("failed", JsonValue(c.failed));
  out.set("raised", JsonValue(c.raised));
  out.set("regions_wanted", JsonValue(c.regions_wanted));
  out.set("regions_late", JsonValue(c.regions_late));
  out.set("regions_failed", JsonValue(c.regions_failed));
  out.set("longest_wait_ms", JsonValue(static_cast<f64>(c.longest_wait_us) / 1.0e3));
  out.set("pending", JsonValue(runner_->pending()));
  out.set("swaps", JsonValue(swaps_));
  out.set("holds", JsonValue(holds_));
  // The slots whose last admission was held for facts not adopted yet: a slot whose mesh left with
  // its tile before it came in is counted until the slot is admitted or retired again, and a mesh
  // whose facts are in is not, though its own admission comes at the next commit.
  u32 held = 0;
  for (const HeldMesh& h : held_)
    held += (h.facts & ~made_facts_) != 0 ? 1u : 0u;
  out.set("held", JsonValue(held));
  out.set("facts", JsonValue(made_facts_));
  return out;
}

}  // namespace engine::renderer
