#pragma once

// **The tiles' table, the host's half** (roadmap W253; docs/experiments/water-tiles.md, "The card's
// table"; ADR-0083 decision 3, ADR-0081 decisions 6, 11 and 12): which tiles of an area are awake,
// what wakes and retires one, and the changes each tick makes on the card. The rules are
// `TiledArea`'s (tiles.h), taken from what a check read back (`TileReading`) in place of the cells.
//
// Plain memory: no device is named here, and every rule of the table is held without one
// (tests/tile_table_tests.cpp). device_tiles.h puts it on the card.
//
// **A decision keeps its tick.** A check reads the tiles at tick T and its record says T; what it
// decides is applied at the first tick decided at or after T + `k_check_ticks`. One that comes back
// after that tick was decided is late: it is applied at the next tick decided, behind every
// decision of an earlier check, and counted.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/tiles.h>

#include <span>
#include <string>

namespace engine::water_live {

/// A page's planes, in floats from its address: two copies of `k_state_planes`, the bed, Manning's
/// n, the source, the step's records (16 of 32 bytes), and behind what `TiledArea::card_tile_bytes`
/// counts, the baked depth and momenta a wake lays and a check reads against. A row is
/// `k_tile_cells` long whatever the tile's rectangle. shaders/water_tiles.slang has the same.
inline constexpr u32 k_page_plane = k_tile_cells * k_tile_cells;
inline constexpr u32 k_page_copy = k_state_planes * k_page_plane;
inline constexpr u32 k_page_bed = 2 * k_page_copy;
inline constexpr u32 k_page_records = k_page_bed + 3 * k_page_plane;
inline constexpr u32 k_page_baked = k_page_records + 16 * 8;
inline constexpr u64 k_tile_page_bytes = u64{k_page_baked + 3 * k_page_plane} * sizeof(f32);

/// One tile of the card's table (`TileEntry` in shaders/water_tiles.slang), zero until its first
/// change. Pinned in tests/size_table.cpp, as the two below are.
struct TileEntry {
  u64 page = 0;  // its page's address; kept when it retires
  u32 nx = 0;
  u32 ny = 0;
  u32 awake = 0;
  u32 copy = 0;  // which of the page's two copies holds the state
  u32 tick_lo = 0;
  u32 tick_hi = 0;  // the tick of its last change
};

enum class TileChangeKind : u32 { retire = 0, wake = 1 };

/// One tile's change at one tick, as the apply pass reads it. `page` is the card's to fill.
struct TileChange {
  u64 page = 0;
  u32 tile = 0;
  TileChangeKind kind = TileChangeKind::retire;
  u32 nx = 0;
  u32 ny = 0;
  u32 tick_lo = 0;
  u32 tick_hi = 0;
};

/// `TileReading::flags`: bits 0 to 3 that the neighbour across that side (`EdgeSide`'s order) is
/// needed; a wet cell stands outside the bound; the record was written; its tile slept on the card.
inline constexpr u32 k_reading_outside = 16;
inline constexpr u32 k_reading_read = 32;
inline constexpr u32 k_reading_asleep = 64;

/// What a check read of one tile. No rule uses `most_over_m` or `wet_cells`: they are for a reader.
struct TileReading {
  u32 tile = 0;
  u32 tick_lo = 0;
  u32 tick_hi = 0;
  u32 flags = 0;
  f32 speed_x = 0.0f;  // the fastest |u| + sqrt(g h), live or baked, and |v| + sqrt(g h)
  f32 speed_y = 0.0f;
  f32 most_over_m = 0.0f;  // the largest |live - baked| over the wet cells
  u32 wet_cells = 0;       // wet live or baked
};

/// The checks one recording holds: `k_owed_capacity` ticks in a row hold at most three multiples of
/// `k_check_ticks`. A recording whose ticks have gaps could hold more, and skips them, counted.
inline constexpr u32 k_recording_checks = 3;
static_assert((k_owed_capacity + k_check_ticks - 1) / k_check_ticks <= k_recording_checks);

/// A check a recording makes, and the tiles it reads: those awake at its tick, a range of
/// `check_tiles()`.
struct TileCheck {
  u64 tick = 0;
  f64 world_rate = 1.0;
  u32 margin = 0;  // cells from a side a need is looked for within, at that rate
  u32 first = 0;
  u32 count = 0;
};

/// A tick to decide: its number, the rate it runs at and the events at it.
struct TileDue {
  u64 tick = 0;
  f64 length_s = 0.0;
  f64 world_rate = 1.0;
  std::span<const TileEvent> events;
};

/// A decided tick: its changes, a range of `changes()`, and its check, an index into `checks()` or
/// -1.
struct TileTickPlan {
  u64 tick = 0;
  f64 length_s = 0.0;
  u32 first_change = 0;
  u32 change_count = 0;
  i32 check = -1;
};

/// Makes a tile's page at its first wake; false refuses the wake (ADR-0081 decision 12).
struct TilePageGrower {
  bool (*grow)(void* context, u32 tile) = nullptr;  // null: every page can be made
  void* context = nullptr;
};

/// None of the types below is mirrored on the card or kept per element of anything a frame walks.
struct TileTableStats {
  u64 wakes = 0;
  u64 wakes_by_event = 0;
  u64 wakes_by_need = 0;
  u64 wakes_refused = 0;  // tiles whose page was refused, each once
  u64 retires = 0;
  u64 checks_read = 0;
  u64 checks_refused = 0;  // a record that was not this check's, or older than one already read
  u64 checks_skipped = 0;  // past `k_recording_checks` in one recording
  u64 late = 0;            // decisions applied after the tick they were read for
  u64 most_late_ticks = 0;
};

class TileTable {
 public:
  /// The tiles of a domain's grid, all asleep. False, with a sentence, for what `TiledArea::create`
  /// refuses of the grid.
  bool create(const DomainDesc& desc, std::string* error);

