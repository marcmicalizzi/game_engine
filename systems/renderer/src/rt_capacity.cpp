#include <foundation/tunables/tunables.h>
#include <systems/renderer/rt_capacity.h>

#include <algorithm>

namespace engine::renderer {

namespace {

// Read once, when a scene is created or a renderer is (docs/subsystems/renderer.md, "The ray
// tracing chain's memory"). They live in this file because it is the one every reader links:
// `GpuScene` turns the budget into a cluster count and `SceneRenderer` reads the other two.
tunables::Int rt_budget_mib{"renderer.rt.budget_mib", 0, 0, 1 << 20,
                            "Most device memory the per-frame cluster acceleration structures "
                            "may take, in MiB; 0 follows the device (a sixteenth of its memory, "
                            "512 to 4,096 MiB); a frame past it drops whole instances' structures, "
                            "shadow casters first"};
tunables::Int rt_headroom_pct{"renderer.rt.headroom_pct", 25, 0, 400,
                              "Room the cluster acceleration structures keep above what recent "
                              "frames built, as a percentage of it"};
// R116 (2026-11-02): the window is wall time, not frames — a load's fast frames were a whole window
// of 240 three seconds after the start — and a shrink keeps half the last minute's peak, which a
// growth goes straight back to (rt_capacity.h).
// R152 (2026-11-12): 120 s where it was ten. On the owner's v41 walk
// (docs/experiments/rt-chain-walk-2026-11-12.md) a ten-second window shrank the chain 18 times and
// 16 of the 17 growths after went back to a capacity a shrink had just given up; replayed through
// this arithmetic, two minutes shrinks it once and no growth undoes a shrink, for 0.73 GB more of
// capacity held on average (2.86 GB against 2.13). `RtCapacityConfig`'s own default stays ten,
// the arithmetic the CPU cases pin.
tunables::Float rt_shrink_seconds{"renderer.rt.shrink_seconds", 120.0, 0.0, 86400.0,
                                  "Seconds of wall time the ray tracing chain's demand must stay "
                                  "under half its capacity before the capacity shrinks"};
// R81 (2026-11-17): a first capacity that was a guess is judged after ten seconds of frames, not
// held for the shrink window and then halved (docs/experiments/rt-structures-memory-2026-11-17.md).
// Ten, because it is the window R116 chose for a view to have shown what it wants, and a world's
// inner rings have arrived by then; 0 is the rule before.
tunables::Float rt_first_seconds{"renderer.rt.first_seconds", 10.0, 0.0, 86400.0,
                                 "Seconds of frames after which a ray tracing chain whose first "
                                 "capacity was a guess (less than its union) gives back what the "
                                 "frames did not want; 0 holds the guess like any capacity"};
// R152: the frame's cluster structures in chunks, and a step made on the worker (rt_capacity.h).
tunables::Int rt_chunk_knob{"renderer.rt.chunk_clusters", 65536, 0, 1 << 24,
                            "The frame's cluster structures stand in chunks of this many, "
                            "each a buffer and a build of its own, so a resize makes only the "
                            "chunks it lacks; 0 is one buffer for the whole capacity"};
tunables::Bool rt_step_on_worker{
    "renderer.rt.step_on_worker", true,
    "Make a resize of the ray tracing chain on a worker and take it on the frame's thread "
    "when it is ready, instead of allocating on the frame's thread (R152)"};
tunables::Float rt_peak_seconds{"renderer.rt.peak_seconds", 60.0, 0.0, 86400.0,
                                "Seconds the ray tracing chain remembers the largest capacity it "
                                "held: a growth goes back to it, and a shrink keeps a share of it"};
tunables::Int rt_floor_pct{"renderer.rt.floor_pct", 50, 0, 100,
                           "The least share of the last peak_seconds' largest capacity a shrink "
                           "of the ray tracing chain leaves, as a percentage"};
tunables::Int rt_shrink_frames{"renderer.rt.shrink_frames", 240, 0, 1 << 24,
                               "Frames a shrink window of the ray tracing chain holds at the "
                               "least, beside its shrink_seconds"};
tunables::Int rt_peak_frames{"renderer.rt.peak_frames", 3600, 0, 1 << 24,
                             "Frames the ray tracing chain remembers the largest capacity it held "
                             "for at the least, beside peak_seconds"};
tunables::Bool rt_swap_resize{
    "renderer.rt.swap_resize", true,
    "Make the ray tracing chain's new buffers while the frames in flight read "
    "the old ones and free those when the frames complete, instead of waiting "
    "for the device first (R116)"};
tunables::Bool rt_swap_references{
    "renderer.rt.swap_references", true,
    "Swap a step of the cluster cache's references like the chain's own buffers, "
    "each frame slot reading its own copy of the cache's table, instead of "
    "waiting for the device (R130)"};
// R128 (2026-11-04): the chain's retired buffers freed on a worker, not on the frame's thread.
tunables::Bool rt_free_on_worker{
    "renderer.rt.free_on_worker", true,
    "Free the ray tracing chain's buffers a resize retired on a worker once their frames "
    "have completed, instead of on the frame's thread (R128); false is the frame's thread"};
// R128 (2026-11-04): a growth while the demand rises reaches past it by the rise per frame times
// this many frames (rt_capacity.h, `RtCapacityConfig::slope_frames`).
tunables::Int rt_slope_frames{"renderer.rt.slope_frames", 4, 0, 64,
                              "Frames of the demand's rise a growth of the ray tracing chain "
                              "reaches ahead by while the demand rises: the read-back's two and "
                              "the frames in flight; 0 grows to the demand alone"};
tunables::Int rt_step{"renderer.rt.step_clusters", 4096, 1, 1 << 24,
                      "The ray tracing chain's capacity moves in multiples of this many clusters "
                      "(4,096 is 24 MiB of cluster structures on the RTX 5090)"};

tunables::Bool rt_static_forms{
    "renderer.rt.static_forms", true,
    "Draw a streamed world's rigid distance forms at their fixed cut and "
    "trace them against structures built once, instead of building every "
    "instance's cut every frame"};

tunables::Bool rt_static_build{
    "renderer.rt.static_build", true,
    "With static forms, build their structures once; false draws them at "
    "their fixed cut but builds them every frame, to compare against"};

tunables::Int rt_initial_clusters{"renderer.rt.initial_clusters", k_initial_rt_clusters, 1, 1 << 24,
                                  "The ray tracing chain's first capacity is at least this many "
                                  "clusters where the scene could want more, before the first "
                                  "frame has said what it builds, and exactly this many (under "
                                  "the budget) where it could want more than the budget: 16777216 "
                                  "starts such a scene at its budget, the rule before W51-6"};

tunables::Bool rt_caster_horizon{
    "renderer.rt.caster_horizon", false,
    "With traced shadows and a shadow distance, build no shadow caster "
    "farther from the eye than that distance"};

// The resident cluster structure cache (renderer.md, "The resident cluster structure cache"; R101).
tunables::Bool rt_cache{
    "renderer.rt.cache", true,
    "Build a rigid mesh's cluster structures once, into a cache every instance "
    "and frame references, instead of once per instance per frame (R101; on "
    "again since R106, which made a cache that references nothing cost nothing)"};
tunables::Int rt_cache_mib{
    "renderer.rt.cache_mib", 0, 0, 1 << 20,
    "Most device memory the resident cluster structure cache may take, in "
    "MiB; 0 follows the device (a sixty-fourth of its memory, 256 to 1,024 "
    "MiB); it takes what the scene's cached clusters need up to this, a full "
    "cache evicts the least recently drawn, and what a frame cannot place "
    "in it the frame builds itself"};
tunables::Int rt_cache_slots{"renderer.rt.cache_slots", 0, 0, 1 << 30,
                             "A ceiling on the cluster cache's slots beside its MiB, for "
                             "measurement and the eviction test; 0 is none"};
tunables::Int rt_cache_small_triangles{
    "renderer.rt.cache_small_triangles", 0, 0, 124,
    "The cluster cache's second, smaller slot class (R268): a served cluster of "
    "at most this many triangles (32, 48, 64 or 96) takes a slot the driver sizes "
    "for that most; 0 is one size, every slot the set's most (the rule before "
    "R268)"};
tunables::Int rt_reference_mib{"renderer.rt.reference_mib", k_default_rt_reference_mib, 1, 1 << 20,
                               "Most device memory the frame's references to the cluster cache "
                               "may take, in MiB; past it a frame drops whole instances"};

// R439 (rt_capacity.h, "The bottom-level set by what frames built"). Off: no flight has measured it.
tunables::Bool rt_blas_by_use{
    "renderer.rt.blas_by_use", false,
    "Size the per-instance bottom-level structures' set by what recent frames built instead of by "
    "the most a frame could (R439); a frame that wants more than it holds keeps whole instances, "
    "largest on screen first, until the growth lands"};
// 16,384: a guess at a count whose bytes no longer matter, for the flight to correct. A scene of
// fewer records than this is held whole and can never drop for want of a structure.
tunables::Int rt_blas_floor{"renderer.rt.blas_floor", 16384, 1, 1 << 24,
                            "With renderer.rt.blas_by_use, the least structures the bottom-level "
                            "set is made for, where a frame could want that many"};

u64 round_up(u64 value, u64 step) noexcept { return (value + step - 1) / step * step; }

}  // namespace

bool rt_blas_by_use_tunable() noexcept { return rt_blas_by_use.get(); }
u32 rt_blas_floor_tunable() noexcept { return static_cast<u32>(rt_blas_floor.get()); }

u32 rt_structure_count(u64 records, u32 capacity, u32 references, u32 asked) noexcept {
  const u64 worst = std::min<u64>(records, u64{capacity} + references);
  const u64 count = asked != 0 ? std::min<u64>(worst, asked) : worst;
  return static_cast<u32>(std::max<u64>(1, count));
}

u32 rt_budget_mib_tunable() noexcept { return static_cast<u32>(rt_budget_mib.get()); }
u32 rt_headroom_pct_tunable() noexcept { return static_cast<u32>(rt_headroom_pct.get()); }
f64 rt_shrink_seconds_tunable() noexcept { return rt_shrink_seconds.get(); }
f64 rt_peak_seconds_tunable() noexcept { return rt_peak_seconds.get(); }
u32 rt_floor_pct_tunable() noexcept { return static_cast<u32>(rt_floor_pct.get()); }
u32 rt_shrink_frames_tunable() noexcept { return static_cast<u32>(rt_shrink_frames.get()); }
u32 rt_peak_frames_tunable() noexcept { return static_cast<u32>(rt_peak_frames.get()); }
u32 rt_step_tunable() noexcept { return static_cast<u32>(rt_step.get()); }
bool rt_swap_resize_tunable() noexcept { return rt_swap_resize.get(); }
bool rt_swap_references_tunable() noexcept { return rt_swap_references.get(); }
bool rt_free_on_worker_tunable() noexcept { return rt_free_on_worker.get(); }
u32 rt_slope_frames_tunable() noexcept { return static_cast<u32>(rt_slope_frames.get()); }
f64 rt_first_seconds_tunable() noexcept { return rt_first_seconds.get(); }
u32 rt_chunk_clusters_tunable() noexcept { return static_cast<u32>(rt_chunk_knob.get()); }
bool rt_step_on_worker_tunable() noexcept { return rt_step_on_worker.get(); }

u32 rt_chunk_clusters(u32 capacity, u32 wanted, u32 max_chunks) noexcept {
  if (capacity == 0) return 1;
  if (wanted == 0 || wanted >= capacity) return capacity;
  if (max_chunks == 0) max_chunks = 1;
  if ((u64{capacity} + wanted - 1) / wanted <= max_chunks) return wanted;
  // Too many chunks of that size: the smallest multiple of 4,096 that cuts it into `max_chunks`.
  const u64 least = (u64{capacity} + max_chunks - 1) / max_chunks;
  const u64 chunk = round_up(least, 4096);
  return chunk >= capacity ? capacity : static_cast<u32>(chunk);
}

u32 rt_chunk_count(u32 capacity, u32 chunk) noexcept {
  if (capacity == 0 || chunk == 0) return 0;
  return static_cast<u32>((u64{capacity} + chunk - 1) / chunk);
}

u32 rt_chunk_size(u32 capacity, u32 chunk, u32 k) noexcept {
  if (chunk == 0) return 0;
  const u64 first = u64{k} * chunk;
  if (first >= capacity) return 0;
  const u64 rest = capacity - first;
  return static_cast<u32>(rest < chunk ? rest : chunk);
}

u32 rt_chunks_kept(u32 from_capacity, u32 from_chunk, u32 to_capacity, u32 to_chunk) noexcept {
  if (from_chunk == 0 || from_chunk != to_chunk) return 0;
  u32 kept = 0;
  const u32 count =
      std::min(rt_chunk_count(from_capacity, from_chunk), rt_chunk_count(to_capacity, to_chunk));
  while (kept < count && rt_chunk_size(from_capacity, from_chunk, kept) ==
                             rt_chunk_size(to_capacity, to_chunk, kept)) {
    ++kept;
  }
  return kept;
}
bool rt_static_forms_tunable() noexcept { return rt_static_forms.get(); }
bool rt_static_build_tunable() noexcept { return rt_static_build.get(); }
bool rt_caster_horizon_tunable() noexcept { return rt_caster_horizon.get(); }
u32 rt_initial_clusters_tunable() noexcept { return static_cast<u32>(rt_initial_clusters.get()); }
bool rt_cache_tunable() noexcept { return rt_cache.get(); }
u32 rt_cache_mib_tunable() noexcept { return static_cast<u32>(rt_cache_mib.get()); }
u32 rt_reference_mib_tunable() noexcept { return static_cast<u32>(rt_reference_mib.get()); }
u32 rt_cache_slots_tunable() noexcept { return static_cast<u32>(rt_cache_slots.get()); }

u32 rt_device_budget_mib(u64 device_local_bytes, u64 slot_bytes, u64 base_slot_bytes) noexcept {
  u64 share = device_local_bytes / k_rt_budget_device_share / (u64{1} << 20);
  // The micromaps' slot growth, before the floor and the ceiling (rt_capacity.h). The share is at
  // most 2^40 MiB and a slot a few kilobytes, so the product cannot overflow; past the ceiling it
  // is clamped below anyway.
  if (base_slot_bytes != 0 && slot_bytes > base_slot_bytes && share <= (u64{1} << 40))
    share = share * slot_bytes / base_slot_bytes;
  if (share < k_rt_budget_floor_mib) return k_rt_budget_floor_mib;
  if (share > k_rt_budget_ceiling_mib) return k_rt_budget_ceiling_mib;
  return static_cast<u32>(share);
}

const char* rt_budget_source_name(RtBudgetSource source) noexcept {
  switch (source) {
    case RtBudgetSource::Setting: return "setting";
    case RtBudgetSource::Tunable: return "tunable";
    case RtBudgetSource::Device: return "device";
    case RtBudgetSource::DeviceMicromaps: return "device-micromaps";
  }
  return "device";
}

RtBudget resolve_rt_budget(u32 setting_mib, u32 tunable_mib, u64 device_local_bytes, u64 slot_bytes,
                           u64 base_slot_bytes) noexcept {
  if (setting_mib != 0) return {setting_mib, RtBudgetSource::Setting};
  if (tunable_mib != 0) return {tunable_mib, RtBudgetSource::Tunable};
  const bool scaled = base_slot_bytes != 0 && slot_bytes > base_slot_bytes;
  return {rt_device_budget_mib(device_local_bytes, slot_bytes, base_slot_bytes),
          scaled ? RtBudgetSource::DeviceMicromaps : RtBudgetSource::Device};
}

u32 rt_device_cache_mib(u64 device_local_bytes) noexcept {
  const u64 share = device_local_bytes / k_rt_cache_device_share / (u64{1} << 20);
  if (share < k_rt_cache_floor_mib) return k_rt_cache_floor_mib;
  if (share > k_rt_cache_ceiling_mib) return k_rt_cache_ceiling_mib;
  return static_cast<u32>(share);
}

RtBudget resolve_rt_cache_mib(u32 tunable_mib, u64 device_local_bytes) noexcept {
  if (tunable_mib != 0) return {tunable_mib, RtBudgetSource::Tunable};
  return {rt_device_cache_mib(device_local_bytes), RtBudgetSource::Device};
}

u32 rt_cache_class_bin(u32 triangles) noexcept {
  for (u32 b = 0; b + 1 < k_rt_cache_class_bins; ++b) {
    if (triangles <= k_rt_cache_class_bounds[b]) return b;
  }
  return k_rt_cache_class_bins - 1;
}

u32 rt_cache_small_triangles_tunable() noexcept {
  return static_cast<u32>(rt_cache_small_triangles.get());
}

RtCacheClassPlan rt_cache_class_plan(u64 small_clusters, u64 large_clusters, u64 small_bytes,
                                     u64 large_bytes, u64 ceiling_bytes,
                                     u64 slot_ceiling) noexcept {
  RtCacheClassPlan plan;
  // A class asks both forms of its clusters and its own inactive slot 0. Clusters are under 2^32
  // and a slot a few kilobytes, so neither product below can overflow.
  const u64 small_need = small_clusters != 0 ? 2 * small_clusters + 1 : 0;
  const u64 large_need = large_clusters != 0 ? 2 * large_clusters + 1 : 0;
  const u64 need_slots = small_need + large_need;
  if (need_slots == 0) return plan;
  const u64 need_bytes = small_need * small_bytes + large_need * large_bytes;
  // One factor for both classes: the smaller of what the bytes and the slots allow.
  f64 factor = 1.0;
  if (need_bytes > ceiling_bytes) {
    factor = static_cast<f64>(ceiling_bytes) / static_cast<f64>(need_bytes);
  }
  if (need_slots > slot_ceiling) {
    factor = std::min(factor, static_cast<f64>(slot_ceiling) / static_cast<f64>(need_slots));
  }
  const auto cut = [factor](u64 need) -> u64 {
    if (need == 0) return 0;
    const u64 kept = static_cast<u64>(static_cast<f64>(need) * factor);
    return std::clamp<u64>(kept, 2, need);
  };
  u64 small = cut(small_need);
  u64 large = cut(large_need);
  // A product in doubles can land a unit over a ceiling: give back a slot of the larger class
  // until both ceilings hold, or both classes are at their floor of two.
  const auto over = [&]() {
    return small * small_bytes + large * large_bytes > ceiling_bytes ||
           small + large > slot_ceiling;
  };
  while (over() && (small > 2 || large > 2)) {
    if (large > 2 && (large >= small || small <= 2)) {
      --large;
    } else {
      --small;
    }
  }
  plan.small_slots = static_cast<u32>(std::min<u64>(small, 0x7fffffffu));
  plan.large_slots = static_cast<u32>(std::min<u64>(large, 0x7fffffffu));
  return plan;
}

u32 rt_drop_bound(u32 wanted, u32 capacity, u32 limit, u32 references_wanted,
                  u32 reference_capacity, u32 reference_limit) noexcept {
  u32 bound = 0;
  if (wanted > capacity) bound |= capacity >= limit ? k_rt_bound_budget : k_rt_bound_capacity;
  if (references_wanted > reference_capacity) {
    bound |= reference_capacity >= reference_limit ? k_rt_bound_reference_ceiling
                                                   : k_rt_bound_references;
  }
  return bound;
}

const char* rt_bound_name(u32 bound) noexcept {
  // The frame's own bound, then the references': a frame meets at most one of each. The same nine
  // again for a frame that also met the bottom-level set's count (R439).
  static constexpr const char* k_names[2][3][3] = {
      {{"none", "reference-ceiling", "references"},
       {"budget", "budget+reference-ceiling", "budget+references"},
       {"capacity", "capacity+reference-ceiling", "capacity+references"}},
      {{"structures", "reference-ceiling+structures", "references+structures"},
       {"budget+structures", "budget+reference-ceiling+structures", "budget+references+structures"},
       {"capacity+structures", "capacity+reference-ceiling+structures",
        "capacity+references+structures"}}};
  const u32 own = (bound & k_rt_bound_budget) != 0     ? 1u
                  : (bound & k_rt_bound_capacity) != 0 ? 2u
                                                       : 0u;
  const u32 refs = (bound & k_rt_bound_reference_ceiling) != 0 ? 1u
                   : (bound & k_rt_bound_references) != 0      ? 2u
                                                               : 0u;
  return k_names[(bound & k_rt_bound_structures) != 0 ? 1 : 0][own][refs];
}

const char* rt_bound_remedy(u32 bound) noexcept {
  if ((bound & k_rt_bound_budget) != 0) {
    return (bound & k_rt_bound_reference_ceiling) != 0
               ? "raise RenderSettings::rt_budget_mib and the renderer.rt.reference_mib tunable"
               : "raise RenderSettings::rt_budget_mib";
  }
  if ((bound & k_rt_bound_reference_ceiling) != 0)
    return "raise the renderer.rt.reference_mib tunable";
  return "none: a growth was in flight, and the frames after it hold what this one wanted";
}

u32 first_rt_capacity(u32 limit, u32 union_clusters, u64 estimate, u32 floor) noexcept {
  // Past the budget (W51-6): the floor, never the card's share (rt_capacity.h). A union the budget
  // holds whole is not past it.
  const bool past = estimate > limit && limit < union_clusters;
  u64 first = past || estimate < floor ? u64{floor} : estimate;
  if (first > union_clusters) first = union_clusters;
  if (first > limit) first = limit;
  return static_cast<u32>(first > 0 ? first : 1);
}

u32 first_rt_references(u32 limit, u32 union_clusters, u32 floor) noexcept {
  return first_rt_capacity(limit, union_clusters, floor, floor);
}

void RtCapacity::reset(const RtCapacityConfig& config, u32 capacity, f64 now) noexcept {
  config_ = config;
  if (config_.step == 0) config_.step = 1;
  if (!(config_.shrink_seconds >= 0.0)) config_.shrink_seconds = 0.0;
  if (!(config_.peak_seconds >= 0.0)) config_.peak_seconds = 0.0;
  if (config_.floor_pct > 100) config_.floor_pct = 100;
  if (!(config_.first_seconds >= 0.0)) config_.first_seconds = 0.0;
  capacity_ = capacity < config_.limit ? capacity : config_.limit;
  window_peak_ = 0;
  window_start_ = now;
  window_start_frame_ = 0;
  frames_ = 0;
  last_wanted_ = 0;
  provisional_ = config_.first_seconds > 0.0;
  unheld_ = 0;
  given_back_ = 0;
  give_fit_ = 0;
  held_first_ = 0;
  held_count_ = 0;
}

bool RtCapacity::remembered(f64 until, u64 until_frame, f64 now) const noexcept {
  return now - until <= config_.peak_seconds || frames_ - until_frame <= config_.peak_frames;
}

u32 RtCapacity::target(u32 wanted) const noexcept {
  const u64 with_headroom = u64{wanted} + u64{wanted} * config_.headroom_pct / 100;
  u64 capacity = round_up(with_headroom > 0 ? with_headroom : 1, config_.step);
  if (capacity > config_.limit) capacity = config_.limit;
  return static_cast<u32>(capacity);
}

u32 RtCapacity::peak(f64 now) const noexcept {
  u32 most = capacity_;
  // The bottom that has not expired is the largest that has not (`hold` keeps them falling).
  for (u32 i = 0; i < held_count_; ++i) {
    const Held& held = held_[(held_first_ + i) % k_held];
    if (remembered(held.until, held.until_frame, now)) {
      most = held.capacity > most ? held.capacity : most;
      break;
    }
  }
  return most;
}

u32 RtCapacity::floor(f64 now) const noexcept {
  const u64 share = u64{peak(now)} * config_.floor_pct / 100;
  if (share == 0) return 0;
  u64 least = round_up(share, config_.step);
  if (least > config_.limit) least = config_.limit;
  return static_cast<u32>(least);
}

u32 RtCapacity::grow_target(u32 wanted, f64 now) const noexcept {
  const u32 fit = target(wanted);
  const u32 most = peak(now);
  return fit > most ? fit : most;
}

u32 RtCapacity::ahead(u32 wanted) const noexcept {
  if (frames_ == 0 || wanted <= last_wanted_) return wanted;
  const u64 reach = u64{wanted} + u64{wanted - last_wanted_} * config_.slope_frames;
  // Never past the limit on a projection: the frame's own demand is what may pass it.
  if (reach <= config_.limit) return static_cast<u32>(reach);
  return wanted > config_.limit ? wanted : config_.limit;
}

u32 RtCapacity::observe(u32 wanted, f64 now) noexcept {
  // **While the demand rises, judge it where it will be** (R128): the demand reaches the policy two
  // frames late and a growth lands on the frame recorded next, so a demand that rises by r a frame
  // is about `slope_frames * r` past this one when the frames recorded meanwhile build. A turn into
  // the woods on the owner's v27 walk raised it by 38% of the capacity between two frames, which
  // the headroom (25%) could not hold: the frames before the growth landed dropped instances.
  const u32 seen = ahead(wanted);
  // A guess is judged by its frames: the first window's clock starts at the first of them, not at
  // the load before it (R81).
  if (provisional_ && frames_ == 0) window_start_ = now;
  last_wanted_ = wanted;
  ++frames_;
  window_peak_ = wanted > window_peak_ ? wanted : window_peak_;
  // Grow as soon as the demand has eaten half the headroom: the next frames are already in flight
  // and will want about as much again, and the demand is only known this late. To the peak of the
  // last minute when that is more, so a view that comes back regrows in one step and not in a
  // staircase behind a demand that grows faster than the headroom.
  const u64 trigger = u64{seen} + u64{seen} * config_.headroom_pct / 200;
  if (trigger > capacity_ && capacity_ < config_.limit) {
    window_peak_ = wanted;
    window_start_ = now;
    window_start_frame_ = frames_;
    provisional_ = false;  // the frames want more than the guess: it is a demand from here
    const u32 grown = grow_target(seen, now);
    return grown > capacity_ ? grown : capacity_;
  }
  // **A guess is not a demand** (R81; `RtCapacityConfig::first_seconds`): the first capacity of a
  // scene too large to hold whole is its estimate or the budget, and the ordinary window below
  // would hold it for `shrink_seconds` and then only halve it, a floor kept for a peak no frame
  // asked for. Its first window is `first_seconds` and the same frames; when even that window's
  // peak with its headroom is at most half the guess, the capacity goes to the fit, and `hold`
  // forgets the guess. A window that wanted more than half leaves an ordinary capacity.
  if (provisional_ && now - window_start_ >= config_.first_seconds &&
      frames_ - window_start_frame_ >= config_.shrink_frames) {
    provisional_ = false;
    const u32 fit = target(window_peak_);
    if (u64{fit} * 2 <= capacity_) {
      window_peak_ = wanted;
      window_start_ = now;
      window_start_frame_ = frames_;
      unheld_ = capacity_;
      given_back_ = capacity_;
      give_fit_ = fit;
    }
  }
  // The give-back stands until the caller has resized: a frame that could not start the step (one
  // was being taken) is asked again, with whatever the frames since have wanted.
  if (unheld_ != 0 && unheld_ == capacity_) {
    const u32 since = target(window_peak_);
    const u32 fit = since > give_fit_ ? since : give_fit_;
    if (fit < capacity_) return fit;
  }
  // Shrink only on a whole window — its seconds and its frames, so neither a load's fast frames nor
  // a handful of slow ones make one — and only when even its peak left more than half unused, so a
  // path that swings between two cuts settles on the larger rather than resizing on every swing;
  // and never below the floor, so a look away keeps half the chain it looked away from. The
  // window's peak includes this frame, and the headroom is kept above it, so the shrink never
  // takes away what this frame built.
  if (now - window_start_ >= config_.shrink_seconds &&
      frames_ - window_start_frame_ >= config_.shrink_frames) {
    u32 fit = target(window_peak_);
    window_peak_ = 0;
    window_start_ = now;
    window_start_frame_ = frames_;
    provisional_ = false;  // an ordinary window has judged it (a `shrink_seconds` under the first)
    if (u64{fit} * 2 <= capacity_) {
      const u32 least = floor(now);
      fit = fit > least ? fit : least;
      if (fit < capacity_) return fit;
    }
  }
  return capacity_;
}

u32 RtCapacity::grow_to(u32 wanted, f64 now) noexcept {
  window_peak_ = wanted;
  window_start_ = now;
  window_start_frame_ = frames_;
  provisional_ = false;  // a frame somebody waited for asked: a demand
  const u32 fit = grow_target(wanted, now);
  return fit > capacity_ ? fit : capacity_;
}

void RtCapacity::hold(u32 previous, f64 until) noexcept {
  // A guess given back was never a demand: a growth after it goes to what the frames want, not
  // back to the guess (R81).
  if (unheld_ != 0 && previous == unheld_) {
    unheld_ = 0;
    return;
  }
  unheld_ = 0;
  // A capacity no larger than one held after it can never be the peak again: drop it from the top.
  while (held_count_ > 0) {
    const Held& last = held_[(held_first_ + held_count_ - 1) % k_held];
    if (last.capacity > previous) break;
    --held_count_;
  }
  if (held_count_ == k_held) {
    held_first_ = (held_first_ + 1) % k_held;
    --held_count_;
  }
  held_[(held_first_ + held_count_) % k_held] = Held{previous, until, frames_};
  ++held_count_;
}

void RtCapacity::relimit(u32 limit, u32 capacity, f64 now) noexcept {
  config_.limit = limit;
  resized(capacity, now);
}

void RtCapacity::resized(u32 capacity, f64 now) noexcept {
  const u32 next = capacity < config_.limit ? capacity : config_.limit;
  // Before any frame has been observed every capacity is a guess (R81): a streamed world's chain is
  // made for its prefix and made again when the first tiles arrive, and remembering the prefix's as
  // a peak sent the streamed forest's first growth after the give-back to 56,466 clusters for a
  // demand of 10,119. With no `first_seconds` the rule before stands.
  const bool guess = frames_ == 0 && config_.first_seconds > 0.0;
  if (next != capacity_ && !guess) hold(capacity_, now);
  capacity_ = next;
}

u32 StepDeferral::step(u32 asked, u32 held, bool dropped, bool busy, u32 window,
                       Take& take) noexcept {
  take = Take::None;
  // Laid out past it by something else (a measured frame, a frame somebody waited for, an
  // arrival's first bound): what waited was asked of runs that are gone.
  if (pending_ != 0 && from_ != held) clear();
  // The newest answer stands; a frame that read back a drop always answers (`grow_to`), and its
  // answer replaces a waiting shrink.
  if (dropped || asked != held) {
    pending_ = asked;
    from_ = held;
  }
  if (pending_ == 0 || pending_ == held) {
    clear();
    return held;
  }
  if (dropped) {
    take = Take::Drop;
  } else if (busy) {
    take = Take::Busy;
  } else if (waited_ >= window) {
    take = waited_ > 0 ? Take::Late : Take::Unwaited;  // a window of 0: the rule before
  } else {
    ++waited_;
    return held;
  }
  const u32 next = pending_;
  clear();
  return next;
}

}  // namespace engine::renderer
