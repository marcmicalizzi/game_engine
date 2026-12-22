#pragma once

// How many cluster acceleration structures the frame's ray tracing chain holds room for
// (docs/subsystems/renderer.md, "The ray tracing chain's memory").
//
// **The structures are sized by the frame, not by the scene.** Until 2026-09-24 the chain was
// allocated for every (instance, cluster) pair of the scene in every view — `views * pairs`
// clusters, each reserved at the driver's worst case of 6,144 bytes — because any pair *could* be
// in some frame's cut. The desert overlook with the owner's landmarks as a three-monitor surround
// is 2.63 million such clusters, 16.2 GB of cluster structures and 20.6 GB of device memory in
// all, for a path whose frames build at most 43,291. What a frame builds is its cut plus its
// shadow casters, which the cull pass counts and the records pass totals on the device; this is
// the policy that keeps the allocation a step above that number instead.
//
// **Grow ahead, shrink late, never every frame.** The demand is known one to `frames_in_flight`
// frames late (the renderer never reads a buffer back inside a frame), so the capacity keeps
// `headroom` above it: it grows as soon as a frame's demand eats into half of that headroom, and it
// shrinks only when a whole window — `shrink_seconds` of wall time and `shrink_frames` frames, both
// — has peaked below half of what it holds. Between those events nothing is allocated: a resize is
// a new set of buffers, which is a hitch, so it happens on a trend and not on a frame. Along the
// desert path the demand moves by at most 1.7% a frame
// (docs/experiments/flythrough-desert-overlook.md), so a 25% headroom is many frames of warning.
//
// **A view that comes back regrows once, and a glance frees nothing** (roadmap R116, 2026-11-02;
// docs/experiments/rt-capacity-2026-11-02.md). The policy remembers the largest capacity it held in
// the last `peak_seconds` (a minute) or `peak_frames` frames, whichever is longer. A growth goes to
// the larger of the demand plus the headroom and that peak, so the first growth after a shrink goes
// straight back to what the chain held, and a shrink goes to the larger of the window's peak plus
// the headroom and `floor_pct` of that peak (a half), so a shrink after a forest is to half the
// forest's chain, and the chain halves at most once a minute while the frames keep wanting little.
// Until then the window was 240 frames and the growth the demand plus the headroom: on the owner's
// v25 walk the load's fast frames were a whole window three seconds after the start (336,348 →
// 40,960), a look at the sea another (→ 12,288), and each way back grew in runs of five to eight
// resizes a second behind a demand that grew faster than the headroom, 48 resizes of 30–153 ms
// while 754 frames built less than they wanted. Wall time alone is not enough either way: a replay
// of that walk whose ground took a second a frame made a ten-second window of 14 frames and forgot
// a minute's peak within 90, so a window needs its frames too (the old 240), and a peak is kept for
// its frames too (3,600, a minute at 60 a second).
//
// **The budget is a ceiling, and what happens above it is stated.** `limit` is the most the
// capacity may reach (`RenderSettings::rt_budget_mib`, the `renderer.rt.budget_mib` tunable, or by
// default a sixteenth of the device's memory — `resolve_rt_budget` — turned into clusters by what
// the driver says one costs). A frame that wants more than the
// capacity holds — past the budget, or in the frames before a growth lands — keeps what fits and
// drops the rest **whole instances at a time, every instance's drawn clusters before any shadow
// caster** (gfx::ClusterRecordParams): an instance that lost its drawn clusters casts no shadow
// and, under the ray path, is missing from the traced picture; one that lost only its casters
// loses the shadows of the surfaces facing away from the camera. `Stats::rt_*` counts every such
// frame and the renderer says so once.
//
// This class is the arithmetic only — no device, no buffers — so the hysteresis can be tested on
// the CPU. `SceneRenderer` feeds it each completed frame's demand and resizes the `GpuScene` when
// it answers with a different capacity.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <span>

