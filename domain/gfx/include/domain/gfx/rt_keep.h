#pragma once

// **What a frame past its ray tracing chain's capacity keeps** (docs/subsystems/renderer.md, "Past
// the capacity, by size on screen"; ADR-0074; roadmap R174): the CPU mirror of the keep rule the
// records chain runs (`clas_records.slang`), as `geometry::lod_selects` mirrors the cull pass's
// LOD test. Every instance that wants a structure has a **keep key** — its size on screen, `q`,
// then a hash of its placement, `h` — and each of the chain's two capacities (the frame's own
// structures, the cache's references) is spent as a **prefix** of its items' keys: the least key
// at which the structures keyed at or below it pass the capacity is the cut, everything keyed
// below it is kept, and equal keys are kept or dropped together. Nothing reads a place in a list,
// so two orders of the same placements keep the same placements at one capacity.
//
// `rt_keep_key` is the shader's key operation for operation: the sphere's centre through the
// instance's 3x4 by an explicit fixed-order expansion (each product and sum rounded on its own;
// the shader's are exact.slang's, and the tree compiles with contraction off), measured from the
// eye by `engine::relative_axis`. **The sphere is the GPU's** (`CullParams::mesh_bounds`, written
// by `mesh_bounds_main` through `length()`, which the GPU does not round correctly): pass the bits
// the device wrote, never a sphere computed here.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/cluster_cull.h>

#include <span>

