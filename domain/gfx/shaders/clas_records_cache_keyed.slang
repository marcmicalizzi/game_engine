// **The resident cluster structure cache's overflow, kept by a key of the scene** (R190;
// docs/subsystems/gfx.md, "The keep rule past the cache"; `gfx::rt_cache_keep` is the same rule on
// the CPU, word for word). clas_records.slang whole, and after it the passes a frame runs between
// the slot scans and the evictions when it references more structures than the cache's slots and
// its own set's room hold, with the assign pass that serves what they kept. A module of its own, so
// that clas_records.slang and the modules made from it stay as they are; no frame records these
// passes yet.
//
//   cache_key_open_main     one thread, every frame: whether the frame is short, from the counters
//                           the scan made, and then the six dispatches after it, else all empty.
//   cache_key_prepare_main  the ranks and the histograms cleared, each miss's place in its list
//                           put into its key, each pending reference marked as one.
//   cache_key_ranges_main   each cached instance's rank, by its size on screen (`keep_key`), left
//                           where the next pass finds it from a reference.
//   cache_key_rank_main     every reference gives its structure its instance's rank: a minimum.
//   cache_key_count_main    every referenced structure counted into its class's histogram.
//   cache_key_cut_main      one group: the largest prefix of the ranks that has a place.
//   cache_key_apply_main    what is past the cut dropped, **resident or not** — its references to
//                           the inactive structure, its slot free to evict — and the kept misses
//                           numbered.
//   cache_assign_keyed_main `cache_assign_main` with a miss's number in the place of its place.
//
// **What a frame keeps is then no function of the cache's history or of the atomics**: a minimum
// and a sum do not know their threads' order, resident and missing structures are ranked alike, and
// the evict pass frees every slot the kept do not hold, as far as the kept misses need. Where a
// structure is built, in a slot or in the frame's own set, still follows both, which moves no
// pixel.
//
// Every pass but the assign takes the first class's tables in `cache` and the key block
// (gfx::ClusterCacheKeyBlock) in `hit_entries` (gfx::cluster_cache_key_params), and covers both
// slot classes.
//
// **Two ways from a reference to its instance's rank**, `reference_ranks` below, chosen when the
// module is compiled so that a flight can compare them:
//   - plain: a binary search over the instances' first references, about log2(instances) reads a
//     reference, each waiting for the last;
//   - CACHE_KEY_RUNS (clas_records_cache_keyed_runs.slang): each run of references marked at its
//     first with its rank, and the marks carried along a block of 1,024 references inside the
//     group's memory. No read waits for another.
//
// **A barrier stands between every two of these passes.** With CACHE_KEY_RUNS that includes the
// prepare and the ranges: the first clears the words of `slots` the second writes its marks into.

#include "clas_records.slang"

// Mirrors gfx::ClusterCacheKeyBlock (128 bytes), read as words: the six dispatches, then these.
static const uint k_key_passes = 6;
static const uint k_key_cut = 18;
static const uint k_key_room = 19;
static const uint k_key_slots = 20;       // two: a class each
static const uint k_key_wanted = 22;      // two
static const uint k_key_kept = 24;        // two
static const uint k_key_references = 26;

static const uint k_key_none = 0xffffffffu;  // a structure no reference named, or one dropped
// gfx::k_cluster_cache_scratch_short: 0, or in a short frame 1 and the kept misses numbered so far.
static const uint k_scratch_short = 4;
// A pending reference while these passes run: its key with this bit, and the next for the small
// class. A device address has neither. `cache_references_main` takes the low 32 bits, the key, so
// nothing clears them.
static const uint64_t k_key_pending = 0x8000000000000000ULL;
static const uint64_t k_key_small = 0x4000000000000000ULL;
static const uint k_key_each = 4;  // references a thread of the rank pass
static const uint k_key_block = k_ranges_threads * k_key_each;  // gfx::k_cluster_cache_key_block

uint* key_block() { return (uint*)g_params.hit_entries; }

// The slot classes, by index: the first block's `other` is the second (R268).
uint key_classes() { return cache_tables()->other != 0 ? 2u : 1u; }
CacheTables* key_class(uint c) {
  CacheTables* first = cache_tables();
  if (c == 0) return first;
  return (CacheTables*)first->other;
}

// A slot's rank, in the first word of its destination, which the assign pass writes after these.
uint* slot_ranks(CacheTables* t) { return (uint*)t->miss_destinations; }