namespace engine::renderer {

struct RtCapacityConfig {
  u32 limit = 0;              // the most the capacity may be, in clusters: the budget
  u32 step = 4096;            // capacities are multiples of this (and at least one step)
  u32 headroom_pct = 25;      // kept above the demand
  f64 shrink_seconds = 10.0;  // a shrink is judged by a window of this much wall time
  f64 peak_seconds = 60.0;    // how long a capacity held is remembered: the regrowth and the floor
  u32 floor_pct = 50;         // a shrink keeps at least this share of the peak
  u32 shrink_frames = 240;    // a window also holds at least this many frames
  u32 peak_frames = 3600;     // a capacity is also remembered for at least this many frames
  // **A growth while the demand rises reaches ahead of it** (R128, 2026-11-04): by the demand's
  // rise since the last observed frame times this many frames — the read-back's two and the frames
  // in flight, the frames recorded before the new capacity is the one a frame builds into. 0 — the
  // default here, so the arithmetic of a config built by hand is the rule before — grows to the
  // demand alone; the renderer sets `renderer.rt.slope_frames`, 4.
  u32 slope_frames = 0;
  // **A first capacity that was a guess is given back once the frames have answered** (R81,
  // 2026-11-17; renderer.md, "A guess is not a demand"). A scene too large to hold whole starts at
  // its estimate or the budget (`first_rt_capacity`), which no frame asked for: the village's walk
  // at 3840x2160 held the budget's 330,125 clusters (2.1 GB on the RTX 5090) for frames that built
  // at most 6,457. When this is above zero the capacity `reset` starts at is **provisional**: after
  // this many seconds from the first observed frame and `shrink_frames` frames, if the window's
  // peak with its headroom is at most half of it, the capacity goes to that fit at once — no floor,
  // and the guess is not remembered as a peak, since nothing wanted it. A window whose frames
  // wanted more than half, a growth, or `grow_to` makes the capacity an ordinary one. 0 — the
  // default here — is the rule before: the first capacity is held like any other.
  f64 first_seconds = 0.0;
};

// The `renderer.rt.*` tunables, read once: the budget in MiB, the headroom, the shrink window, the
// peak's memory, the floor and the step. `RenderSettings::rt_budget_mib` overrides the budget when
// it is not zero, and the budget tunable overrides the device's rule (below) when it is not zero;
// 0, its default, follows the device.
u32 rt_budget_mib_tunable() noexcept;
u32 rt_headroom_pct_tunable() noexcept;
f64 rt_shrink_seconds_tunable() noexcept;
f64 rt_peak_seconds_tunable() noexcept;
u32 rt_floor_pct_tunable() noexcept;
u32 rt_shrink_frames_tunable() noexcept;
u32 rt_peak_frames_tunable() noexcept;
u32 rt_step_tunable() noexcept;
// `renderer.rt.swap_resize` (true): a resize makes the new buffers while the frames in flight read
// the old ones and frees those when they complete, instead of waiting for the device (R116;
// `GpuScene::resize_ray_tracing`'s `retired`). Read at each resize; false is the comparison.
bool rt_swap_resize_tunable() noexcept;
// `renderer.rt.swap_references` (true): a step of the cluster cache's references swaps too, each
// frame slot reading its own copy of the cache's table (R130; `GpuScene::resize_ray_tracing`).
// False waits for the device on such a step, as before: the comparison.
bool rt_swap_references_tunable() noexcept;
// `renderer.rt.free_on_worker` (true): the buffers a swapped resize retires are freed on a worker
// once the frames that could read them have completed, not on the frame's thread when their slot
// comes round (R128; renderer.md, "A resize is swapped in, not waited for"). Freeing a 1.6-2 GB
// CLAS set there was 30-70 ms of `begin_frame` two frames after every large growth on the replay.
// A step waits for a free still running before it allocates (the two contend in the driver), so a
// burst of steps gets the free back as that wait. False is the frame's thread
// (`gfx::FrameContext::defer_destroy`), the comparison.
bool rt_free_on_worker_tunable() noexcept;
// `renderer.rt.slope_frames` (4): `RtCapacityConfig::slope_frames`.
u32 rt_slope_frames_tunable() noexcept;
// `renderer.rt.first_seconds` (10): `RtCapacityConfig::first_seconds` for a chain whose first
// capacity is less than its union — a guess, where the whole union is a guarantee (R81). 0 is the
// rule before, the comparison. Read when the renderer is created.
f64 rt_first_seconds_tunable() noexcept;
// `renderer.rt.chunk_clusters` (65,536): the frame's cluster structures stand in chunks of this
// many, each a buffer and a build of its own, so a step makes the chunks the new capacity lacks and
// gives up the ones it no longer holds, and never the whole set again (R152; renderer.md, "The
// frame's set stands in chunks"). 0 is one buffer for the whole capacity, the rule before: the
// comparison. Read at each step.
u32 rt_chunk_clusters_tunable() noexcept;
// `renderer.rt.step_on_worker` (true): a step the capacity policy asks for is made on the worker
// that frees the retired buffers and taken by the frame's thread when it is ready, so the frame
// pays for no allocation; a frame whose demand has already passed what the chain holds waits for
// it (R152). False makes it on the frame's thread, as before: the comparison. Read every frame.
bool rt_step_on_worker_tunable() noexcept;

// **The chunks of a capacity** (R152; renderer.md, "The frame's set stands in chunks"): whole
// chunks of `chunk` clusters and then the rest. `rt_chunk_clusters` is the chunk a capacity is cut
// by: `wanted` (0: the whole capacity, one chunk), raised so that no capacity has more than
// `max_chunks` (to the next multiple of 4,096 that holds it). `rt_chunks_kept` is how many leading
// chunks two capacities cut alike share — the chunks a step from one to the other keeps as they
// are. Arithmetic only, so the layout is tested on the CPU.
u32 rt_chunk_clusters(u32 capacity, u32 wanted, u32 max_chunks) noexcept;
u32 rt_chunk_count(u32 capacity, u32 chunk) noexcept;
u32 rt_chunk_size(u32 capacity, u32 chunk, u32 k) noexcept;
u32 rt_chunks_kept(u32 from_capacity, u32 from_chunk, u32 to_capacity, u32 to_chunk) noexcept;
// `renderer.rt.static_forms` (true): rigid distance forms keep structures built once
// (`RenderSettings::rt_static_forms`; renderer.md, "Static structures for rigid forms").
bool rt_static_forms_tunable() noexcept;
// `renderer.rt.static_build` (true): with static forms, build their structures once. False keeps
// the forms' fixed cut and builds it every frame — the comparison the tests and the measurement
// make.
bool rt_static_build_tunable() noexcept;
// `renderer.rt.caster_horizon` (false): `RenderSettings::rt_caster_horizon` from the command line.
bool rt_caster_horizon_tunable() noexcept;
// **The default budget follows the device** (renderer.md, "The budget follows the device"; roadmap
// R107, 2026-10-27). Until then it was 1,024 MiB on every card, chosen on the desert overlook,
// whose chain peaks at 134 MB; the forest proof of concept's expanded forest at 11520×2160 wants
// 243,604 structures a frame — 1.46 GiB at the RTX 5090's 6,426 bytes a cluster, 1.84 GiB at the
// capacity the policy grows to for it (25% headroom, rounded to its step) — and dropped instances
// on every frame at 1 GiB. The rule is a sixteenth
// of the device-local heaps (the heaps' size, which `gfx::MemoryBudget::device_local_bytes` knows
// with or without VK_EXT_memory_budget and which does not move with what other processes hold, so
// the same card gives the same capacity every run), never under `k_rt_budget_floor_mib` and never
// over `k_rt_budget_ceiling_mib`: 2,025 MiB on the 32 GB RTX 5090, 1,536 on 24 GB, 1,024 on 16 GB
// (the old default), 768 on 12 GB, 512 on 8 GB and on anything smaller. The budget is a ceiling,
// not an allocation: a frame that wants less allocates less (`RtCapacity`), so a bigger ceiling
// costs only the scenes that use it — but a scene past it holds it from the first frame
// (`first_rt_capacity`), which is why the share is a sixteenth and not more.
inline constexpr u32 k_rt_budget_device_share = 16;   // the budget is 1/16 of device-local memory
inline constexpr u32 k_rt_budget_floor_mib = 512;     // a 6 or 8 GB card
inline constexpr u32 k_rt_budget_ceiling_mib = 4096;  // a 64 GB card and up
// The rule alone: `device_local_bytes / k_rt_budget_device_share` in MiB, clamped to the floor and
// the ceiling. A device that reports no device-local memory gets the floor.
//
// **The budget follows the micromaps** (renderer.md, "The budget follows the device"; R120, batch
// 53): a scene whose structures allow opacity micromaps pays more for every cluster slot (the
// driver's worst case on the RTX 5090 is 8,832 bytes instead of 6,144), so a sixteenth of the
// device would hold a third fewer clusters with them than without, and the v25 walk's 250,964
// would not fit. The share is multiplied by `slot_bytes / base_slot_bytes` — what a cluster of
// capacity costs with the micromap build flag over what it costs without, both measured by the
// scene's driver probes — before the floor and the ceiling, so the chain holds the same number of
// clusters either way. A zero, or a slot no dearer than its base, leaves the share alone.
u32 rt_device_budget_mib(u64 device_local_bytes, u64 slot_bytes = 0,
                         u64 base_slot_bytes = 0) noexcept;

// Where a scene's budget came from, which the summaries and the host's budget report say.
// `DeviceMicromaps` is the device's rule scaled by the micromaps' slot growth ("device-micromaps").
enum class RtBudgetSource : u8 { Setting, Tunable, Device, DeviceMicromaps };
const char* rt_budget_source_name(RtBudgetSource source) noexcept;
struct RtBudget {
  u32 mib = 0;
  RtBudgetSource source = RtBudgetSource::Device;
};
// `RenderSettings::rt_budget_mib` when it is not zero, else the `renderer.rt.budget_mib` tunable
// when that is not zero, else the device's rule. Arithmetic only, so the precedence is tested on
// the CPU. Only the device's rule takes the micromaps' ratio (`slot_bytes` over `base_slot_bytes`):
// a budget somebody named is exactly what they named.
RtBudget resolve_rt_budget(u32 setting_mib, u32 tunable_mib, u64 device_local_bytes,
                           u64 slot_bytes = 0, u64 base_slot_bytes = 0) noexcept;
// The first capacity of a scene too large to hold whole within the budget, before any frame has
// said what it builds: 65,536 clusters is 400 MB on the RTX 5090, above every first frame the
// desert overlook's path draws at any resolution. A scene whose every pair in every view fits in
// less is allocated for all of them, exactly as before, and so never drops anything.
inline constexpr u32 k_initial_rt_clusters = 65536;
// `renderer.rt.initial_clusters` (`k_initial_rt_clusters`): the first capacity's floor.
u32 rt_initial_clusters_tunable() noexcept;
// **The resident cluster structure cache** (renderer.md, "The resident cluster structure cache";
// R101): `renderer.rt.cache` (true; off from 2026-10-27 until R106 made a cache that references
// nothing cost nothing) builds a rigid mesh's cluster structures once and references them;
// `renderer.rt.cache_mib` is the most its slots may take, which a scene needing less does not
// reach — 0, the default since R114, the device's (`rt_device_cache_mib`); `renderer.rt.
// reference_mib` (256) the ceiling of the frame's references to it, the cache's counterpart of the
// budget.
bool rt_cache_tunable() noexcept;
u32 rt_cache_mib_tunable() noexcept;
u32 rt_reference_mib_tunable() noexcept;
// `renderer.rt.cache_slots` (0, none): a ceiling in slots beside the MiB, slot 0 included, for a
// measurement or a test that wants a cache of a known size.
u32 rt_cache_slots_tunable() noexcept;
inline constexpr u32 k_default_rt_reference_mib = 256;
// **The cache's ceiling follows the device** (renderer.md, "The resident cluster structure cache";
// roadmap R114, 2026-11-01). It was 256 MiB on every card — 43,690 slots at the RTX 5090's 6,144
// bytes — and the forest proof of concept's v24 walk references 53,000 to 55,000 cached clusters a
// frame, so every frame of it overflowed. The rule is a sixty-fourth of the device-local heaps (as
// the chain's budget reads them, `rt_device_budget_mib`), never under `k_rt_cache_floor_mib` and
// never over `k_rt_cache_ceiling_mib`: 506 MiB on the 32 GB RTX 5090 (86,357 slots), 384 on 24 GB,
// 256 — the old ceiling — on 16 GB and below. It sits beside the chain's sixteenth, so the two take
// at most five sixty-fourths of the card, and a scene with more cached clusters than that holds —
// v24's 1.39 million, twice over for the caster forms — allocates the whole of it at create; the
// smallest power-of-two share that holds v24's wanted set with room on the card it runs on. Past
// it a frame builds what the cache cannot place itself, so the picture never depends on it.
inline constexpr u32 k_rt_cache_device_share = 64;   // 1/64 of device-local memory
inline constexpr u32 k_rt_cache_floor_mib = 256;     // the ceiling before R114: 16 GB and below
inline constexpr u32 k_rt_cache_ceiling_mib = 1024;  // a 64 GB card and up
u32 rt_device_cache_mib(u64 device_local_bytes) noexcept;
// The `renderer.rt.cache_mib` tunable when it is not zero, else the device's rule, and which.
RtBudget resolve_rt_cache_mib(u32 tunable_mib, u64 device_local_bytes) noexcept;

// **The cache's slots by the triangles a cluster holds** (renderer.md, "The cache's slots by
// size"; docs/experiments/cluster-cache-slots.md; roadmap R268). Every slot is the driver's most
// for a cluster of the set's limits (124 triangles: 6,144 bytes, 8,832 with micromaps, on the RTX
// 5090), and T129 measured that most as linear in the triangles a set allows (2,560 bytes with
// micromaps at 32). The load counts the served clusters by these bins and asks the driver for a
// slot of each bound, so the slots a MiB a class would buy are known from the log before any form
// is chosen. A bin is the smallest bound at or over the cluster's triangles; the last is "more".
inline constexpr u32 k_rt_cache_class_bins = 5;
inline constexpr u32 k_rt_cache_class_bounds[k_rt_cache_class_bins - 1] = {32, 48, 64, 96};
u32 rt_cache_class_bin(u32 triangles) noexcept;
// `renderer.rt.cache_small_triangles` (0): with a bound of `k_rt_cache_class_bounds` under the
// set's most, a served cluster of at most that many triangles takes a slot of a second, smaller
// class, sized by the driver for a set of that most; 0 is one size, every slot the set's most.
u32 rt_cache_small_triangles_tunable() noexcept;
// **How a ceiling is shared between the two classes.** Each class asks the drawn and the caster
// forms of its clusters and its own inactive slot 0 (`2 * clusters + 1`); where both fit under the
// ceiling's bytes and `slot_ceiling` (slot 0s included), each gets what it asks, as one class does
// today; past either, both are cut by one factor, so each keeps its share of the scene's need, and
// never under 2 (its slot 0 and one more) where it has a cluster. A class with no cluster gets no
// slot. The bytes of the result never pass `ceiling_bytes` unless two slots of each class do.
struct RtCacheClassPlan {
  u32 small_slots = 0;  // slot 0 included; 0 for no small class
  u32 large_slots = 0;  // slot 0 included; 0 for no large class
};
RtCacheClassPlan rt_cache_class_plan(u64 small_clusters, u64 large_clusters, u64 small_bytes,
                                     u64 large_bytes, u64 ceiling_bytes, u64 slot_ceiling) noexcept;

// **The first capacity, from what the scene knows** (renderer.md, "The ray tracing chain's
// memory"). Before any frame has said what it builds, the chain is sized for `estimate` — every
// pair a frame could build, which is the scene's pairs less the static forms' (they are built once,
// not per frame), in every view — clamped to the budget (`limit`) and to the union, and never under
// `floor` where the union is larger: so a scene whose every pair fits in the budget is allocated
// for all of them and can never drop anything. Until 2026-10-25 it was the union or 65,536
// clusters, whichever was less, and a streamed forest's first frames dropped instances while the
// capacity grew towards what they wanted. Arithmetic only, so the rule is tested on the CPU.
// **A scene past the budget starts at `floor`, not at the budget** (W51-6, 2026-11-19; renderer.md,
// "A guess past the budget is not made at it"): the budget is a share of the card and says nothing
// of the scene, so starting there was a guess of the card's size — the forest's staging held the
// budget's 337,597 clusters, 3.7 GiB of chunks, bottom-level set and scratch, from `create` through
// its first ten seconds of frames for a first frame that built 6,306: the load's peak. It
// starts at what the budget would have started a scene inside it at, and grows by what its frames
// ask (a step made on the worker; a frame already short for it waits for the allocation); a frame
// in flight before the first read-back that wants more keeps whole instances and counts what it
// dropped, and a frame somebody waits for is drawn complete as ever. `floor` 2^24 is the rule
// before, the comparison.
u32 first_rt_capacity(u32 limit, u32 union_clusters, u64 estimate, u32 floor) noexcept;
// **The references' first capacity is the floor** (W51-6): `floor` clamped to the union and to
// their limit, whatever their estimate. The estimate is every cached pair in every view, and a
// reference costs mostly its share of the bottom-level set (334 bytes on the RTX 5090 with
// micromaps): on the staging the world's arrival took them from the floor to the estimate — a
// waited resize that made the whole chain again, chunks and all, and a bottom-level set of 650 MiB
// where the floor's is 279 — for frames that referenced 50,016, given back ten seconds later. A
// union under the floor is held whole, as before, so every scene the tests draw is unchanged.
u32 first_rt_references(u32 limit, u32 union_clusters, u32 floor) noexcept;

// **The bottom-level set by what frames built** (R439; renderer.md, the section of that name). The
// per-instance bottom-level structures are built into one set made for a count, and the driver
// reserves its most for each. The count a set can never overflow is one a record, or one a
// reference where those are fewer: `min(slots * halves, capacity + references)`, `halves` 2 with
// the casters' own records. A frame builds the instances it draws, which is less.
// `renderer.rt.blas_by_use` (false) sizes the set by the frames instead, with an `RtCapacity` of
// its own counted in structures, never above that worst case and never under
// `renderer.rt.blas_floor` (16,384) where the worst case is more: a scene whose worst case is within
// the floor is held whole, so it can never want more than it holds. `asked` 0 is the worst case,
// the rule before. Arithmetic only, so it is tested on the CPU. Both tunables are read when a
// renderer is created; the scene reads the switch when it lays the chain out, for its keep tables.
bool rt_blas_by_use_tunable() noexcept;
u32 rt_blas_floor_tunable() noexcept;
u32 rt_structure_count(u64 records, u32 capacity, u32 references, u32 asked) noexcept;

// **Which bound bound** (renderer.md, "The warning names its bound"; R143). A frame that built less
// than it wanted met one of four, and until R143 the warning named none of them and printed the
// capacity the scene held when the frame was *read back*, two frames after it was recorded — the
// owner's v38 walk logged `wanted=86971 built=86016 capacity=338072`, a frame built against 86,016
// while the growth to 338,072 was in flight, and nobody could say which number had bound. The four,
// each a count of **cluster structures** (one per visible cluster of an instance, never instances
// or bytes): the frame's own structures against its capacity when that capacity is the budget's
// (`k_rt_bound_budget`: the ceiling `rt_budget_mib` gives, the remedy is a larger budget or a
// smaller demand) or still under it (`k_rt_bound_capacity`: a growth had not landed, and no budget
// would have helped); and the references to the resident cache against theirs, at
// `renderer.rt.reference_mib`'s ceiling (`k_rt_bound_reference_ceiling`) or under it
// (`k_rt_bound_references`). `capacity` and `reference_capacity` are the ones the frame was
// recorded against. Arithmetic only, so it is tested on the CPU.
inline constexpr u32 k_rt_bound_budget = 1;
inline constexpr u32 k_rt_bound_capacity = 2;
inline constexpr u32 k_rt_bound_reference_ceiling = 4;
inline constexpr u32 k_rt_bound_references = 8;
// A fifth, counted in **bottom-level structures** and met only by a set sized by its frames (R439):
// the instances wanted more of them than the set was made for, a growth that had not landed.
inline constexpr u32 k_rt_bound_structures = 16;
u32 rt_drop_bound(u32 wanted, u32 capacity, u32 limit, u32 references_wanted,
                  u32 reference_capacity, u32 reference_limit) noexcept;
// "budget", "capacity", "reference-ceiling", "references", "structures", joined by '+' in that
// order when several met; "none".
const char* rt_bound_name(u32 bound) noexcept;
// What to do about it, for the warning: the setting or tunable to raise, or that nothing needs to
// be (a growth in flight).
const char* rt_bound_remedy(u32 bound) noexcept;

// Every time is wall time in seconds on one monotonic clock (the renderer's `time::monotonic_ns`),
// so a test drives the policy with made-up times.
class RtCapacity {
 public:
  // Starts at `capacity` (clamped to the limit) at time `now`, with an empty shrink window; the
  // capacity it starts at is held from `now`, like any other.
  void reset(const RtCapacityConfig& config, u32 capacity, f64 now) noexcept;
  // Whether the capacity held before any frame was observed is a guess (R81): the renderer says
  // false for a chain that holds its whole union, which is a guarantee that no frame can want more
  // and is kept by the ordinary window. Ignored once a frame has been observed, and without
  // `first_seconds`.
  void first_is_guess(bool guess) noexcept {
    if (frames_ == 0) provisional_ = guess && config_.first_seconds > 0.0;
  }
  // What a frame could build has grown since the guess's window began — a world still arriving —
  // so the window starts again from `now`, keeping its peak: the guess is judged by frames that
  // have seen the scene it was made for. Nothing once the guess has been judged.
  void scene_grew(f64 now) noexcept {
    if (!provisional_) return;
    window_start_ = now;
    window_start_frame_ = frames_;
  }
  // One completed frame wanted `wanted` structures, read at `now`. Returns the capacity the set
  // should have from now on, which is `capacity()` unless this frame crossed a threshold; the
  // caller resizes when the two differ and then calls `resized`. While the demand rises the
  // threshold and the growth are judged by `ahead(wanted)`, not by `wanted`.
  u32 observe(u32 wanted, f64 now) noexcept;
  // The demand `slope_frames` frames on at the rise from the last observed frame to `wanted`
  // (`wanted` itself when it did not rise), at most the limit.
  u32 ahead(u32 wanted) const noexcept;
  // The capacity that holds `wanted` with the headroom, rounded up to the step and clamped to the
  // limit.
  u32 target(u32 wanted) const noexcept;
  // What a growth for `wanted` goes to: `target(wanted)` or `peak(now)`, whichever is larger.
  u32 grow_target(u32 wanted, f64 now) const noexcept;
  // The largest capacity held at any time in the last `peak_seconds` before `now` or in the last
  // `peak_frames` observed frames, whichever reaches further back, the current one included.
  u32 peak(f64 now) const noexcept;
  // The least a shrink at `now` may leave: `floor_pct` of `peak(now)`, rounded up to the step.
  u32 floor(f64 now) const noexcept;
  // What a caller that must not drop anything this frame (a frame somebody waits for) grows to:
  // `grow_target(wanted, now)`, with the shrink window restarted from `wanted`, so the growth is
  // not undone by a window that never saw the frame that asked for it.
  u32 grow_to(u32 wanted, f64 now) noexcept;
  void resized(u32 capacity, f64 now) noexcept;
  // A new limit (the scene's union grew with its stride) and the capacity the scene holds after it,
  // keeping the shrink window and the capacities held: a relayout is not a new scene.
  void relimit(u32 limit, u32 capacity, f64 now) noexcept;

