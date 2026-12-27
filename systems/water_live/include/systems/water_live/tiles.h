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
#include <domain/water_state/fall_link.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/tile_levels.h>
#include <systems/water_live/tile_rates.h>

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
/// tile's rectangle wakes it; it stays held while one is within `wake_m + hysteresis_m`. 64 m is
/// the design's assumed range (ADR-0083, "What it costs").
struct TileRanges {
  f64 wake_m = 64.0;
  f64 hysteresis_m = 16.0;
  /// W195 (docs/experiments/water-nested-tiles.md): an awake tile whose nearest observer is past
  /// `coarse_m + hysteresis_m` steps at twice the cell, and at the cell again once one is within
  /// `coarse_m`. 0: no tile does.
  f64 coarse_m = 0.0;
  /// W405: a tile steps at twice the cell only while no coarse cell of its ground rises more than
  /// this over the lowest of its four fine cells (`water_state::coarse_rise`). So a coarse tile
  /// holds water at most this over where its fine cells would, and passes it at most three times
  /// this under their crests.
  f64 coarse_rise_m = 0.05;
  /// W436 (docs/experiments/water-tiles.md, "A tile nobody observes"): the most ticks that one step
  /// of a tile the caller calls unobserved may span. It spans fewer where the water allows no more.
  /// 1: every awake tile takes every sub-step.
  u32 slow_ticks = 1;
};

/// The ranges as the tunables `water_live.tiles.wake_m`, `.hysteresis_m`, `.coarse_m`,
/// `.coarse_rise_m` and `.slow_ticks` hold them now (W195, W405, W436). A host reads them once, for
/// `TiledArea::create`, and never inside a step.
TileRanges tile_ranges() noexcept;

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
  /// W436: a byte a tile, not 0 for a tile nobody observes; a tile past its end is observed. The
  /// caller's to say, from the simulation's own observers and never from a camera, so that the same
  /// ticks step the same way again. Read only where `TileRanges::slow_ticks` is over 1.
  std::span<const u8> unobserved{};
};

/// None of the types below is kept per element of anything the frame walks, mirrored on the card or
/// laid over bytes on disk (one per area or per tile, on the CPU), so none has a size-table entry.
///
/// The area's account since `create`, m^3, summed in tile order at each sub-step:
///   volume == woken - retired + source - edge_out - seam_out (+ roundoff)
/// While slow tiles are behind (W436) the water on its way to them counts with the volume
/// (`TiledArea::crossing_m3`); what their own edges and sources pass is counted as they step.
/// A crossing is counted by the tile whose cell it leaves or enters and by no other: a halo's end
/// cells are walls in the grid that borrows them (W378; docs/experiments/water-tiles.md, "Seams").
/// `balance` is what retiring tiles held over the baked answer (live - baked), the ledger's balance
/// ADR-0083 decision 7 spends downstream (not built) and drops at a save.
struct TileAccount {
  f64 woken_m3 = 0.0;    // the baked answer laid by every wake
  f64 retired_m3 = 0.0;  // what every retiring tile held
  f64 balance_m3 = 0.0;  // retiring tiles' live less their baked answer
  f64 source_m3 = 0.0;
  f64 edge_out_m3 = 0.0;  // out through the area's own edges (in counts negative)
  f64 seam_out_m3 = 0.0;  // out through seams with sleeping tiles (in counts negative)
  // The same by side (EdgeSide's order), each sub-step's net through a run of a tile's side counted
  // as out or in, so a stream that runs through a tile shows on both of its sides, and one that
  // turns back over the side it came in by shows as both on that one (W381).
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
  // W195: the awake tiles' own cells summed over the sub-steps, a coarse tile's at twice the cell
  // (what coarse tiles save, a count and no time); tiles taken coarse, and taken fine again.
  u64 cell_steps = 0;
  u64 coarsened = 0;
  u64 refined = 0;
  // W436: the steps the slow tiles took, all of them in one each, and the sub-steps those spanned
  // (`cell_steps` counts a slow tile's cells once a run); tiles made slow, and stepped with the
  // rest again.
  u64 runs = 0;
  u64 run_substeps = 0;
  u64 slowed = 0;
  u64 resumed = 0;
};