namespace engine::gfx {

inline constexpr u32 k_rt_keep_q_max = 32767;  // q is 15 bits
// q's quantization of u = asuint(d²) − asuint(r²): (u + 8·2²³) >> 13, clamped; 1,024 steps an
// octave of (d/r)², d/r from 1/16 to 4,096.
inline constexpr i32 k_rt_keep_q_offset = 8 << 23;
inline constexpr u32 k_rt_keep_q_shift = 13;
inline constexpr u32 k_rt_keep_seed = 0x9e3779b9u;  // the hash's seed, as `fade_seed`'s
// A histogram level: one word a bin, for each capacity; level 1 over a key's top 16 bits, level 2
// over the crossing bin's `h`. Four of them (two levels, two capacities): 1 MiB.
inline constexpr u32 k_rt_keep_bins = 65536;
inline constexpr u32 k_rt_keep_histograms = 4;
inline constexpr u64 k_rt_keep_histogram_bytes = u64{k_rt_keep_bins} * k_rt_keep_histograms * 4;
// With the bottom-level set's structures capped (R439, `RtKeepStructures`) a third capacity's two
// levels stand after the four: 512 KiB more, made only by a scene that caps them.
inline constexpr u32 k_rt_keep_histograms_capped = 6;
inline constexpr u64 k_rt_keep_histogram_bytes_capped =
    u64{k_rt_keep_bins} * k_rt_keep_histograms_capped * 4;
inline constexpr u32 k_rt_keep_key_bytes = 8;  // a slot's two words: q, then h and the kept bits
// The cut's words (each capacity's crossing, the room before it, its key and the room left), laid
// out with the passes in clas_records.slang: five a capacity, the structures' (R439) from word 10,
// and in the last the bottom-level structures the frame wants, which `ranges_count_main` counts.
inline constexpr u32 k_rt_keep_cut_words = 16;
inline constexpr u32 k_rt_keep_cut_structures = 15;
static_assert(k_rt_keep_cut_structures < k_rt_keep_cut_words);

// **The keep block** (`ClusterRecordParams::keep`; renderer.md, "Past the capacity, by size on
// screen"): what the cut's passes read and write. One set is shared by the frames in flight; the
// block itself (the eye, written into it every frame), the cut words and the histograms are
// written at the start of every frame's chain by a pass the render graph orders (renderer.md, "The
// cut's tables are cleared every frame"), and the keys are written whole by every frame that cuts
// before anything reads them.
struct ClusterKeepTables {
  FrameEye eye;         // view 0's, the eye a set's views share
  u64 mesh_bounds = 0;  // float4 per mesh, mesh space: CullParams::mesh_bounds, the GPU's sphere; 0
  u64 keys = 0;         // u32[2] per instance slot: q, h (in `instance_counts`)
  // u32[k_rt_keep_bins * k_rt_keep_histograms]: level 1 built, level 1 cached, level 2 built,
  // level 2 cached; capped, level 1 and level 2 of the structures after them
  u64 histograms = 0;
  u64 cut = 0;         // u32[k_rt_keep_cut_words]: five words a capacity
  u32 slot_count = 0;  // the keys' length, in instance slots
  // The bottom-level structures the frame's set was made for (R439): read only with
  // `k_cluster_records_structures_capped` in the mode.
  u32 structure_capacity = 0;
};
static_assert(sizeof(ClusterKeepTables) == 88);

struct RtKeepKey {
  u32 q = 0;  // 15 bits: its size on screen; smaller is larger and kept first
  u32 h = 0;  // 16 bits: its placement's hash, which parts the instances one q holds
  constexpr bool operator==(const RtKeepKey&) const = default;
};

// q from the squared distance and the squared radius: monotone in both, no division, nothing
// transcendental. A NaN distance and a zero radius fall at the top.
u32 rt_keep_q(f32 d2, f32 r2) noexcept;

// h: the high half of lowbias32 over the instance's cell relative to the eye's (x, y, z, each as a
// wrapping 32-bit difference) and the twelve words of its 3x4, row by row, x to w — so a scene
// moved by whole cells with its eye hashes alike, and nothing of the record's place does.
u32 rt_keep_hash(const InstanceDesc& instance, const FrameEye& eye) noexcept;

// The key of an instance of a mesh whose sphere (mesh space; xyz centre, w radius) is `sphere`,
// from the frame's eye.
RtKeepKey rt_keep_key(const InstanceDesc& instance, const FrameEye& eye,
                      const Vec4& sphere) noexcept;

// An item's key. With drawn first (the ray path) every drawn structure goes before any caster;
// otherwise at one size the drawn go before the casters. A caster's key is always above its own
// drawn key, so casters never stand without their drawn structures.
constexpr u32 rt_keep_item_key(RtKeepKey key, bool caster, bool drawn_first) noexcept {
  const u32 kind = caster ? 1u : 0u;
  return drawn_first ? (kind << 31) | (key.q << 16) | key.h : (key.q << 17) | (kind << 16) | key.h;
}

// One instance as the cut sees it: what it wants built of each kind, whether it is cached (its
// structures are references, which spend the references' capacity), and its key.
struct RtKeepItem {
  u32 drawn = 0;
  u32 casters = 0;
  bool cached = false;
  RtKeepKey key;
};

// One capacity's cut: whether anything passes it, the key that does (`K`: every item keyed below
// it is kept), and the room it leaves (the capacity less what is kept).
struct RtKeepCut {
  bool crosses = false;
  u32 key = 0;
  u32 room = 0;
  constexpr bool operator==(const RtKeepCut&) const = default;
};

// The count words the shader writes (`ClusterRecordParams::record_count` 0 to 3, and the cache's
// 4 and 5): what was built and wanted, the instances that lost their drawn structures (and with
// them everything), those that kept them and lost their casters, the references kept and wanted.
struct RtKeepWords {
  u32 built = 0;
  u32 wanted = 0;
  u32 dropped_drawn = 0;
  u32 dropped_casters = 0;
  u32 references_kept = 0;
  u32 references_wanted = 0;
  constexpr bool operator==(const RtKeepWords&) const = default;
};

// **The bottom-level structures, a capacity of their own** (R439; renderer.md, "The bottom-level
// set by what frames built"). The set the frame builds its per-instance structures into is made for
// a count, and one made for less than a frame could want has to be held to it: the count is spent
// as the two capacities above are, a prefix of the same item keys, over both kinds at once, since a
// cached instance's structure stands in the same set. An instance's drawn clusters take one
// structure; its casters another where they have records of their own (`caster_instances`, R140),
// and otherwise only where nothing of the instance is drawn. What is kept is the intersection of
// the prefixes, so the structures built never pass the capacity.
inline constexpr u32 k_rt_keep_uncapped = 0xffffffffu;
struct RtKeepStructures {
  u32 capacity = k_rt_keep_uncapped;  // uncapped: the two capacities alone, the rule before
  bool caster_instances = false;      // `k_cluster_records_caster_instances`
};

// The structures an instance's drawn item and its caster item take, keyed as those items are.
struct RtKeepItemStructures {
  u32 drawn = 0;
  u32 casters = 0;
};
constexpr RtKeepItemStructures rt_keep_item_structures(u32 drawn, u32 casters,
                                                       bool caster_instances) noexcept {
  return {drawn != 0 ? 1u : 0u, casters != 0 && (caster_instances || drawn == 0) ? 1u : 0u};
}

struct RtKeepResult {
  RtKeepWords words;
  RtKeepCut cuts[2];         // the frame's own structures, the cache's references
  RtKeepCut structure_cut;   // the bottom-level structures' (R439); crosses nothing uncapped
  u32 structures_wanted = 0;  // over every item, whatever was kept
  u32 structures_kept = 0;    // what the bottom-level build makes
};

// The rule: what each instance keeps of its drawn and caster structures (all or none of each;
// `kept_drawn` and `kept_casters` as long as `items`), the count words and the cuts. A frame within
// every capacity keeps everything. The result is a function of the multiset of items and the
// capacities: the order of `items` changes only the order of the outputs.
RtKeepResult rt_keep(std::span<const RtKeepItem> items, u32 capacity, u32 reference_capacity,
                     bool drawn_first, std::span<u32> kept_drawn, std::span<u32> kept_casters,
                     const RtKeepStructures& structures = {});

}  // namespace engine::gfx