// The misses a class listed, and entry `i` of them: its drawn ones from the list's front, its
// casters' from the back (R264). Then the entry's key, and its fourth word, its rank.
uint key_listed(CacheTables* t) {
  uint* words = (uint*)t->scratch;
  return words[k_scratch_drawn] + words[k_scratch_casters];
}
uint miss_place(CacheTables* t, uint i) {
  const uint drawn = ((uint*)t->scratch)[k_scratch_drawn];
  return i < drawn ? i : t->reference_capacity - 1u - (i - drawn);
}
uint64_t miss_key_word(CacheTables* t, uint place) { return t->misses + uint64_t(place) * 16; }
uint64_t miss_rank_word(CacheTables* t, uint place) { return miss_key_word(t, place) + 12; }

// Where a reference's structure keeps its rank, or 0 for one with none (the inactive structure).
uint64_t structure_rank_word(uint64_t reference) {
  if ((reference & k_key_pending) != 0) {
    CacheTables* t = key_class((reference & k_key_small) != 0 ? 1u : 0u);
    const uint place = ((uint*)t->keys)[uint(reference)];
    if (place >= t->reference_capacity) return 0;  // a miss the list had no room for
    return miss_rank_word(t, place);
  }
  const uint classes = key_classes();
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    const uint64_t base = t->slot_base;
    const uint64_t stride = t->slot_stride;
    if (reference <= base || reference >= base + stride * t->slot_count) continue;
    return t->miss_destinations + (reference - base) / stride * 4;
  }
  return 0;
}

// What `n` structures of each class leave for the frame's own set, past their class's slots.
uint key_past(uint2 n, uint2 slots) {
  return (n.x > slots.x ? n.x - slots.x : 0u) + (n.y > slots.y ? n.y - slots.y : 0u);
}

// **Whether the frame is short**, one thread, every frame. The scan left each class's free slots
// and, by age, the occupied ones this frame did not draw; the emit pass its claims. What the claims
// need past both is the class's overflow, and the overflows past the frame's room are the shortage.
// A frame with no miss dispatched no scan and has no claims, so it is never short.
[shader("compute")]
[numthreads(1, 1, 1)]
void cache_key_open_main() {
  uint* block = key_block();
  uint* record_count = (uint*)g_params.record_count;
  const uint built = record_count[0];  // the ranges'; the assign pass, which raises it, is later
  const uint room = g_params.capacity > built ? g_params.capacity - built : 0u;
  const uint references = record_count[k_count_refs_kept];
  const uint classes = key_classes();
  uint slots[2] = {0u, 0u};
  uint wanted[2] = {0u, 0u};
  uint past = 0;
  uint longest = 0;  // the longest of the slots and the misses' lists
  uint pending = 0;  // and of the pending references
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    uint* words = (uint*)t->scratch;
    uint idle = words[0];
    for (uint age = 1; age < k_cache_ages; ++age) idle += words[4 + age];
    const uint claimed = words[k_scratch_claimed];
    slots[c] = t->slot_count - 1u;
    wanted[c] = slots[c] - idle + claimed;
    past += claimed > idle ? claimed - idle : 0u;
    longest = max(longest, max(t->slot_count, key_listed(t)));
    pending = max(pending, ((uint*)t->args)[k_args_pending]);
  }
  const bool is_short = past > room;
  for (uint c = 0; c < 2; ++c) {
    block[k_key_slots + c] = slots[c];
    block[k_key_wanted + c] = is_short ? wanted[c] : 0u;
    block[k_key_kept + c] = is_short ? wanted[c] : 0u;  // the cut pass writes what it keeps
  }
  block[k_key_cut] = k_keep_bins;
  block[k_key_room] = room;
  block[k_key_references] = is_short ? references : 0u;
  for (uint p = 0; p < k_key_passes; ++p) {
    block[3 * p] = 0;
    block[3 * p + 1] = 1;
    block[3 * p + 2] = 1;
  }
  if (!is_short) return;
  for (uint c = 0; c < classes; ++c) ((uint*)key_class(c)->scratch)[k_scratch_short] = 1u;
  uint cleared = max(max(longest, pending), 2u * k_keep_bins);
#ifdef CACHE_KEY_RUNS
  cleared = max(cleared, references);