/// One tile's place in the area, in the area's cells (a tile at the area's edge may be partial).
struct TileRect {
  u32 x0 = 0;
  u32 y0 = 0;
  u32 nx = 0;
  u32 ny = 0;
};

/// A run of a seam's border cells that meet the baked answer through one kind of edge (W381).
struct SeamRun {
  water_state::Edge kind = water_state::Edge::outflow;
  u32 cells = 0;            // the tile's own: the area's, or twice as wide for a coarse tile
  f64 discharge_m3s = 0.0;  // a flux run's, into the tile: the baked momenta summed over it
  f64 level_datum_m = 0.0;  // a stage run's: the mean of its wet cells', over the area's datum
};

/// The edges a tile's grid meets, and what each imposes (W251's kinds), in `EdgeSide` order. A side
/// is one of three: the area's own edge, with one kind and one value; a halo, facing an awake tile,
/// whose outer wall nothing crosses that the account reads; or a seam, facing a sleeping one, whose
/// kinds are its runs. All of it is over the tile's own cells, not those of a halo at a side's ends
/// (W378).
struct TileEdges {
  water_state::Edges edges{};  // an area's edge its kind; a wall, not read as one, at the others
  bool halo[4] = {};
  bool area_edge[4] = {};
  f64 discharge_m3s[4] = {};  // the area's flux edge: what its awake tiles share (W379)
  f64 level_datum_m[4] = {};  // the area's stage edge: its level over the area's datum
  /// A seam's runs from the side's low end, adding up to the side; empty on every other side.
  Vector<SeamRun> seam[4];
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

  /// **The one function that hands a tile its edges' kinds** (W253). It allocates a seam's runs, so
  /// it is called as a grid is made and not by a step. A side on the area's edge
  /// takes the area's kind. An area's flux edge brings in the discharge the area declares: a
  /// sleeping tile's part of it stays the baked answer's (its inflow across the tile's cells
  /// against the whole edge's, W380), and the awake tiles share the rest by the live conveyance of
  /// all their cells of the edge (W379), so each is handed that rest whole; outflow-only where the
  /// sleeping tiles keep it all. A side facing an awake tile is a halo; a side facing a
  /// sleeping tile is W251's edge with the baked answer outside it (decision 4), read a border cell
  /// at a time and joined into runs (W381): outflow-only where the baked answer is dry, a flux edge
  /// of its discharge where it runs in, a stage edge at its level where it stands or runs out
  /// subcritical (a run's cells within k_settle_floor_m of one level), the copying edge where it
  /// runs out supercritical.
  TileEdges tile_edges(u32 tile) const;

  /// One tick: the decisions due at it (read at tick - `k_check_ticks`), the events, the observers,
  /// the step over the tick's length, and at a tick that is a multiple of `k_check_ticks` the
  /// reduction whose decisions are applied at tick + `k_check_ticks`.
  void tick(const TileTick& t);
  /// The same tick in its two halves, for an area a fall joins to another (W255, live_fall.h):
  /// begin_tick is everything before the step (the decisions, the events, the observers), and
  /// finish_tick the step and the reduction. Between them the falls read which ends are awake and
  /// land their water. tick() is the two in a row.
  void begin_tick(const TileTick& t);
  void finish_tick(const TileTick& t);

  // ---- a fall's two ends (W255; live_fall.h joins them) ----

