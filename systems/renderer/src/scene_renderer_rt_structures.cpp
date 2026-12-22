// **The bottom-level set by what frames built** (R439; renderer.md, the section of that name): the
// renderer's half of `renderer.rt.blas_by_use`, in a file of its own beside the chain's step
// (`SceneRenderer::begin_frame`, scene_renderer.cpp) and the scene's half (gpu_scene_rt_step.cpp).
//
// The per-instance bottom-level structures are built into one set made for a count, and the driver
// reserves its most for each. Until R439 the count was the worst case, a structure a record or a
// reference, whichever is fewer. The policy is the chain's arithmetic (`RtCapacity`, rt_capacity.h)
// with the chain's own numbers, counted in structures: what a frame wants is
// `k_cluster_record_count_blas_wanted`, read back with the chain's other words, and the set is made
// again by the step that makes the rest of the chain (rt_step.h), on the worker, swapped in at a
// frame's start.
//
// **It starts at the worst case, which is a guess**: no frame has built anything yet, and the first
// frames must not drop for a number nobody measured. The guess is given back after
// `renderer.rt.first_seconds` of frames, as the chain's own first capacity is (R81). After that a
// frame may want more than the set holds, which the worst case ruled out: a camera's cut is the
// hard case. The records pass keeps such a frame to the count by the keep rule and counts what it
// dropped; its count is read at the start of the frame `frames_in_flight` later, which waits for
// the larger set before it records. Where a step asked for earlier is still being made, that frame
// takes it instead and the next one asks: a frame more, as for the chain's other capacities.

#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/rt_keep.h>
#include <systems/renderer/scene_renderer.h>

#include <algorithm>
#include <string>

namespace engine::renderer {

// At a renderer's creation, with the chain's configuration. A renderer with the switch off never
// draws on a set an earlier renderer had sized by its frames: it makes the worst case again here,
// with no frame in flight.
bool SceneRenderer::start_rt_structures(const RtCapacityConfig& chain, f64 now,
                                        std::string* error) {
  GpuScene& scene = *scene_;
  // The cut's third capacity needs its histograms, which the scene made if the switch was on when
  // it laid the chain out: a switch turned on since waits for the next scene.
  rt_blas_by_use_ =
      rt_blas_by_use_tunable() &&
      scene.rt_keep_tables.size >= k_rt_keep_histograms_at + gfx::k_rt_keep_histogram_bytes_capped;
  rt_blas_floor_ = rt_blas_floor_tunable();
  scene.ask_rt_structures(0);
  const u32 held = scene.blas_set.max_structures;
  const u32 worst = scene.rt_structures_for(scene.rt_capacity(), scene.rt_reference_capacity());
  // Everything else as it stands, a capacity a complete frame took past the budget with it.
  if (!rt_blas_by_use_) {
    return held >= worst || scene.resize_ray_tracing(scene.rt_capacity(), error, true,
                                                     scene.rt_reference_capacity());
  }
  RtCapacityConfig config = chain;
  config.limit = rt_structure_records();
  rt_structures_.reset(config, held, now);
  rt_structures_could_ = scene.rt_frame_estimate() + scene.rt_reference_estimate();
  // A set an earlier renderer's frames sized is no guess: this one starts from it.
  rt_structures_.first_is_guess(held >= worst);
  if (!rt_structures_.provisional()) scene.ask_rt_structures(std::max(held, rt_blas_floor_));
  return true;
}

// The records the scene's instances could each want a structure for: the policy's limit.
u32 SceneRenderer::rt_structure_records() const noexcept {
  const u64 records = u64{scene_->rt_instance_slots()} * scene_->rt_record_halves();
  return static_cast<u32>(std::clamp<u64>(records, 1, 0xffffffffu));
}

// Whether the set should be made again at the chain's present capacities. Never when off.
bool SceneRenderer::rt_structures_moved() const noexcept {
  return rt_blas_by_use_ &&
         scene_->rt_structures_for(scene_->rt_capacity(), scene_->rt_reference_capacity()) !=
             scene_->blas_set.max_structures;
}

// Whether the last frame read back wanted more structures than the set now holds and a larger set
// can be had: at the worst case for the chain's capacities it is they that must grow.
bool SceneRenderer::rt_structures_short() const noexcept {
  return rt_blas_by_use_ && stats_.rt.blas_wanted > scene_->blas_set.max_structures;
}

// One frame's look, in `begin_frame` after its slot's words were folded: what the set should hold
// is asked of the scene, and whether that is not what it holds is the answer, which starts a step.
bool SceneRenderer::step_rt_structures(f64 now) {
  if (!rt_blas_by_use_) return false;
  GpuScene& scene = *scene_;
  const u32 records = rt_structure_records();
  const u32 held = scene.blas_set.max_structures;
  // The set is made again whenever the chain is, at the lesser of what was asked and the worst
  // case, and a relayout moves the records: the policy follows what the scene holds. While the
  // count is still the guess, another worst case is another guess, judged from here and remembered
  // as no peak.
  if (rt_structures_.provisional() &&
      (records != rt_structures_.limit() || held != rt_structures_.capacity())) {
    RtCapacityConfig config = rt_structures_.config();
    config.limit = records;
    rt_structures_.reset(config, held, now);
  } else if (records != rt_structures_.limit()) {
    rt_structures_.relimit(records, held, now);
  } else if (held != rt_structures_.capacity()) {
    rt_structures_.resized(held, now);
  }
  // A world still arriving has not shown its frames what it holds (R81's rule, with its headroom).
  if (rt_structures_.provisional()) {
    const u64 could = scene.rt_frame_estimate() + scene.rt_reference_estimate();
    const u64 headroom = rt_structures_could_ * rt_structures_.config().headroom_pct / 100;
    if (could > rt_structures_could_ + headroom) {
      rt_structures_could_ = could;
      rt_structures_.scene_grew(now);
    }
  }
  const u32 next = rt_structures_.observe(stats_.rt.blas_wanted, now);
  scene.ask_rt_structures(rt_structures_.provisional() ? 0u : std::max(next, rt_blas_floor_));
  return rt_structures_moved();
}

// A frame somebody waits for wanted more: the policy's growth, and never less than it wanted.
void SceneRenderer::grow_rt_structures(f64 now) {
  const u32 wanted = stats_.rt.blas_wanted;
  const u32 grown = rt_structures_.grow_to(wanted, now);
  scene_->ask_rt_structures(std::max({grown, wanted, rt_blas_floor_}));
}

// The frame's records pass, told the count of the set it builds into. With the switch off neither
// block is touched: the mode's bit is clear and the word stays the zero it was.
void SceneRenderer::cap_rt_structures(gfx::ClusterRecordParams& params,
                                      gfx::ClusterKeepTables& keep) const noexcept {
  if (!rt_blas_by_use_) return;
  params.mode |= gfx::k_cluster_records_structures_capped;
  keep.structure_capacity = scene_->blas_set.max_structures;
}

}  // namespace engine::renderer