#endif
  const uint groups[k_key_passes] = {(cleared + 63u) / 64u,
                                     ranges_blocks(),
                                     (references + k_key_block - 1u) / k_key_block,
                                     (longest + 63u) / 64u,
                                     1u,
                                     (max(longest, references) + 63u) / 64u};
  for (uint p = 0; p < k_key_passes; ++p) {
    const uint3 args = folded_args(groups[p]);
    block[3 * p] = args.x;
    block[3 * p + 1] = args.y;
    block[3 * p + 2] = args.z;
  }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void cache_key_prepare_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = folded_thread(thread_id, 64);
  uint64_t* references = (uint64_t*)cache_tables()->references;
  const uint classes = key_classes();
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    if (i < t->slot_count) slot_ranks(t)[i] = k_key_none;
    if (i < key_listed(t)) {
      const uint place = miss_place(t, i);
      const uint key = ((uint*)miss_key_word(t, place))[0];
      ((uint*)miss_rank_word(t, place))[0] = k_key_none;
      ((uint*)t->keys)[key] = place;  // until the apply or the assign pass gives it its value
    }
    if (i < ((uint*)t->args)[k_args_pending]) {
      const uint dense = ((uint*)t->reference_keys)[i];
      references[dense] = references[dense] | k_key_pending | (c != 0 ? k_key_small : 0ULL);
    }
  }
  if (i < 2u * k_keep_bins) ((uint*)keep_tables()->histograms)[i] = 0;
#ifdef CACHE_KEY_RUNS
  // The marks: `slots` is as long as every entry the frame could draw, so as every reference.
  if (i < key_block()[k_key_references]) ((uint*)g_params.slots)[i] = 0;
#endif
}

// ---- an instance's rank, and the way to it from a reference -------------------------------------

// The size an instance is ranked by: its keep key's `q`; with no spheres, when every `q` is one
// value, its placement's hash in `q`'s place (gfx::rt_cache_rank).
uint key_size(uint i) {
  KeepTables* keep = keep_tables();
  InstanceDesc* instances = (InstanceDesc*)g_params.instances;
  const InstanceDesc instance = instances[i];
  const FrameEye eye = keep->eye;
  if (keep->mesh_bounds == 0) return keep_hash(instance, eye) >> 1;
  return keep_key(instance, eye, ((float4*)keep->mesh_bounds)[instance.mesh]).x;
}
uint key_rank(uint size, bool caster) { return keep_item_key(uint2(size, 0u), caster) >> 16; }

// Instance i's run of references: whether it is a cached one with any, told by where the ranges
// pointed its bottom-level record, so nothing here asks `instance_cached`. With the casters in
// structures of their own (R140) the run is still one, the drawn and then the casters.
bool key_run(uint i, out uint first, out uint drawn, out uint count) {
  first = 0;
  drawn = drawn_counts()[i];
  count = drawn + caster_counts()[i];
  if (count == 0) return false;
  first = instance_first()[i];
  BlasRecord* blas = (BlasRecord*)g_params.blas_records;
  return blas[i].references == cache_tables()->references + uint64_t(first) * 8;
}

#ifdef CACHE_KEY_RUNS

// **A run marked at its first reference** with its rank and 1, and the same word at every block of
// references that begins inside it, so that a block needs nothing before it. The heads are the keep
// block's third histogram, which the ranges are done with; each is written every short frame, since
// the runs cover the references end to end.
uint* key_heads() { return (uint*)keep_tables()->histograms + 2u * k_keep_bins; }
void mark_run(uint at, uint count, uint rank) {
  if (count == 0) return;
  ((uint*)g_params.slots)[at] = rank + 1u;
  uint* heads = key_heads();
  for (uint b = (at + k_key_block - 1u) / k_key_block; b * k_key_block < at + count; ++b)
    heads[b] = rank + 1u;
}

void key_ranges(uint group, uint t) {
  const uint begin = group * k_ranges_block + t * k_ranges_each;
  for (uint k = 0; k < k_ranges_each; ++k) {
    const uint i = begin + k;
    if (i >= g_params.instance_count) break;
    uint first, drawn, count;
    if (!key_run(i, first, drawn, count)) continue;
    const uint size = key_size(i);
    mark_run(first, drawn, key_rank(size, false));
    mark_run(first + drawn, count - drawn, key_rank(size, true));
  }
}