  /// Falls land in this area: makes the planes their water and momentum are laid in. Called before
  /// the first tick; an area no fall lands in keeps none and steps the arithmetic it stepped.
  void accept_feet();
  /// A fall leaves over all of the area's own edge on `side` and reads there, every tick, what
  /// `lip_out_m3` says: no tile on that edge is slow from here on (W436, `can_slow`).
  void accept_lip(u32 side);
  /// Lands `foot` (its cells in the area's own index) in the coming finish_tick, a rate over
  /// `tick_s`. Feet that share a cell must be landed in one order (tick_falls takes them by id). A
  /// cell whose tile sleeps takes nothing: `asleep_share` says how much of a foot that is. False,
  /// landing nothing, for what add_foot_momentum refuses or an area that accepts no feet.
  bool land(const water_state::Foot& foot, f64 tick_s);
  /// The toe's branch of a foot just landed (W377; water_state::add_foot_toe), its push behind
  /// each cell from `behind_m`. False, adding nothing, for what that refuses.
  bool land_toe(const water_state::Foot& foot, const water_state::FootWall& wall,
                std::span<const f64> behind_m, f64 tick_s);
  /// The share of `cells` whose tiles sleep, 0 to 1.
  f64 asleep_share(std::span<const u32> cells) const noexcept;
  /// Net out through the area's own edge on `side` by tile `tile` in the last finish_tick, m^3; 0
  /// for a tile that slept or has no such edge.
  f64 lip_out_m3(u32 tile, u32 side) const noexcept { return tiles_[tile].side_out_m3[side]; }
  /// The baked answer's discharge out through that edge of the tile, m^3/s (in counts negative).
  f64 baked_out_m3s(u32 tile, u32 side) const noexcept;
  /// Whether the tile has cells on the area's own edge on `side`.
  bool on_edge(u32 tile, u32 side) const noexcept { return neighbour(tile, side) < 0; }
  /// The tile of the area's cell `cell` (y * nx + x).
  u32 tile_of_cell(u32 cell) const noexcept { return tile_of(cell % nx_, cell / nx_); }
  /// A need read at tick `tick` by something other than the reduction (a fall over a sleeping
  /// foot): the tile wakes at tick + `k_check_ticks`, as the reduction's own needs do.
  void need(u32 tile, u64 tick);
  /// The tile does not retire at the next begin_tick, settled or not, whichever of several falls
  /// asks: a hold lasts a tick, so a fall asks again each one (the policy that wakes a fall's two
  /// ends together holds the foot while its lip is awake).
  void hold_linked(u32 tile) noexcept { tiles_[tile].linked = true; }
  const DomainDesc& desc() const noexcept { return desc_; }

  // ---- a far tile at twice the cell (W195; src/tile_levels.cpp) ----

  /// Whether an awake tile steps at twice the cell.
  bool coarse(u32 tile) const noexcept { return tiles_[tile].coarse; }
  u32 coarse_count() const noexcept { return coarse_count_; }
  /// Whether a tile may: its cells pair up from the world's grid (a tile the area's edge cuts at an
  /// odd cell stays fine), its ground allows it (`ground_keeps_fine`), and no fall lands in the
  /// area (a foot is laid on fine cells, and the toe's branch reads the depth behind it from them,
  /// W377).
  bool can_coarsen(u32 tile) const noexcept;
  /// The greatest rise of the tile's ground over one coarse cell, m (`water_state::coarse_rise`;
  /// W405). 0 for a tile whose cells do not pair up: it has no coarse cells. Read from the bed the
  /// first time the tile is asked to coarsen, and kept: an area's bed does not change.
  f64 coarse_rise_m(u32 tile) const noexcept;
  /// Whether that is over `TileRanges::coarse_rise_m`, so that the tile stays fine at any distance.
  bool ground_keeps_fine(u32 tile) const noexcept;
  /// The area's tiles the ground keeps fine, awake or not. It reads the bed of every tile not yet
  /// asked: for a report, never a tick.
  u32 ground_fine_count() const noexcept;
  /// The awake tiles past the coarse range at the last tick that the ground alone kept fine: what
  /// the range did not save there. 0 with the range off.
  u32 kept_fine_count() const noexcept { return kept_fine_count_; }
  /// Takes an awake tile to twice the cell, or back, its water and momentum kept
  /// (water_state::coarsen, refine). begin_tick does this by TileRanges::coarse_m; the cases do it
  /// by hand. It allocates, as a wake does. False, changing nothing, for a sleeping tile or one
  /// that may not.
  bool set_coarse(u32 tile, bool to_coarse);

  // ---- a tile nobody observes, at a longer interval (W436; src/tile_rates.cpp) ----