  u32 tile_count() const noexcept { return tiles_x_ * tiles_y_; }
  u32 tiles_x() const noexcept { return tiles_x_; }
  u32 tiles_y() const noexcept { return tiles_y_; }
  TileRect rect(u32 tile) const noexcept;
  bool awake(u32 tile) const noexcept { return tiles_[tile].awake; }
  u32 awake_count() const noexcept { return awake_count_; }
  u32 need_margin(f64 world_rate) const noexcept;
  /// Decisions read and not yet applied.
  u32 pending() const noexcept { return pending_.size(); }
  const TileTableStats& stats() const noexcept { return stats_; }

  /// Forgets the last recording's ticks: its recording was committed, or there is none.
  void begin_recording() noexcept;
  /// Decides one tick, behind every tick decided before it: the decisions due, in the order of the
  /// checks that made them, then the events. A steady tick allocates nothing.
  void decide(const TileDue& due, const TilePageGrower& pages = {});

  // The recording's ticks, their changes, their checks and the tiles those read.
  std::span<const TileTickPlan> ticks() const noexcept { return {ticks_.data(), ticks_.size()}; }
  std::span<const TileChange> changes() const noexcept {
    return {changes_.data(), changes_.size()};
  }
  std::span<const TileCheck> checks() const noexcept { return {checks_.data(), checks_.size()}; }
  std::span<const u32> check_tiles() const noexcept {
    return {check_tiles_.data(), check_tiles_.size()};
  }

  /// What a check read, a record a tile of `tiles` in its order, turned into needs and settles.
  /// False, deciding nothing and counting it, for a record of another tile or tick, one whose tile
  /// slept on the card, or a check no newer than the last one read.
  bool fold(const TileCheck& check, std::span<const u32> tiles,
            std::span<const TileReading> readings);

 private:
  struct Tile {
    bool awake = false;
    bool page = false;     // made; kept when the tile retires
    bool refused = false;  // its page was refused: never asked for again
    bool settled_run = false;
    bool wake_queued = false;
    bool settle_queued = false;
    u64 settled_since = 0;
    u64 disturbed_at = 0;  // the tick of its last wake or event: a settled run begins after it
  };
  struct Decision {
    u64 apply_at = 0;
    u32 tile = 0;
    bool wake = false;  // false: retire, settled
  };

  i32 neighbour(u32 tile, u32 side) const noexcept;
  bool touches(u32 tile, const TileEvent& e) const noexcept;
  void wake(u32 tile, TileWake reason, u64 tick, const TilePageGrower& pages);
  void retire(u32 tile, u64 tick);
  void end_run(u32 tile) noexcept;
  TileChange change(u32 tile, TileChangeKind kind, u64 tick) const noexcept;

  f64 cell_m_ = 0.0;
  f64 origin_x_ = 0.0, origin_z_ = 0.0;
  u32 nx_ = 0, ny_ = 0;
  u32 off_x_ = 0, off_y_ = 0;
  u32 tiles_x_ = 0, tiles_y_ = 0;
  u32 awake_count_ = 0;
  bool folded_any_ = false;
  u64 last_folded_ = 0;
  u32 tick_first_change_ = 0;  // the tick being decided's, for a tile that retires and wakes in it
  Vector<Tile> tiles_;
  // Made at `create` and refilled. At most a wake and a settle wait for a tile (its two flags), and
  // a recording changes a tile at most twice: a settle needs a check read since the wake.
  Vector<Decision> pending_;
  Vector<TileTickPlan> ticks_;
  Vector<TileChange> changes_;
  Vector<TileCheck> checks_;
  Vector<u32> check_tiles_;
  Vector<u8> read_, needed_;  // a check's: the tiles it read, those a neighbour needs
  TileTableStats stats_;
};

/// What the reduction reads of a page in single precision, `tiles_reduce` (water_tiles.slang)
/// operand for operand, for a page of `k_tile_page_bytes` laid as the card's.
TileReading read_tile(std::span<const f32> page, const TileEntry& entry, u32 tile, u64 tick,
                      u32 margin) noexcept;

/// A tile's bed, Manning's n and source (`k_page_bed` on), and its baked depth and momenta
/// (`k_page_baked` on), as its page holds them: `k_page_plane` floats a plane, three planes each,
/// zero past the tile's rectangle.
void lay_tile_inputs(const DomainDesc& desc, const TileRect& rect, std::span<f32> ground,
                     std::span<f32> baked) noexcept;

}  // namespace engine::water_live