// The last value that is not 0 among the threads before this one, or 0.
groupshared uint g_key_last[k_ranges_threads];
uint group_last_before(uint t, uint value) {
  GroupMemoryBarrierWithGroupSync();
  g_key_last[t] = value;
  GroupMemoryBarrierWithGroupSync();
  const uint before = t > 0 ? g_key_last[t - 1] : 0u;
  GroupMemoryBarrierWithGroupSync();
  g_key_last[t] = before;
  GroupMemoryBarrierWithGroupSync();
  for (uint step = 1; step < k_ranges_threads; step <<= 1) {
    const uint from = t >= step ? g_key_last[t - step] : 0u;
    GroupMemoryBarrierWithGroupSync();
    if (g_key_last[t] == 0) g_key_last[t] = from;
    GroupMemoryBarrierWithGroupSync();
  }
  return g_key_last[t];
}

// The ranks of this thread's four references, `group * k_key_block + t * k_key_each` on.
void reference_ranks(uint group, uint t, uint references, out uint ranks[k_key_each]) {
  uint* marks = (uint*)g_params.slots;
  const uint begin = group * k_key_block + t * k_key_each;
  uint last = 0;
  for (uint k = 0; k < k_key_each; ++k) {
    ranks[k] = 0;
    if (begin + k < references) ranks[k] = marks[begin + k];  // no `?:`, which may read both sides
    if (ranks[k] != 0) last = ranks[k];
  }
  uint mark = group_last_before(t, last);
  if (mark == 0) mark = key_heads()[group];
  for (uint k = 0; k < k_key_each; ++k) {
    if (ranks[k] != 0) mark = ranks[k];
    ranks[k] = mark - 1u;
  }
}

#else

// **The instances' first references, one table to search**: two words an instance in the keep keys,
// which only the ranges read: the cached references of the instances before it, and its size. An
// instance with none starts where the next does, so the last start at or below a reference is its
// instance's. The blocks' sums before this one are the ranges' own.
void key_ranges(uint group, uint t) {
  const uint n = g_params.instance_count;
  uint* sums = (drop_words()[k_drop_state] & k_drop_over) != 0 ? kept_sums() : block_sums();
  uint before = 0;
  for (uint j = t; j < group; j += k_ranges_threads) before += sums[2 * j + 1];
  before = group_sum(t, uint4(before, 0u, 0u, 0u)).x;
  const uint begin = group * k_ranges_block + t * k_ranges_each;
  uint own = 0;
  uint first, drawn, count;
  for (uint k = 0; k < k_ranges_each; ++k) {
    if (begin + k < n && key_run(begin + k, first, drawn, count)) own += count;
  }
  uint at = before + group_exclusive(t, uint2(own, 0u)).x;
  uint* starts = (uint*)keep_tables()->keys;
  for (uint k = 0; k < k_ranges_each; ++k) {
    const uint i = begin + k;
    if (i >= n) break;
    starts[2 * i] = at;
    if (!key_run(i, first, drawn, count)) continue;
    starts[2 * i + 1] = key_size(i);
    at += count;
  }
}

// The ranks of this thread's four references, `group * k_key_block + t * k_key_each` on.
void reference_ranks(uint group, uint t, uint references, out uint ranks[k_key_each]) {
  uint* starts = (uint*)keep_tables()->keys;
  uint* drawn = drawn_counts();
  for (uint k = 0; k < k_key_each; ++k) {
    const uint dense = group * k_key_block + t * k_key_each + k;
    ranks[k] = k_key_none;
    if (dense >= references) continue;
    uint low = 0;  // starts[low] <= dense < starts[high]
    uint high = g_params.instance_count;
    while (high - low > 1) {
      const uint middle = low + (high - low) / 2;
      if (starts[2 * middle] <= dense) {
        low = middle;
      } else {
        high = middle;
      }
    }
    ranks[k] = key_rank(starts[2 * low + 1], dense - starts[2 * low] >= drawn[low]);
  }
}

#endif

[shader("compute")]
[numthreads(256, 1, 1)]
void cache_key_ranges_main(uint3 group : SV_GroupID, uint3 group_thread : SV_GroupThreadID) {
  key_ranges(folded_group(group), group_thread.x);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cache_key_rank_main(uint3 group : SV_GroupID, uint3 group_thread : SV_GroupThreadID) {
  const uint g = folded_group(group);
  const uint references = key_block()[k_key_references];
  uint ranks[k_key_each];
  reference_ranks(g, group_thread.x, references, ranks);
  uint64_t* list = (uint64_t*)cache_tables()->references;
  for (uint k = 0; k < k_key_each; ++k) {
    const uint dense = g * k_key_block + group_thread.x * k_key_each + k;
    if (dense >= references) break;
    const uint64_t word = structure_rank_word(list[dense]);
    if (word == 0) continue;
    Atomic<uint>* structure_rank = (Atomic<uint>*)word;
    structure_rank[0].min(ranks[k]);
  }
}

// ---- the cut ------------------------------------------------------------------------------------

[shader("compute")]
[numthreads(64, 1, 1)]
void cache_key_count_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = folded_thread(thread_id, 64);
  Atomic<uint>* histograms = (Atomic<uint>*)keep_tables()->histograms;
  const uint classes = key_classes();
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    if (i > 0 && i < t->slot_count) {
      const uint rank = slot_ranks(t)[i];
      if (rank < k_keep_bins) histograms[c * k_keep_bins + rank].add(1);
    }
    if (i < key_listed(t)) {
      const uint rank = *(uint*)miss_rank_word(t, miss_place(t, i));
      if (rank < k_keep_bins) histograms[c * k_keep_bins + rank].add(1);
    }
  }
}

