#pragma once

// **Tiles that wake and retire** (roadmap W253; ADR-0083 decisions 3, 4, 5 and 7; ADR-0081
// decisions 11 and 12; docs/experiments/water-tiles.md): an area's cells tiled 64 a side on the
// world's grid, each tile's pages made when it first wakes, the awake tiles stepped together by the
// reference's arithmetic (`water_state::Solver`, in double) with one length a sub-step, two awake
// tiles exchanging across their seam through a one-cell halo of each other's cells, a tile beside a
// sleeping one meeting the baked answer through W251's edges, and the decisions that wake and
// retire tiles: an observer of the simulation within range (distance with hysteresis, never the
// camera), an event that touches a tile, and the reduction every `k_check_ticks` ticks (need and
// settling), labelled with the tick T it read and applied at T + `k_check_ticks`.
//
// This is the reference the card's tiles are held to (the card's form is a later step of W253): a
// CPU object with no device, used by the cases. Nothing here is drawn (W254).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <memory>
#include <span>
#include <string>

namespace engine::water_live {

/// A tile's side in cells, on the world's grid of cells (ADR-0083 decision 3; W253).
inline constexpr u32 k_tile_cells = 64;
/// The reduction's period in ticks: a decision read at tick T is applied at T + this (decision 3).
inline constexpr u64 k_check_ticks = 30;
/// The margin a need is looked for within, in metres from a seam at a world rate of 1: a front at
/// up to 4 m/s crosses 4 m between entering the band and the wake (two periods of 0.5 s). The
/// margin is this times the world rate the tick ran at (ADR-0083's acceptance note: W253 builds the
/// margin times the rate, not checks spaced in state time), in the area's cells rounded up (16 at
/// 0.25 m cells), at most the tile's own extent.
inline constexpr f64 k_need_margin_m = 4.0;
/// W176's bound, carried to a stream (decision 5): |eta_live - eta_baked| <= max(k_settle_fraction
/// * E, k_settle_floor_m), E the head the level answers to, here the baked depth over the cell's
/// bed.
inline constexpr f64 k_settle_fraction = 0.05;
inline constexpr f64 k_settle_floor_m = 1e-3;

/// An observer of the simulation (ADR-0010's observer set; engine-view's walker's body), a world
/// position in the plane. Never the render camera.
struct TileObserver {
  f64 x = 0.0;
  f64 z = 0.0;
};

/// An event's footprint in the world's plane: a tile it touches wakes at the event's own tick.
struct TileEvent {
  f64 x0 = 0.0;
  f64 z0 = 0.0;
  f64 x1 = 0.0;
  f64 z1 = 0.0;
};

/// What wakes and holds a tile by distance (ADR-0080 decision 4): an observer within `wake_m` of a
/// tile's rectangle wakes it; it stays held while one is within `wake_m + hysteresis_m`. W195 sets
/// the range; 64 m is the design's assumed one (ADR-0083, "What it costs").
struct TileRanges {
  f64 wake_m = 64.0;
  f64 hysteresis_m = 16.0;
};

/// Why a tile is awake: the reason that woke it since it last slept, except that an event on a tile
/// an observer woke makes it the event's.
enum class TileWake : u8 { none = 0, observer = 1, event = 2, need = 3 };

/// One tick handed to the tiles: its number, its length in the state's time (1/60 s times the world
/// rate it ran at), that rate, the observers and the events at that tick.
struct TileTick {
  u64 tick = 0;
  f64 length_s = 0.0;
  f64 world_rate = 1.0;
  std::span<const TileObserver> observers;
  std::span<const TileEvent> events;
};

/// None of the types below is kept per element of anything the frame walks, mirrored on the card or
/// laid over bytes on disk (one per area or per tile, on the CPU), so none has a size-table entry.
///
/// The area's account since `create`, m^3, summed in tile order at each sub-step:
///   volume == woken - retired + source - edge_out - seam_out (+ roundoff)
/// except where a halo's end cell stands at a seam or an area edge that is not a wall: there a
/// crossing is counted by two tiles (docs/experiments/water-tiles.md, "Seams").
/// `balance` is what retiring tiles held over the baked answer (live - baked), the ledger's balance
/// ADR-0083 decision 7 spends downstream (not built) and drops at a save.
struct TileAccount {
  f64 woken_m3 = 0.0;    // the baked answer laid by every wake
  f64 retired_m3 = 0.0;  // what every retiring tile held
  f64 balance_m3 = 0.0;  // retiring tiles' live less their baked answer
  f64 source_m3 = 0.0;
  f64 edge_out_m3 = 0.0;  // out through the area's own edges (in counts negative)
  f64 seam_out_m3 = 0.0;  // out through seams with sleeping tiles (in counts negative)
  // The same by side (EdgeSide's order), each sub-step's net through a tile's side counted as out
  // or in, so a stream that runs through a tile shows on both of its sides.
  f64 seam_in_by_side_m3[4] = {};
  f64 seam_out_by_side_m3[4] = {};
  f64 roundoff_m3 = 0.0;
  u64 substeps = 0;
  u64 wakes = 0;
  u64 retires = 0;
  u64 wakes_by[4] = {};  // TileWake's order
  u64 retires_settled = 0;
  u64 retires_unheld = 0;
  u64 retries = 0;  // sub-steps taken again because a tile's ghosts were faster than the cells
};

/// One tile's place in the area, in the area's cells (a tile at the area's edge may be partial).
struct TileRect {
  u32 x0 = 0;
  u32 y0 = 0;
  u32 nx = 0;
  u32 ny = 0;
};

/// The edges a tile's grid meets, and what each imposes (W251's kinds), in `EdgeSide` order. A side
/// that faces an awake tile is a halo; its `kind` is then the halo's outer wall and nothing crosses
/// it that the account reads.
struct TileEdges {
  water_state::Edges edges{};
  bool halo[4] = {};
  bool area_edge[4] = {};
  f64 discharge_m3s[4] = {};
  f64 level_datum_m[4] = {};  // a stage edge's level over the area's datum
};

class TiledArea {
 public:
  TiledArea() = default;
  ~TiledArea();
  TiledArea(const TiledArea&) = delete;
  TiledArea& operator=(const TiledArea&) = delete;

