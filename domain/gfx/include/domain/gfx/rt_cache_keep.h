#pragma once

// **What a frame short of both its cluster structure cache and its own set keeps**
// (docs/subsystems/gfx.md, "The keep rule past the cache"; roadmap R190): the CPU mirror of the
// rule the keyed cache passes run (`clas_records_cache_keyed.slang`), as rt_keep.h is the capacity
// rule's.
//
// The frame's cached instances reference *structures* (a cluster in one form, one key of the
// cache), many instances one structure. The cache's slots hold some, resident or built into a slot
// this frame, and the frame's own set has *room* for some more past the records it keeps for
// itself. A frame that references more than both hold is **short**, and something draws nothing.
// The rule says what: every distinct structure referenced, **resident or not**, takes the best
// *rank* among the instances that reference it, and the ranks are spent as a prefix, equal ranks
// together, while what does not fit the slots fits the room. What is past the cut draws nothing,
// even where a slot holds it. So the kept set is a function of the references, the slot counts and
// the room: neither the order the atomics listed anything in nor what the cache held is an input.
//
// **A rank is an item's keep key's top 16 bits** (`rt_keep_item_key`): its size on screen with its
// kind placed in it, so one frame has one idea of what matters least. The key's low half, the
// placement's hash, is left out: a structure is many placements', and instances of one rank are
// kept or dropped together. With no spheres (the instance pass off) every size is the same, and the
// hash's top 15 bits stand in its place, or everything would go at once.
//
// **An instance ranked below the cut is whole**: each structure it references ranks at or below it.
// One past the cut keeps what it shares with a kept instance and nothing else. **An instance whose
// structures alone pass the slots and the room, first by rank, keeps nothing, and so does the whole
// frame's cache**: the prefix stops at it (the capacity rule does the same; renderer.md, "A cut can
// keep nothing at a small named budget").

#include <core/base/types.h>
#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/rt_keep.h>

#include <cstddef>
#include <span>