// One group of 256 threads, 256 ranks a thread: the first rank whose structures, with every one
// ranked below it, leave more past the slots than the room holds. What is past the slots grows with
// the rank, so one thread finds it.
[shader("compute")]
[numthreads(256, 1, 1)]
void cache_key_cut_main(uint3 group_thread : SV_GroupThreadID) {
  const uint t = group_thread.x;
  uint* block = key_block();
  uint* bins = (uint*)keep_tables()->histograms;
  const uint per = k_keep_bins / k_ranges_threads;
  uint2 own = uint2(0u, 0u);
  for (uint j = 0; j < per; ++j)
    own += uint2(bins[t * per + j], bins[k_keep_bins + t * per + j]);
  uint2 at = group_exclusive(t, own);
  const uint room = block[k_key_room];
  const uint2 slots = uint2(block[k_key_slots], block[k_key_slots + 1]);
  if (key_past(at, slots) > room || key_past(at + own, slots) <= room) return;
  for (uint j = 0; j < per; ++j) {
    const uint2 through = at + uint2(bins[t * per + j], bins[k_keep_bins + t * per + j]);
    if (key_past(through, slots) > room) {
      block[k_key_cut] = t * per + j;
      block[k_key_kept] = at.x;
      block[k_key_kept + 1] = at.y;
      return;
    }
    at = through;
  }
}

// A resident structure past the cut is one the cache did not have this frame: its slot drawn last
// frame, so that the eviction may take it, counted at that age, where the eviction looks for it,
// and among the claims, so that the assign pass's words count it with the rest that draws nothing.
[shader("compute")]
[numthreads(64, 1, 1)]
void cache_key_apply_main(uint3 thread_id : SV_DispatchThreadID) {
  const uint i = folded_thread(thread_id, 64);
  uint* block = key_block();
  const uint cut = block[k_key_cut];
  const uint classes = key_classes();
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    Atomic<uint>* scratch = (Atomic<uint>*)t->scratch;
    if (i > 0 && i < t->slot_count) {
      const uint rank = slot_ranks(t)[i];
      if (rank != k_key_none && rank >= cut) {
        ((uint*)t->stamps)[i] = g_params.frame - 1u;
        scratch[4 + 1].add(1);
        scratch[k_scratch_claimed].add(1);
      }
    }
    if (i < key_listed(t)) {
      const uint place = miss_place(t, i);
      uint* rank = (uint*)miss_rank_word(t, place);
      if (rank[0] < cut) {
        rank[0] = scratch[k_scratch_short].add(1) - 1u;  // its number, for the assign pass
      } else {
        rank[0] = k_key_none;
        ((uint*)t->keys)[((uint*)miss_key_word(t, place))[0]] = k_cache_overflow;
      }
    }
  }
  if (i >= block[k_key_references]) return;
  uint64_t* references = (uint64_t*)cache_tables()->references;
  const uint64_t reference = references[i];
  if ((reference & k_key_pending) != 0) return;  // `cache_references_main` reads its key
  const uint64_t word = structure_rank_word(reference);
  if (word == 0 || ((uint*)word)[0] < cut) return;
  for (uint c = 0; c < classes; ++c) {
    CacheTables* t = key_class(c);
    if (reference > t->slot_base &&
        reference < t->slot_base + uint64_t(t->slot_stride) * t->slot_count) {
      references[i] = t->slot_base;  // slot 0, the inactive structure
    }
  }
}

// ---- the assign pass ----------------------------------------------------------------------------

