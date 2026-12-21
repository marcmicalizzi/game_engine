#pragma once

// What a frame poses and builds, by what moves it and by ring (roadmap R413; docs/subsystems/
// renderer.md, "What a ring's sway costs"). A measurement under `renderer.flora.ring_census`, off
// by default, in two halves:
//
// - **the trees the poser holds**, by ring, counted on the CPU every posed frame
//   (`GpuScene::count_sway_rings`): the summary's `flora.rings`;
// - **the structures the ray tracing chain builds and the pool blocks the allocator places**, by
//   mover and ring, counted from the visible list and its pool slots as `VisibleCensus` reads them
//   back, one untimed frame at a time (engine-view `--census`): the summary's `flora.built`.
//
// The arithmetic of both is here, over plain values, so it is held without a device
// (motion_census_tests.cpp). Nothing here runs in a frame while the switch is off.

#include <core/base/types.h>
#include <core/json/json_value.h>
#include <domain/gfx/cluster_cull.h>
#include <systems/renderer/gpu_scene.h>

#include <span>

namespace engine::renderer {

// `renderer.flora.ring_census` (flora_census.cpp).
bool flora_ring_census_tunable() noexcept;

// ---- the trees by ring

// One posed frame's swaying trees and their parts, by their slot's rank in the drop order: 0 the
// load's, a tail tree's ring + 1, the last rank everything past.
struct SwayRingFrame {
  u32 trees[GpuScene::FloraStats::k_ring_ranks] = {};
  u32 parts[GpuScene::FloraStats::k_ring_ranks] = {};
  void add(u32 rank, u32 part_count) noexcept;
};
// Folds a frame into the run's sums and mosts (`FloraStats::ring_*`).
void fold_sway_rings(const SwayRingFrame& frame, GpuScene::FloraStats& stats) noexcept;
// `flora.rings`: null unless a frame was counted or a ring was placed rigid.
JsonValue sway_rings_json(const GpuScene::FloraStats& stats);

// ---- the chain's entries by mover

// What a deform record runs, the pool passes' census's kinds (`VisibleCensus::deform`, R295): 0
// rigid, 1 terrain, 2 a swaying tree, 3 a field's blades, 4 a skin, 5 a live water grid, 6 a water
// body's waves, 7 anything else. A null record counts as rigid.
u32 deform_kind(const gfx::InstanceDesc* record, std::span<const gfx::DeformDesc> descs) noexcept;

// `deform_kind`'s eight in its order, then the two it does not tell apart: a field instance the
// frame's rest rule stood at rest, and a record of morph channels alone.
enum class Mover : u8 {
  rigid,
  terrain,
  tree,
  field,
  skin,
  live_water,
  water,
  other,
  field_rest,
  morph,
};
inline constexpr u32 k_movers = 10;
const char* mover_name(Mover mover) noexcept;

// What the census asks of an instance (`GpuScene::chain_entry`), as the last recorded frame had it.
struct ChainEntry {
  u32 kind = 0;  // `GpuScene::rt_instance_kind`, 0 to 7
  u32 rank = 0;  // `GpuScene::rt_instance_rank`
  Mover mover = Mover::rigid;
  bool chain = false;             // the scene has the chain at all
  bool deformed = false;          // it has a deform record
  bool rested = false;            // a field instance at rest, whether or not the cache serves it
  bool near_field = false;        // untraced and shadowed at rest: its casters may be built
  bool untraced_drawn = false;    // the picture is traced: an untraced instance's drawn are built
  bool caster_instances = false;  // the casters have records of their own
};

// What becomes of one entry of the visible list in the chain. `records_main` (clas_records.slang)
// decides it on the device; this is the same rule in the same order, and the census holds it to the
// device's own count every frame (`BuiltCensus::end_frame`).
enum class ChainFate : u8 {
  none,        // in none of the frame's structures
  built,       // the frame builds a structure for it
  referenced,  // it names a resident structure of the cache
  once,        // a rigid form's own structure, built at load
};
ChainFate chain_fate(const ChainEntry& entry, bool caster, bool block) noexcept;

// The structures and the pool blocks by mover and rank: a frame at a time, summed over the frames
// with the most one frame held. Fixed arrays; only `summary` allocates.
class BuiltCensus {
 public:
  static constexpr u32 k_ranks = 6;  // `VisibleCensus::k_chain_ranks`
  // Entries of the visible list, but `vertices`: the pool's vertices the placed blocks hold.
  enum Column : u32 {
    drawn,          // in the picture's runs
    casters,        // in the casters' run
    built_drawn,    // a structure built for a drawn entry
    built_casters,  // and for a caster
    drawn_only,     // of `built_drawn`, an untraced instance's: no light's ray may meet it
    referenced,     // a resident structure named
    blocks,         // a pool block placed
    vertices,
    k_columns,
  };
  // The frame's own counts, off its statistics, which the rows are held to.
  struct Device {
    u32 built = 0;         // `RtStats::built`
    u32 wanted = 0;        // `RtStats::wanted`
    u32 cache_built = 0;   // structures built into the cache this frame
    u32 cache_misses = 0;  // keys the cache had to find a slot for
    u32 blocks = 0;        // `Stats::deform_entries`
    u32 vertices = 0;      // `Stats::deform_vertices`
  };

  void begin_frame() noexcept;
  // `cluster_vertices` is read when the entry has a block.
  void add(const ChainEntry& entry, bool caster, bool block, u32 cluster_vertices) noexcept;
  // Folds the frame. It **agrees** when the entries counted as built, with the cache's misses that
  // found no slot (which the frame builds itself, a structure a key; R114), are the structures the
  // frame wanted — wanted and not built, because a frame past its capacity drops whole instances
  // this side cannot name.
  void end_frame(const Device& device) noexcept;

  u64 frames() const noexcept { return frames_; }
  u64 frames_agreeing() const noexcept { return agreeing_; }
  // Summed over the frames, and the most in one.
  u64 sum(Mover mover, u32 rank, Column column) const noexcept;
  u32 most(Mover mover, u32 rank, Column column) const noexcept;
  // `flora.built`: null before a frame is folded; then the totals and a row per mover and rank that
  // held an entry, every count a mean a frame beside the most one frame held.
  JsonValue summary() const;

 private:
  static constexpr u32 k_cells = k_movers * k_ranks;
  static u32 cell(Mover mover, u32 rank) noexcept;
  u32 frame_[k_cells][k_columns] = {};
  u64 sum_[k_cells][k_columns] = {};
  u32 most_[k_cells][k_columns] = {};
  u32 total_most_[k_columns] = {};  // the most over every row together
  u32 built_most_ = 0;              // drawn and casters' together
  Device device_most_;
  u64 device_built_ = 0;
  u64 device_wanted_ = 0;
  u64 device_cache_built_ = 0;
  u64 device_cache_overflow_ = 0;
  u64 device_blocks_ = 0;
  u64 device_vertices_ = 0;
  u64 frames_ = 0;
  u64 agreeing_ = 0;
};

}  // namespace engine::renderer