  /// The area from a domain as the host made it (`domain_from_block`, `mixed_domain`): its grid,
  /// its bed, its Manning's n, its edges and their values, its sources; its water at tick 0 is the
  /// baked answer every tile wakes from and retires to. Every tile sleeps. False, with a sentence,
  /// for an empty grid or a corner that is not on the world's grid of its cells.
  bool create(const DomainDesc& desc, const TileRanges& ranges, std::string* error);

  u32 tiles_x() const noexcept { return tiles_x_; }
  u32 tiles_y() const noexcept { return tiles_y_; }
  u32 tile_count() const noexcept { return tiles_x_ * tiles_y_; }
  TileRect rect(u32 tile) const noexcept;
  bool awake(u32 tile) const noexcept { return tiles_[tile].awake; }
  TileWake woken_by(u32 tile) const noexcept { return tiles_[tile].reason; }
  u32 awake_count() const noexcept;
  /// Tiles that have had pages made (pages are kept once made: a wake after a retirement makes
  /// none).
  u32 pages_made() const noexcept { return pages_made_; }
  /// The bytes of one tile's pages in this reference (three planes of doubles), and in the card's
  /// form (two copies of four float planes, the bed and the tile's records: `card_tile_bytes`).
  u64 page_bytes() const noexcept;
  static u64 card_tile_bytes() noexcept;

  /// Wakes a tile from the baked answer (makes its pages the first time), counted under `reason`.
  /// A tile already awake is left as it is.
  void wake(u32 tile, TileWake reason);
  /// Retires a tile to the baked answer: what it held less the baked answer goes to the balance.
  void retire(u32 tile, bool settled);