  /// Whether an awake tile is slow: it takes one step over a **run** of the others' sub-steps, and
  /// stands behind them until the run closes.
  bool slow(u32 tile) const noexcept { return tiles_[tile].slow; }
  u32 slow_count() const noexcept { return slow_count_; }
  /// The awake tiles the last tick called unobserved that may not be slow, and so took every
  /// sub-step: what the setting did not save there. 0 with the setting off.
  u32 kept_fast_count() const noexcept { return kept_fast_count_; }
  /// Whether a tile may: awake, at the area's own cell and beside no coarse tile, two cells or more
  /// each way, on no edge of the area but a wall or an outflow-only bank (the ends of a reach pass
  /// what others read a tick) and on no fall's lip, in an area no fall lands in, and with
  /// `TileRanges::slow_ticks` over 1.
  bool can_slow(u32 tile) const noexcept;
  /// Makes a tile slow, or steps it with the rest again; an open run is closed first. begin_tick
  /// does this by TileTick::unobserved; the cases do it by hand. It allocates, as a wake does.
  /// False, changing nothing, for a tile that may not be slow.
  bool set_slow(u32 tile, bool to_slow);
  /// How far the slow tiles stand behind the others, s of state time: 0 with no run open. What
  /// reads a slow tile's cells reads them as they stood that long ago.
  f64 behind_s() const noexcept { return owed_s_; }
  /// The water that has crossed into the slow tiles from the others in the open run and is not in
  /// their cells yet, m^3 (out counts negative); 0 with no run open.
  f64 crossing_m3() const noexcept;
  /// Closes an open run: every tile stands at one time after it. A check, a wake, a retirement, a
  /// change of level or of rate and `page_depth`, which is a write, do this first. **Nothing that
  /// only reads calls it**: when a run closes would then depend on who looked, and the bytes with
  /// it. A reader takes the cells as they stand, `behind_s` and `crossing_m3` old.
  void catch_up() {
    if (owed_s_ > 0.0) close_run();
  }

  /// The awake tiles stepped by `duration_s` of state time, every sub-step one length for all; a
  /// tick, to the count a slow tile's run is held to.
  u64 advance(f64 duration_s);