  u32 capacity() const noexcept { return capacity_; }
  // True until the first capacity has been judged (`RtCapacityConfig::first_seconds`).
  bool provisional() const noexcept { return provisional_; }
  // The guess `observe` gave back, in clusters; 0 while none was (the log's line).
  u32 guess_given_back() const noexcept { return given_back_; }
  u32 limit() const noexcept { return config_.limit; }
  const RtCapacityConfig& config() const noexcept { return config_; }

  // The capacities held before the current one, newest last, each with the time it stopped being
  // held. Only those that can still be the peak are kept — each larger than every one after it —
  // so the bottom is the largest; a run of more than `k_held` falling capacities inside one
  // `peak_seconds` forgets the oldest, which is also the first to expire.
  static constexpr u32 k_held = 32;

 private:
  void hold(u32 previous, f64 until) noexcept;
  bool remembered(f64 until, u64 until_frame, f64 now) const noexcept;
  struct Held {
    u32 capacity = 0;
    f64 until = 0.0;
    u64 until_frame = 0;
  };
  RtCapacityConfig config_;
  u32 capacity_ = 0;
  u32 window_peak_ = 0;
  f64 window_start_ = 0.0;
  u64 window_start_frame_ = 0;
  u64 frames_ = 0;            // frames observed
  u32 last_wanted_ = 0;       // the last observed frame's demand, for its rise
  bool provisional_ = false;  // the capacity is the first guess, not yet judged
  u32 unheld_ = 0;            // a guess given back: `hold` does not remember it
  u32 given_back_ = 0;
  u32 give_fit_ = 0;  // what the give-back goes to, until the caller has resized
  Held held_[k_held] = {};
  u32 held_first_ = 0;
  u32 held_count_ = 0;
};

// **A step that is headroom waits for a frame that allocates anyway** (F45, 2026-12-11; renderer.md
// "The frame loop allocates nothing"). The visible list's runs are laid out again by their policy
// (`RtCapacity`, above) on the frame's thread, three device buffers, and a growth the policy asks
// for when no run dropped is headroom, not need: nothing is missing from the picture yet. Such a
// step may wait, for at most `window` frames, for a frame that is **busy** — one that has already
// allocated or made a buffer on the frame's thread, or that writes the scene's tables (a hand-over
// arrived) — so that it lands where the frame loop's count already moves, and is taken at the
// window's end otherwise. A frame that read back a drop takes its step at once, as before. The
// newest answer stands: a later step replaces a waiting one, a later frame that asks for nothing
// keeps it (a shrink is asked once, at its window's end), and a step the runs were laid out past
// by something else (a measured frame, a frame somebody waited for, an arrival) is forgotten.
// Arithmetic only, so it is tested on the CPU; the renderer derives the window from the runs'
// policy (`window_for`, below), and a window of 0 is the rule before.
class StepDeferral {
 public:
  // **The window: the frames the policy's own projection still covers** (F45's decisions). A growth
  // is asked in the `begin_frame` of frame R + `frames_late` reading frame R, because the demand
  // projected `slope_frames` past R (`RtCapacity::ahead`) passed four fifths of the runs; frame
  // R - 1's look did not ask, so on a steady rise every frame up to R - 1 + `slope_frames` is under
  // four fifths. A wait of W keeps frames R + `frames_late` to R + `frames_late` + W - 1 at the old
  // runs, so the largest W with every waiting frame inside that bound is `slope_frames` less
  // `frames_late`: 2 at the renderer's 4 and two frames in flight. A wait past it would leave
  // frames a steady rise overfills, and a frame drawn in flight that overfills loses pairs from its
  // picture; 0 (no projection, or a read-back as late as it reaches) is the rule before.
  static constexpr u32 window_for(u32 slope_frames, u32 frames_late) noexcept {
    return slope_frames > frames_late ? slope_frames - frames_late : 0;
  }
  // Why `step` answered what it did.
  enum class Take : u8 {
    None,      // nothing to lay out, or the step waits (`waiting()`)
    Drop,      // the frame read back a drop: at once
    Busy,      // the frame was already allocating or arriving
    Late,      // the window ran out
    Unwaited,  // a window of 0: at once, the rule before
  };
  // One frame: the policy answered `asked` (`held` when it asks for nothing), the scene holds
  // `held`. Returns the capacity to lay the runs out at — `held` when nothing is to be done this
  // frame — and why in `take`.
  u32 step(u32 asked, u32 held, bool dropped, bool busy, u32 window, Take& take) noexcept;
  // The runs were laid out (by this step or anything else): nothing waits.
  void clear() noexcept {
    pending_ = 0;
    from_ = 0;
    waited_ = 0;
  }
  bool waiting() const noexcept { return pending_ != 0; }
  u32 pending() const noexcept { return pending_; }
  u32 waited() const noexcept { return waited_; }  // frames the waiting step has waited

 private:
  u32 pending_ = 0;  // the capacity a waiting step goes to; 0, none
  u32 from_ = 0;     // the capacity the scene held when it was asked
  u32 waited_ = 0;
};

// **Where block `block` of the cross-fade's table starts** (renderer.md, "The cross-fade"; R438):
// blocks 0 to `views` - 1 are the views', `views` the shadow cascades', each `stride` entries of 8
// bytes from `base`; 0 for a scene with no table.
//
// **With the ray tracing chain every view's block is the first.** A ray of one view meets what any
// view's cull put in the frame's structures, and with a table a view it read a word its own view
// never wrote. One table is right because the frame has one cut for every view (renderer.md, "One
// cut for every view"): the splits come from the one eye, scale and threshold, so two views that
// list a pair write the same word, and the word is there whichever view listed it. Without the
// chain a view may take a coarser cut, nothing but its own rasterizer reads its words, and each
// view keeps its own. The cascades keep theirs either way: their level of detail can be scaled.
constexpr u64 fade_table_address(u64 base, u32 stride, u32 views, bool chain, u32 block) noexcept {
  if (base == 0) return 0;
  return base + u64{chain && block < views ? 0u : block} * stride * 8u;
}

}  // namespace engine::renderer