namespace engine::gfx {

// The ranks: one histogram bin each, and the cut of a frame that drops nothing.
inline constexpr u32 k_rt_cache_ranks = k_rt_keep_bins;

// The rank a reference gives its structure: its instance's key, and whether it is one of the
// instance's casters. `spheres` is whether the frame has the meshes' spheres
// (`ClusterKeepTables::mesh_bounds` not 0).
constexpr u32 rt_cache_rank(RtKeepKey key, bool caster, bool drawn_first, bool spheres) noexcept {
  return rt_keep_item_key({spheres ? key.q : key.h >> 1, 0}, caster, drawn_first) >> 16;
}

// One reference of a kept cached instance: the structure it names, and the rank it gives it.
struct RtCacheReference {
  u32 structure = 0;
  u32 rank = 0;
};

// What can hold a structure: each slot class's slots, slot 0 left out (a cache of one class has 0
// in the second), and the frame's own set past the records the ranges kept, which either class
// spends.
struct RtCacheRoom {
  u32 slots[2] = {0, 0};
  u32 room = 0;
};

struct RtCacheKeepResult {
  bool is_short = false;       // the frame references more than the slots and the room hold
  u32 cut = k_rt_cache_ranks;  // every structure ranked below it is kept
  u32 wanted[2] = {0, 0};      // the distinct structures referenced, by class
  u32 kept[2] = {0, 0};
  // The count words the assign pass writes from it (`k_cluster_record_count_words`): 8, what no
  // slot took; 11, what draws nothing; and what the frame builds in its own set, which word 0
  // rises by. All three are the scene's whatever was resident. Words 6, 7, 9 and 10 are not: they
  // say what was missing, built, evicted and occupied.
  u32 overflow = 0;
  u32 unbuilt = 0;
  u32 placed = 0;
};

// The rule. `classes` is each structure's slot class, 0 or 1; `kept` as long, out: 1 for a
// structure that is referenced and has a place, 0 for the rest. The cut is the largest rank at
// which `sum over the classes of max(0, structures ranked below it - slots) <= room`.
RtCacheKeepResult rt_cache_keep(std::span<const RtCacheReference> references,
                                std::span<const u8> classes, const RtCacheRoom& room,
                                std::span<u8> kept);

// ---- the device's side --------------------------------------------------------------------------

// The keyed passes' dispatches in `ClusterCacheKeyBlock::args`, in the order they run: after the
// slot scans of every class, before the evictions. All empty in a frame that is not short. A
// barrier stands between every two, the first two as well: in the module that marks the runs,
// `Prepare` clears the words `Ranges` writes.
enum class ClusterCacheKeyPass : u32 {
  Prepare,  // `cache_key_prepare_main`: the ranks cleared, the misses' places, the pending marked
  Ranges,   // `cache_key_ranges_main`: each cached instance's rank, where its references start
  Rank,     // `cache_key_rank_main`: each reference's rank into its structure's word, a minimum
  Count,    // `cache_key_count_main`: the structures into their class's histogram
  Cut,      // `cache_key_cut_main`: the cut
  Apply,    // `cache_key_apply_main`: what is past it dropped, the kept misses numbered
};
inline constexpr u32 k_cluster_cache_key_passes = 6;

// **The key block** (128 bytes, storage and indirect), written by `cache_key_open_main` every frame
// the keyed passes are recorded and read by the six. **Its address travels in
// `ClusterRecordParams::hit_entries` of those seven passes' push blocks**, a field none of them
// reads otherwise: the block is full, and the emit pass, whose field it is, is not one of them. The
// keyed assign pass needs no block: it reads the one word below from its class's scratch.
//
// The passes own no other memory. A resident structure's rank stands in the slot's first word of
// `miss_destinations`, which is the assign pass's to write and idle before it; a miss's in the
// fourth word of its entry of `misses`, 0 from the emit pass; the histograms are the keep block's
// first two, cleared here; and the instances' starts are the keep keys, or, in the module that
// marks the runs, the marks are `ClusterRecordParams::slots`, which the emit pass was the last to
// read, and the keep block's third histogram.
struct ClusterCacheKeyBlock {
  u32 args[k_cluster_cache_key_passes * 3] = {};  // each pass's dispatch, x 0 when not short
  u32 cut = k_rt_cache_ranks;
  u32 room = 0;             // what the frame's own set holds past its own records
  u32 slots[2] = {0, 0};    // `RtCacheRoom::slots`
  u32 wanted[2] = {0, 0};   // `RtCacheKeepResult::wanted`, 0 when not short
  u32 kept[2] = {0, 0};     // and `kept`, 0 when not short
  u32 references = 0;       // the cached references the ranges kept, 0 when not short
  u32 pad[5] = {};
};
static_assert(sizeof(ClusterCacheKeyBlock) == 128);
// The shader reads the block as words (`k_key_*`).
static_assert(offsetof(ClusterCacheKeyBlock, cut) == 18 * sizeof(u32));
static_assert(offsetof(ClusterCacheKeyBlock, room) == 19 * sizeof(u32));
static_assert(offsetof(ClusterCacheKeyBlock, slots) == 20 * sizeof(u32));
static_assert(offsetof(ClusterCacheKeyBlock, wanted) == 22 * sizeof(u32));
static_assert(offsetof(ClusterCacheKeyBlock, kept) == 24 * sizeof(u32));
static_assert(offsetof(ClusterCacheKeyBlock, references) == 26 * sizeof(u32));

constexpr u64 cluster_cache_key_args(ClusterCacheKeyPass pass) noexcept {
  return u64{static_cast<u32>(pass)} * 3 * sizeof(u32);
}

// The word of a class's scratch that says the frame is short: age 0 of the eviction's histogram,
// cleared with it every frame and never counted into, since the scan returns at a slot drawn this
// frame. 0 is a frame that is not short; otherwise 1 and the kept misses numbered so far.
inline constexpr u32 k_cluster_cache_scratch_short = 4;

// The references a workgroup of the rank pass covers. The marks' block heads are one histogram of
// words, so the passes serve `k_cluster_cache_key_references_max` references, 512 MiB of addresses.
inline constexpr u32 k_cluster_cache_key_block = 1024;
inline constexpr u32 k_cluster_cache_key_references_max =
    k_rt_keep_bins * k_cluster_cache_key_block;

// The push block of the open pass and the six: the records passes' own, naming the first class's
// tables, with the key block in place of `hit_entries`.
constexpr ClusterRecordParams cluster_cache_key_params(ClusterRecordParams params,
                                                       u64 key_block) noexcept {
  params.hit_entries = key_block;
  return params;
}

}  // namespace engine::gfx
