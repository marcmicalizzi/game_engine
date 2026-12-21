#pragma once

// **What the frame's ray tracing chain builds for what owns no pixel** (R417;
// docs/experiments/massive-dynamic-foliage-reading-2026-12.md, "What owns no pixel (R417)"). A
// measurement of the census's second pass, never read by a frame: the frame's visibility ids read
// once, the (instance, cluster) pairs and the instances that own at least one pixel marked, and
// every entry of the frame's visible list — each view's drawn runs and its casters' run — counted
// with its cluster's triangles by three things: drawn or caster; its pair seen, its pair unseen in
// a seen instance, or its instance unseen; and what the chain does with its instance
// (`GpuScene::rt_instance_kind`, 0 to 7) at its rank in the drop order (`rt_instance_rank`, the
// ring + 1 of a tail's instance). Beside them, the instances seen now and unseen at the last
// counted frame, which is what a lever reading last frame's coverage would have drawn coarse.
//
// **The counts key on the frame's own lists and ids**, never on an asset's kind: an entry is a
// pair of the visible list, a seen pair is a pair some pixel's id names, and the chain's class is
// the instance record's own flags.
//
// The counter is a pure function of its inputs, so the cases make a list and an id image by hand
// (tests/coverage_census_tests.cpp); `VisibleCensus::count_coverage` reads the frame's back and
// feeds it. Its scratch grows to the largest frame and is kept, so a path's later frames allocate
// nothing; it is never inside a timed run.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>

#include <span>

namespace engine::renderer {

// The visibility classes, in the order the tally keeps them.
inline constexpr u32 k_coverage_pair_seen = 0;      // some pixel's id names the entry's pair
inline constexpr u32 k_coverage_pair_unseen = 1;    // its instance owns a pixel, its pair none
inline constexpr u32 k_coverage_instance_unseen = 2;  // its instance owns no pixel
inline constexpr u32 k_coverage_classes = 3;
// The chain's ranks and kinds as the chain's census keeps them (`VisibleCensus::k_chain_ranks`,
// `k_chain_kinds`), and one kind more for an instance the scene's table does not hold, so the
// classes partition the list rather than drop what the table cannot name.
inline constexpr u32 k_coverage_ranks = 6;
inline constexpr u32 k_coverage_kinds = 9;
inline constexpr u8 k_coverage_kind_unknown = 8;
// The pairs an id names that no drawn entry holds, kept by name, the first few of a frame.
inline constexpr u32 k_coverage_unlisted_named = 4;

struct CoverageCell {
  u64 entries = 0;
  u64 triangles = 0;
};

struct CoverageTally {
  // `cells[cell(caster, visibility, rank, kind)]`.
  static constexpr u32 k_cells = 2 * k_coverage_classes * k_coverage_ranks * k_coverage_kinds;
  static constexpr u32 cell(u32 caster, u32 visibility, u32 rank, u32 kind) noexcept {
    return ((caster * k_coverage_classes + visibility) * k_coverage_ranks + rank) *
               k_coverage_kinds +
           kind;
  }
  CoverageCell cells[k_cells] = {};
  u64 frames = 0;            // frames this tally holds
  u64 pixels = 0;            // the id images' pixels
  u64 pixels_covered = 0;    // of them, those some instance owns
  u64 instances_listed = 0;  // instances with a drawn or caster entry, a frame's summed
  u64 instances_seen = 0;    // instances owning a pixel
  // Entries whose cluster the CPU holds no triangle count for: counted, with no triangles.
  u64 unknown_cluster_entries = 0;
  // Caster entries whose pair some pixel's id names. A caster is never "pair seen" (nothing draws
  // it); one that is named is counted here as well as in its class, so it is never silent.
  u64 casters_named = 0;
  // Distinct pairs an id names that no drawn entry holds, and their pixels: counted apart, the
  // first `k_coverage_unlisted_named` of the last frame kept as `instance << 32 | cluster`.
  u64 unlisted_pairs = 0;
  u64 unlisted_pixels = 0;
  u64 unlisted_named[k_coverage_unlisted_named] = {};
  u32 unlisted_named_count = 0;
  // Instances seen at this frame and not at the last counted one, their entries and triangles
  // (drawn and casters); `frames_compared` the frames that had a last one to compare with.
  u64 newly_seen_instances = 0;
  u64 newly_seen_entries = 0;
  u64 newly_seen_triangles = 0;
  u64 frames_compared = 0;

  void add(const CoverageTally& other) noexcept;
  // The sums over every cell of one caster flag and one class.
  CoverageCell total(u32 caster, u32 visibility) const noexcept;
};

// One frame's inputs. `drawn` and `casters` are `{instance, cluster}` words, two an entry, as the
// visible list holds them; `ids` is `k_id_words` (instance, cluster, triangle) a pixel, `k_no_id`
// in the instance word where nothing covers it (capture.h). `instance_kind[i]` is
// `rt_instance_kind(i)` (or `k_coverage_kind_unknown`) and `instance_rank[i]` its rank, for every
// instance an entry names; `cluster_triangles[c]` the scene cluster's triangles.
struct CoverageFrame {
  std::span<const u32> drawn;
  std::span<const u32> casters;
  std::span<const u32> ids;
  std::span<const u8> instance_kind;
  std::span<const u8> instance_rank;
  std::span<const u32> cluster_triangles;
};

class CoverageCounter {
 public:
  // Counts one frame into `out` (added to what it holds) and remembers its seen instances for the
  // next frame's newly seen count. Frames are compared in the order they are counted.
  void count(const CoverageFrame& frame, CoverageTally& out);
  // Whether `instance` owned a pixel at the frame last counted.
  bool instance_seen(u32 instance) const noexcept {
    return instance < seen_at_.size() && seen_at_[instance] == counted_;
  }
  // Forget the frames before: the next frame is compared with none.
  void restart() noexcept;

 private:
  Vector<u64> seen_pairs_;  // the frame's id pairs, `instance << 32 | cluster`, sorted, unique
  Vector<u64> listed_;      // the drawn entries' pairs, sorted, unique
  Vector<u32> seen_at_;     // per instance, the counted frame (from 1) it last owned a pixel in
  Vector<u32> listed_at_;   // per instance, the counted frame (from 1) it last had an entry in
  Vector<u32> new_at_;      // per instance, the counted frame it was seen in and not the last
  u32 counted_ = 0;        // frames counted since the last restart
};

// `renderer.rt.census_coverage` (false): whether the census counts coverage at all. Off, nothing
// is read back, nothing allocated and the summary's `coverage` is null (the key is written in every
// summary, as every field of its type is).
bool census_coverage_tunable() noexcept;

// The summary's `coverage` block (R417) of a run's tally: null when no frame was counted.
JsonValue coverage_summary(const CoverageTally& tally, u32 views);

}  // namespace engine::renderer