  /// **The one function that hands a tile its edges' kinds** (W253; roadmap W305 replaces the one
  /// kind a side with a kind per border cell here and nowhere else). A side on the area's edge
  /// takes the area's kind (a flux edge its share of the discharge, the baked answer's across the
  /// tile's own cells, outflow-only where that is dry); a side facing an awake tile is a halo; a
  /// side facing a sleeping tile is W251's edge with the baked answer outside it (decision 4):
  /// outflow-only where the baked answer is dry along the seam, a flux edge of its discharge where
  /// it runs in, a stage edge at its mean level where it runs out subcritical, the copying edge
  /// where it runs out supercritical.
  TileEdges tile_edges(u32 tile) const;

  /// One tick: the decisions due at it (read at tick - `k_check_ticks`), the events, the observers,
  /// the step over the tick's length, and at a tick that is a multiple of `k_check_ticks` the
  /// reduction whose decisions are applied at tick + `k_check_ticks`.
  void tick(const TileTick& t);

  /// The awake tiles stepped by `duration_s` of state time, every sub-step one length for all.
  u64 advance(f64 duration_s);

  /// A cell's live depth and momenta (the baked answer where its tile sleeps), the area's indexing.
  f64 depth(u32 x, u32 y) const noexcept;
  f64 momentum_x(u32 x, u32 y) const noexcept;
  f64 momentum_y(u32 x, u32 y) const noexcept;
  /// A tile's live depth, writable: the cases disturb a woken tile through it.
  std::span<f64> page_depth(u32 tile) noexcept;
  /// Water in the awake tiles, m^3, summed in tile order then index order.
  f64 volume_m3() const noexcept;
  const TileAccount& account() const noexcept { return account_; }
  /// The decisions read at a check and not yet applied.
  u32 pending() const noexcept { return static_cast<u32>(pending_.size()); }
  /// The cells a need is looked for within at `world_rate`.
  u32 need_margin(f64 world_rate) const noexcept;

 private:
  struct Tile {
    bool awake = false;
    bool dirty = true;  // its grid must be made again (its neighbours changed)
    TileWake reason = TileWake::none;
    bool held = false;  // an observer is within the hold range at the last tick
    bool settled_run = false;
    u64 settled_since = 0;
    u64 disturbed_at = 0;   // the tick of its last wake or event: a settled run begins after it
    Vector<f64> h, hu, hv;  // the pages: own cells, the tile's row-major order
    std::unique_ptr<water_state::Solver> grid;
    TileEdges edges;
    Vector<f64> bed, manning, source;  // the grid's inputs, halo included
    u32 gx0 = 0, gy0 = 0;              // the grid's corner in the area's cells (halo included)
  };
  struct Decision {
    u64 apply_at = 0;
    u32 tile = 0;
    bool wake = false;  // false: retire, settled
  };

  u32 tile_of(u32 x, u32 y) const noexcept {
    return (y + off_y_) / k_tile_cells * tiles_x_ + (x + off_x_) / k_tile_cells;
  }
  i32 neighbour(u32 tile, u32 side) const noexcept;
  f64 bound_at(u32 i) const noexcept;
  f64 tile_distance(u32 tile, const TileObserver& o) const noexcept;
  bool tile_touches(u32 tile, const TileEvent& e) const noexcept;
  void make_grid(u32 tile);
  void load_grid(u32 tile);
  void check(const TileTick& t);
  f64 substep(f64 max_dt);

  DomainDesc desc_;
  TileRanges ranges_;
  u32 nx_ = 0, ny_ = 0;
  u32 off_x_ = 0, off_y_ = 0;  // the area's corner within its first tile, cells
  u32 tiles_x_ = 0, tiles_y_ = 0;
  Vector<Tile> tiles_;
  // At most a wake and a settle a tile between two checks; reserved at `create` (W336).
  Vector<Decision> pending_;
  // The check's readings, a tile each, made at `create` and refilled by every check, so a steady
  // tick allocates nothing (W336; renderer.md, "The frame loop allocates nothing").
  Vector<u8> check_within_;
  Vector<u8> check_needed_;
  Vector<f64> check_speeds_;
  TileAccount account_;
  u32 pages_made_ = 0;
  u64 now_ = 0;  // the tick `tick` is at, which a wake records
};

}  // namespace engine::water_live