  /// A cell's live depth and momenta (the baked answer where its tile sleeps, a slow tile's up to
  /// `behind_s` old), the area's indexing.
  f64 depth(u32 x, u32 y) const noexcept;
  f64 momentum_x(u32 x, u32 y) const noexcept;
  f64 momentum_y(u32 x, u32 y) const noexcept;
  /// A tile's live depth, writable: the cases disturb a woken tile through it. Not a coarse tile's,
  /// whose pages are laid from its own cells after every step (W195): disturb it fine. An open run
  /// of the slow tiles is closed first (W436), so what is written is of this tick.
  std::span<f64> page_depth(u32 tile);
  /// Water in the awake tiles' cells, m^3, summed in tile order then index order. With slow tiles
  /// behind, `crossing_m3` is the rest.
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
    // A seam's values a run of its grid's list (W316, W381), 0 at a halo's end; empty elsewhere.
    Vector<f64> run_discharge_m3s[4], run_level_m[4];
    Vector<f64> bed, manning, source;  // the grid's inputs, halo included
    u32 gx0 = 0, gy0 = 0;              // the grid's corner in the area's cells (halo included)
    // A fall's ends (W255): held awake by its link's policy; the feet's water and momentum, the
    // grid's cells (empty in an area no fall lands in); and what crossed each of the area's own
    // edges this tick.
    bool linked = false;
    Vector<f64> land, push_x, push_y;
    f64 side_out_m3[4] = {};
    // W195: stepping at twice the cell, from `twice` (kept once made, as the pages are).
    bool coarse = false;
    std::unique_ptr<CoarseTile> twice;
    f64 rise_m = -1.0;  // coarse_rise_m, once read (W405); under 0: not yet
    // W436: one step over a run, and what crosses its seams meanwhile (kept once made).
    bool slow = false;
    std::unique_ptr<SlowSeams> seams;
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
  /// The part of the declared discharge that the awake tiles on the area's flux edge on `side`
  /// bring in together, `tile` counted as awake, 0 to 1: all but the sleeping tiles' parts (W380).
  f64 awake_flux_part(u32 tile, u32 side) const noexcept;
  /// The live conveyance of those tiles' cells of the edge, and their count (W379), in the area's
  /// own cells: one at twice the cell counts for two. Nothing for fewer than two awake tiles.
  water_state::EdgeWhole awake_conveyance(u32 side) const noexcept;
  void flux_sharers_changed(u32 tile) noexcept;
  f64 bound_at(u32 i) const noexcept;
  f64 tile_distance(u32 tile, const TileObserver& o) const noexcept;
  bool tile_touches(u32 tile, const TileEvent& e) const noexcept;
  /// The baked answer along a seam as runs, in the cells the tile steps (W381).
  void seam_runs(u32 tile, u32 side, Vector<SeamRun>& runs) const;
  /// A grid's edges from the tile's: `ends` says which sides of the grid have a halo cell, `c` has
  /// its size, and `listed` holds the lists `c` names until a Solver has copied them.
  static void list_edges(Tile& t, const u32 (&ends)[4], Vector<water_state::EdgeRun> (&listed)[4],
                         water_state::Config& c);
  static void edge_inputs(const Tile& t, u32 side, water_state::Inputs& in);
  /// A fine tile's inputs, all but an area's flux edge's whole (W379).
  void grid_inputs(const Tile& t, water_state::Inputs& in) const;
  static void fold_speed(f64 h, f64 hu, f64 hv, f64& a, f64& b) noexcept;
  void make_grid(u32 tile);
  void load_grid(u32 tile);
  /// A fine tile's own cells from its grid into its pages.
  void keep_pages(u32 tile);
  /// A tile's grid's account, since its last load, into the area's.
  void count_grid(Tile& t, const water_state::Solver& g);
  void check(const TileTick& t);
  /// The longest sub-step the awake tiles' cells allow, at most `max_dt`.
  f64 awake_length(f64 max_dt) const noexcept;
  f64 substep(f64 max_dt);
  void load_feet();
  // The slow tiles (W436, src/tile_rates.cpp). Each is called only while there is one, or while the
  // interval asks for one.
  bool slow_neighbour(u32 tile, u32 side) const noexcept;
  void set_rates(std::span<const u8> unobserved);
  void make_seams(u32 tile);
  f64 fit_run(f64 dt, f64 max_dt);
  bool open_run();
  void fold_seam_cells() noexcept;
  f64 run_limit() const noexcept;
  void gather_seam(u32 tile, u32 side, f64 dt);
  bool extend_run(f64 dt);
  bool close_run();
  // The coarse tiles (W195, src/tile_levels.cpp). Each is called only while there is one, or while
  // a range asks for one, but make_coarse_grid and keep_coarse, which are called for one.
  bool coarse_neighbour(u32 tile, u32 side) const noexcept;
  bool cells_pair(u32 tile) const noexcept;
  void set_levels(std::span<const TileObserver> observers);
  void lay_coarse(u32 tile);
  void lay_page(u32 tile);
  void lay_pages();
  void lay_coarse_halo(u32 tile, bool beds);
  void make_coarse_grid(u32 tile);
  void load_coarse_grid(u32 tile);
  void gather_faces(u32 tile, u32 side);
  bool step_coarse(std::span<const water_state::EdgeWhole, 4> whole, f64& dt, bool& again);
  void keep_coarse(u32 tile);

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
  // Falls (W255): the coming tick's feet over the area's cells (their water, m/s, and momentum,
  // m^2/s^2), made by accept_feet; whether this tick lands any, and whether the last one did, so
  // that its rates are taken out again.
  bool feet_ = false;
  bool landing_ = false;
  bool landed_before_ = false;
  Vector<f64> land_m_, land_x_, land_y_;
  u32 coarse_count_ = 0;     // awake tiles at twice the cell (W195)
  u32 kept_fine_count_ = 0;  // awake tiles past the range the ground kept fine, last tick (W405)
  // The slow tiles' one run (W436): the state time they owe, 0 with none open; the sub-steps and
  // the ticks in it; the length the slow tiles' own grids allow; and the fastest speeds along x and
  // along y over their cells and over the cells beside them, at every sub-step of the run.
  u32 slow_count_ = 0;
  u32 kept_fast_count_ = 0;  // awake tiles called unobserved that may not be slow, last tick
  bool lip_[4] = {};         // the area's own edges a fall leaves over (accept_lip)
  f64 owed_s_ = 0.0;
  u64 run_substeps_ = 0;
  u32 run_ticks_ = 0;
  f64 run_own_s_ = 0.0;
  f64 run_a_ = 0.0;
  f64 run_b_ = 0.0;
};

}  // namespace engine::water_live