// A class's counts, its listed misses the kept ones in a short frame.
ClassCounts keyed_counts(CacheTables* t) {
  ClassCounts c = class_counts(t);
  const uint numbered = ((uint*)t->scratch)[k_scratch_short];
  if (numbered != 0) {
    c.listed = numbered - 1u;
    c.assigned = min(c.listed, c.free);
  }
  return c;
}

// `cache_assign_main` (clas_records.slang, which says what each step is for), for a frame whose
// overflow may be keyed. In a frame that is not short it does what that pass does, word for word.
// In a short one a miss goes by the number the apply pass gave it and not by its place in the list,
// every numbered miss has a slot or room, by the cut, and a dropped one is passed over.
[shader("compute")]
[numthreads(64, 1, 1)]
void cache_assign_keyed_main(uint3 thread_id : SV_DispatchThreadID) {
  CacheTables* tables = cache_tables();
  uint* record_count = (uint*)g_params.record_count;
  uint* scratch = (uint*)tables->scratch;
  const bool is_short = scratch[k_scratch_short] != 0;
  const ClassCounts mine = keyed_counts(tables);
  ClassCounts first = mine;
  ClassCounts small = no_class();
  if (tables->other != 0) {
    const ClassCounts theirs = keyed_counts((CacheTables*)tables->other);
    if (tables->class_index == 0) {
      small = theirs;
    } else {
      first = theirs;
      small = mine;
    }
  }
  const uint free = mine.free;
  const uint built = scratch[k_scratch_built];
  const uint room = g_params.capacity > built ? g_params.capacity - built : 0u;
  const uint i = folded_thread(thread_id, 64);
  if (i == 0 && tables->class_index == 0) {
    const uint claimed = first.claimed + small.claimed;
    const uint listed = first.listed + small.listed;
    const uint assigned = first.assigned + small.assigned;
    const uint occupied = first.slots - 1 - first.free + first.assigned;
    scratch[k_scratch_occupied] = occupied;
    scratch[k_scratch_assigned] = first.assigned;
    uint small_occupied = 0;
    if (tables->other != 0) {
      small_occupied = small.slots - 1 - small.free + small.assigned;
      uint* small_scratch = (uint*)((CacheTables*)tables->other)->scratch;
      small_scratch[k_scratch_occupied] = small_occupied;
      small_scratch[k_scratch_assigned] = small.assigned;
    }
    record_count[k_count_miss_built] = assigned;
    record_count[k_count_occupied] = occupied + small_occupied;
    const uint placed = min(listed - assigned, room);
    record_count[k_count_miss_overflow] = claimed - assigned;
    record_count[k_count_miss_unbuilt] = claimed - assigned - placed;
    record_count[0] = built + placed;
    record_count[1] += claimed - assigned;
  }
  if (i >= key_listed(tables)) return;  // the misses the emit pass listed, kept or not
  const uint4 miss = ((uint4*)tables->misses)[miss_place(tables, i)];
  if (is_short && miss.w == k_key_none) return;  // its key says so already
  const uint number = is_short ? miss.w : i;
  Atomic<uint>* keys = (Atomic<uint>*)tables->keys;
  if (number >= free) {
    const bool second = tables->class_index != 0;
    uint own = 0;
    if (is_short) {
      own = (second ? first.listed - first.assigned : 0u) + (number - free);
    } else {
      const uint drawn = mine.drawn;
      const uint drawn_first = first.drawn > first.free ? first.drawn - first.free : 0u;
      const uint drawn_small = small.drawn > small.free ? small.drawn - small.free : 0u;
      const uint casters_first = first.listed - first.assigned - drawn_first;
      own = i < drawn ? (second ? drawn_first : 0u) + (i - free)
                      : drawn_first + drawn_small + (second ? casters_first : 0u) +
                            (i - max(free, drawn));
    }
    if (own >= room) {
      keys[miss.x].store(k_cache_overflow);
      return;
    }
    ClusterRecord* records = (ClusterRecord*)g_params.records;
    records[built + own] = cache_record(miss);
    keys[miss.x].store(k_cache_frame | (built + own));
    return;
  }
  const uint slot = ((uint*)tables->free_list)[number];
  ((uint*)tables->owners)[slot] = miss.x;
  ((uint*)tables->stamps)[slot] = g_params.frame;
  keys[miss.x].store(slot);
  ClusterRecord* records = (ClusterRecord*)tables->miss_records;
  records[number] = cache_record(miss);
  uint64_t* destinations = (uint64_t*)tables->miss_destinations;
  destinations[number] = tables->slot_base + uint64_t(slot) * tables->slot_stride;
}
