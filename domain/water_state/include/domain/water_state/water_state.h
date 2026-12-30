#pragma once

// water_state capability (ADR-0027; docs/plan/02-architecture.md §2.8, roadmap W173 and W184).
//
// The shallow-water equations as a finite-volume step on a regular grid, on the CPU, in double:
// the reference every later form of the engine's simulated water (the card's float step, W175,
// and whatever is cut down from it) is held to. It owns one rectangle of cells and their state —
// depth, the two momenta, the ground's store, and a few carried quantities — and steps it over a
// bed the caller hands in at every step. It draws nothing, knows no world position, and depends on
// no renderer, no gfx, no ECS and no other capability. docs/subsystems/water_state.md is the
// contract: the scheme with the paper and equation each part comes from, the state's layout, the
// cases and their bounds.
//
// Scaffolded by tools/new-capability.ps1. The module is additive by construction: nothing under
// core/ or foundation/, the render graph, the scheduler, or another capability is edited to add
// it, and ENGINE_WITH_WATER_STATE=OFF (or ENGINE_MINIMAL=ON) removes it from the build
// entirely. The list is ADR-0027 decision 2; docs/subsystems/water_state.md says why each open box
// is open.
//
//   [-] schema types      none yet: the reference is driven by its cases; a saved state is W173's
//   design
//   [-] scheduler entry   none yet: a caller steps a Solver; which tick phase owns it is the
//   design's
//   [-] render passes     none: the reference draws nothing
//   [-] derived data      none
//   [-] protocol methods  none
//   [-] tunables          none: run-time parameters arrive in Config, filled by whoever owns one
//   [-] LOD policy        none: the reference has one resolution; the water's LOD is W173's design
//   [x] determinism       k_determinism below; the same bytes at any thread count and toolchain
//   [x] zero cost unused  a scene with no Solver allocates and runs nothing (plan 11 §11.10)
//   [x] docs, tests, size table
//   [x] bench             bench/water_state_bench.cpp

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/levels.h>

#include <array>
#include <span>

namespace engine::jobs {
class JobSystem;
}

namespace engine::water_state {

/// Determinism stance (ADR-0010): "hashed". A step is a function of the state's bytes, the
/// inputs' bytes and the step length, the same bytes at any thread count and on MSVC, GCC and
/// Clang: only + - * / and sqrt decide anything, and the few powers the laws need come from
/// core/math/deterministic.h, never from the C library.
inline constexpr const char* k_determinism = "hashed";

/// The most carried quantities a cell holds (foam, suspended sediment, ...). The step moves each by
/// the same mass fluxes and does not know which is which.
inline constexpr u32 k_max_carried = 4;

/// What an edge of the rectangle does (docs/subsystems/water_state.md, "Edges"). Every edge but a
/// wall counts what crosses it, one sum an edge (Ledger::edge_out_m3) and all of them together
/// (Ledger::open_edge_out_m3). The last four are the baked edges a live reach meets the baked
/// answer through (ADR-0083, decision 4; roadmap W229 and W251), each its ghost cell's own rule:
enum class Edge : u8 {
  /// A wall: a ghost mirroring the edge cell with its normal velocity negated; no water passes.
  closed = 0,
  /// Transmissive: a ghost that copies the edge cell, so what the cell carries out leaves. Kept for
  /// a supercritical outflow, which takes no condition from outside; it brings water in from
  /// nothing wherever the edge cell's flow points inward.
  open = 1,
  /// Outflow only (W229): the copying ghost where the edge cell's flow points out of the rectangle
  /// or is still, the wall where it points in, so no water ever comes in through it.
  outflow = 2,
  /// A discharge in (Inputs::edge_discharge_m3_per_s, m^3/s), shared over the edge's wet cells by
  /// each cell's conveyance h^(5/3) / n, its momentum normal to the edge; each ghost's depth keeps
  /// the characteristic that leaves the cell, u_out + 2 sqrt(g h). A subcritical inflow.
  flux = 3,
  /// A level held in the ghost (Inputs::edge_level_m, the bed's datum), read against the edge
  /// cell's bed; the ghost's normal velocity keeps the characteristic that leaves the cell. A
  /// subcritical outflow, or a still body's level.
  stage = 4,
  /// A brink: the ghost at critical depth for the edge cell's specific energy, 2/3 of
  /// h + u_out^2 / (2 g), leaving at its celerity. A live reach dropping onto a steep baked one.
  critical = 5,
};

/// The edges in the order every per-edge array uses: west, east, south, north.
inline constexpr u32 k_edge_count = 4;

struct Edges {
  Edge west = Edge::closed;   // x = 0
  Edge east = Edge::closed;   // x = nx * cell_m
  Edge south = Edge::closed;  // y = 0
  Edge north = Edge::closed;  // y = ny * cell_m
};

/// A run of one edge's cells that share a kind (W280; docs/subsystems/water_state.md, "An edge's
/// kind cell by cell"): `cells` cells from where the run before it ended, along the edge from its
/// low end (west and east from y = 0, south and north from x = 0).
struct EdgeRun {
  Edge kind = Edge::closed;
  u32 cells = 0;
};

/// What one carried quantity does besides riding the mass fluxes. The step treats every quantity
/// alike; which is foam and which is sediment is only these numbers and the inputs it is given.
struct CarriedConfig {
  /// e-folding time of an exponential decay, s; 0: none.
  f64 decay_s = 0.0;
  /// Amount made per joule of mechanical energy the step dissipates in a cell (the scheme's loss at
  /// a bore or a jump and the bed friction's work), per area; 0: none. The foam's source.
  f64 per_joule = 0.0;
  /// The dissipation feeds the quantity only where the water is at least this fast, m/s: the cell's
  /// own speed, or with `fronts_only` the speed at which water enters the front.
  f64 min_speed_m_per_s = 0.0;
  /// false: the cell's whole given-out dissipation feeds the quantity, the bed friction's work with
  /// it. true (W193, the foam's): only what the scheme loses in a cell beside a front, a face whose
  /// water runs into deeper water faster than its own waves (docs/subsystems/water_state.md, "A
  /// front, and the foam it makes"), and there only while the cell's surface rises as a breaking
  /// wave's does (surface_breaks, ADR-0080's gate). A solver with no such quantity keeps no array
  /// for it.
  bool fronts_only = false;
  /// Read only with `fronts_only`. true: a cell beside a front that stands (front_stands) feeds the
  /// quantity too, whether or not its surface rises, so a jump standing in a stream is white. That
  /// is ADR-0091, proposed and not accepted: off by default, and off is ADR-0080's decision.
  bool standing_fronts = false;
};

/// The rise across one face, over the depth on its shallow side, from which the face may be a
/// front's (Config::front_rise): 2^(1/4) - 1, a jump at the undular limit (h2 / h1 = 2) spread
/// evenly over four faces, about what a first-order front takes. The limit is read, the four faces
/// are the engine's own. A rise across a face is a slope times the cell, so on cells as wide as the
/// water is deep a smooth wave passes it too; what keeps that wave dark is surface_breaks.
inline constexpr f64 k_front_rise = 0.19;

/// How fast a surface rises where a wave breaks, over sqrt(g h): the onset Kennedy et al. (2000)
/// give, as FUNWAVE-TVD's documentation states it (docs/experiments/water-state-grounding.md §4).
/// ADR-0080's gate (the owner's ninth decision there); the card's `k_breaking_rise`.
inline constexpr f64 k_breaking_rise = 0.65;

// ---- the foam (W193; docs/experiments/water-state-grounding.md, "The foam's numbers") ----------

/// The water the foam stands on: fresh water's bubbles rise out and burst, salt water's foam stays.
enum class FoamWater : u8 { fresh = 0, salt = 1 };

/// The speed at which water must enter a front to take air in, m/s. The engine's own, inside the
/// 0.73 to 1.58 read since for plunging round jets (Chanson, Aoki and Hoque 2004).
inline constexpr f64 k_foam_entrain_speed_m_per_s = 1.0;
/// The share of a front's loss that goes into holding air down against its buoyancy. The engine's
/// own: the middle of what the surf zone's studies give, 0.17 to 0.22, by a secondary reading, and
/// over the 0.13 to 0.18 that the one study read has at most (Hossain 2024). A secondary reading
/// suggests 0.1 for a stream's jump (the page named above).
inline constexpr f64 k_foam_air_share = 0.2;
/// A bubble's rise, m/s: a fresh plume clears in its depth over this. The engine's own, inside
/// the 0.2 to 0.3 read since (Chanson, Aoki and Maruyama 2002; Chanson, Aoki and Hoque 2004).
inline constexpr f64 k_foam_bubble_rise_m_per_s = 0.25;
/// The e-folding time of salt water's foam, s: the engine's choice inside a range read from an
/// abstract (Callaghan et al. 2012).
inline constexpr f64 k_foam_salt_decay_s = 2.6;

/// Everything fixed for a solver's life. Cells are square, `cell_m` on a side; cell (x, y) is at
/// index y * nx + x, x along +x (east), y along +y (north).
struct Config {
  u32 nx = 0;
  u32 ny = 0;
  f64 cell_m = 1.0;
  f64 gravity = 9.81;  // m/s^2
  /// The film's push reads a falling bed's fall up to this many cells' width (W309): 1 is
  /// ADR-0086's 45 degrees, tan 30 degrees a 30-degree cap, infinity none. Not negative, not NaN.
  f64 push_cap_cells = 1.0;
  /// Manning's friction over a step (W264): false holds the speed at its value after transport
  /// (linearly implicit, the card's form); true takes it at the step's end (fully implicit, solved
  /// in closed form), so a settled sheet stands at Manning's normal depth at any step's length.
  bool friction_full_implicit = false;
  /// The step is cfl * cell_m / (max(|u| + c) + max(|v| + c)), c = sqrt(g h). Depth stays
  /// non-negative for cfl <= 0.5 (docs/subsystems/water_state.md, "The step's length").
  f64 cfl = 0.45;
  /// Below this depth a cell's velocity is taken as zero and its momenta are set to zero after a
  /// step (Bollermann et al. 2014, section 2: 1e-9).
  f64 dry_depth_m = 1e-9;
  f64 water_density = 1000.0;  // kg/m^3, for the bed stress and the dissipation
  u32 carried = 0;             // carried quantities in use, at most k_max_carried
  std::array<CarriedConfig, k_max_carried> carried_config{};
  /// Read only for a quantity with CarriedConfig::fronts_only; positive.
  f64 front_rise = k_front_rise;
  Edges edges{};
  /// Per edge (west, east, south, north), its kinds cell by cell as a run-length list (W280). An
  /// empty list is the side as one run of `edges`' kind; a list whose runs are all one kind is that
  /// kind, the same bytes. A list fits its side when every run has a known kind and at least one
  /// cell and the runs add up to the side's cells (ny for west and east, nx for south and north);
  /// with a list that does not, step() and advance() refuse (0), as for inputs that do not fit. A
  /// side's discharge and level (Inputs) are its flux and stage cells' alike, unless the inputs
  /// give its runs values of their own (Inputs::edge_run_discharge_m3_per_s, W316). Read at
  /// construction: a Solver or a card's step keeps its own copy, and its config() names that copy.
  std::array<std::span<const EdgeRun>, k_edge_count> edge_runs{};
  u32 rows_per_job = 16;  // rows a job takes when a JobSystem is given; does not change the bytes
};

/// A flux cell's weight in the sharing of its edge's discharge: its conveyance h^(5/3) / n,
/// Manning's law for a strip of the section, n 1 where `manning` is not above 0, and 0 below the
/// dry depth (Config::dry_depth_m). The one expression the step's own sum and a caller's sum over
/// an edge wider than one grid (EdgeWhole) both take, so the two agree to the bit.
/// SOURCE-OWED (W379): it supposes one friction slope across the whole section; how far measured
/// sections keep to that is not read yet (docs/experiments/water-tiles.md, "What the sharing
/// supposes").
f64 flux_conveyance(f64 depth_m, f64 manning, f64 dry_depth_m) noexcept;

/// The whole of a flux edge that runs on past one grid (W379; docs/subsystems/water_state.md, "An
/// edge wider than its grid"): the conveyance summed over all its flux cells, this grid's among
/// them, from the state the step starts from, and how many cells those are, both counted in this
/// grid's own cells: beside a grid of another cell (W195) a flux cell twice as wide as this one's
/// counts twice in both, and one half as wide by half. `cells` 0: the grid's side is the whole edge.
struct EdgeWhole {
  f64 conveyance = 0.0;
  f64 cells = 0.0;
};

/// The edges' kinds cell by cell (W280), from `config.edges` and `config.edge_runs`: `out` holds
/// 2 * (nx + ny) kinds, west's ny, east's ny, south's nx and north's nx, each side from its low end
/// (the order of a solver's ghosts and of the card's). False, with `out` all walls, when a list
/// does not fit its side or `out` is not that long. The one reading of the lists the reference and
/// the card share.
bool edge_kinds(const Config& config, std::span<Edge> out) noexcept;

/// The foam as a carried quantity (W193): the air a front takes in, as a depth of air over the cell
/// (m), so its concentration is metres of air a metre of water. Made at fronts alone, where the
/// water enters at k_foam_entrain_speed_m_per_s or faster: a joule holds k_foam_air_share /
/// (rho g d) cubic metres of air `plume_depth_m` (d, positive) down, with `config`'s density and
/// gravity. Fading in d / k_foam_bubble_rise_m_per_s in fresh water, in k_foam_salt_decay_s in
/// salt. Its `standing_fronts` is off; a caller that wants a standing jump white sets it.
CarriedConfig foam_config(const Config& config, FoamWater water, f64 plume_depth_m) noexcept;

/// The speed at which water enters a front through the face between two reconstructed states, each
/// a depth and a velocity along the face's axis, m/s; 0 where the face is no front's. With a the
/// shallow side and b the deep one, w = h_b (u_l - u_r) / (h_b - h_a), the front's own speed taken
/// out by the mass that crosses it, and a front has w >= sqrt(g h_a), h_a at least `dry_depth_m`
/// and h_b - h_a at least `rise` h_a. The card's `front_speed` line for line (water_step.slang).
f64 front_speed(f64 gravity, f64 dry_depth_m, f64 rise, f64 hl, f64 ul, f64 hr, f64 ur) noexcept;

/// Whether a front's face passes from shooting to tranquil in the ground's frame: the shallow
/// side's u^2 >= g h and the deep side's u^2 < g h. So a jump that stands in a stream does; a bore
/// that runs into still or slow water does not, since that water does not shoot over the ground.
/// The card's `front_stands` line for line.
bool front_stands(f64 gravity, f64 hl, f64 ul, f64 hr, f64 ur) noexcept;

/// Whether a cell's surface rises as a breaking wave's does (ADR-0080's gate): its depth goes from
/// h0 to h1 over a transport dt long, over a bed the transport leaves alone, at k_breaking_rise
/// sqrt(g h0) or faster. The card's `surface_breaks` line for line.
bool surface_breaks(f64 gravity, f64 h0, f64 h1, f64 dt) noexcept;

/// The inputs of one step, read and never kept: a step may find any of them changed.
/// Every non-empty span has nx * ny values in the state's index order.
struct Inputs {
  std::span<const f64> bed_m;           // the bed's height, metres; required
  std::span<const f64> manning;         // Manning's n, s m^-1/3; empty: no friction
  std::span<const f64> source_m_per_s;  // water added per area (rain, a spring); negative takes
  /// The ground's store, by Green and Ampt's rate (docs/subsystems/water_state.md, "The ground's
  /// store"): the K that law takes, the wetted soil's effective conductivity (m/s); the suction at
  /// the wetting front times the moisture deficit (m); and the store's capacity, the soil's depth
  /// times its deficit (m). The effective K is about half the saturated one, since air stays in the
  /// wetted soil: a caller with a soil table's saturated figure halves it, and the step halves
  /// nothing (W415). All three or none; none: the bed takes nothing.
  std::span<const f64> ground_effective_conductivity_m_per_s;
  std::span<const f64> ground_suction_m;
  std::span<const f64> ground_capacity_m;
  /// Per carried quantity: an outside source (amount per area per second), and the exchange with
  /// the bed (positive: lifted into the water; negative: settling out of it, taken only as far as
  /// the water holds the quantity). Empty: none. The exchange's law is a later row's (W178): it
  /// fills this field from the state before each step.
  std::array<std::span<const f64>, k_max_carried> carried_source{};
  std::array<std::span<const f64>, k_max_carried> carried_exchange{};
  /// Per edge (west, east, south, north), what its baked kind imposes; read only for that kind. A
  /// flux edge's discharge into the rectangle over the whole edge, m^3/s, finite and not negative;
  /// a stage edge's level in the bed's datum, m, finite. A station's answer may change between
  /// steps (a date, a re-solve), so these are inputs and not the configuration.
  std::array<f64, k_edge_count> edge_discharge_m3_per_s{};
  std::array<f64, k_edge_count> edge_level_m{};
  /// Per edge, a value a run of Config::edge_runs[e] (W316;
  /// docs/subsystems/water_state.md, "A value a run"): empty, or exactly that list's length. A flux
  /// run's discharge into the rectangle over the run, m^3/s, finite and not negative, shared over
  /// that run's flux cells alone; a stage run's level in the bed's datum, m, finite, held at that
  /// run's cells. A run of another kind's value is not read. A side given its runs' discharges
  /// reads them in place of its one discharge above, which is then not read, and the same for its
  /// levels; a side named by Config::edges alone has no runs, so a value given to it does not fit.
  /// A side of one flux run (or one stage run) given that run's value steps the bytes of the side
  /// given the same value.
  std::array<std::span<const f64>, k_edge_count> edge_run_discharge_m3_per_s{};
  std::array<std::span<const f64>, k_edge_count> edge_run_level_m{};
  /// Per edge, the whole flux edge its flux cells are a part of (W379). With `cells` not 0 the
  /// edge's one discharge above is the whole edge's, and each cell here takes its conveyance's part
  /// of it over `conveyance`, or 1 / `cells` of it where that is 0 (no cell of the edge is wet).
  /// Read for a side with a flux cell alone; it does not fit with fewer cells than the side's own
  /// flux cells, a conveyance that is negative or not finite, or values a run for the same side.
  /// The caller's sum is trusted to hold this grid's cells. The card's step has no such input.
  std::array<EdgeWhole, k_edge_count> edge_whole{};
  /// A fall's landing water (W255; docs/subsystems/water_state.md, "The foot's momentum"): water
  /// added per area a second, m/s, not negative, beside `source_m_per_s` and after it, a term of
  /// its own as on the card (water_step.slang), so a sink under a fall takes from the pool and not
  /// from what is landing. The ledger's source counts both. Empty: none.
  std::span<const f64> landing_m_per_s;
  /// Horizontal momentum added per area a second, over the water's density, m^2/s^2, along x and
  /// along y: what the landing water brings. Added after it, before the ground's take and the
  /// friction; a cell left dry keeps none. Empty: none, and the step's arithmetic is what it was.
  std::span<const f64> momentum_source_x_m2_per_s2;
  std::span<const f64> momentum_source_y_m2_per_s2;
  /// Per edge, the faces a finer grid beside this one computed (W195, levels.h;
  /// docs/subsystems/water_state.md, "Faces given by a finer grid"): over a run of the side's walls
  /// the step takes these fluxes in place of a wall's, and counts them in the edge's sum. They
  /// belong to one step from one state, so they are given to step(), not to advance(). Refused on
  /// cells that are no walls, past the side's end, not finite, or in a solver that carries
  /// quantities. Empty: none, and the step's bytes are what they were.
  std::array<EdgeFaces, k_edge_count> edge_faces{};
};

/// The water's account since construction or reset_ledger(), in cubic metres, summed in a fixed
/// order. surface + ground + open_edge_out == initial + source, to round-off; roundoff_m3 is what
/// clamping a depth that came out a rounding error below zero added, reported so it can be held.
/// One carried quantity's account, in its amount (its unit times m^3), summed like the water's:
/// held + open_edge_out + decayed == initial + source + from_dissipation + exchange.
struct CarriedLedger {
  f64 source = 0.0;            // from Inputs::carried_source
  f64 from_dissipation = 0.0;  // made by the step's dissipation (CarriedConfig::per_joule)
  f64 exchange = 0.0;          // net from the bed (settling counts negative)
  f64 decayed = 0.0;
  f64 open_edge_out = 0.0;
};

struct Ledger {
  f64 source_m3 = 0.0;         // what the sources gave (a sink's take counts negative)
  f64 open_edge_out_m3 = 0.0;  // net out through every edge that is not a wall (in counts negative)
  /// Net out through each edge (in counts negative), k_edge_count's order: one sum an edge (W251,
  /// as the card keeps them since W228), so a reach's inflow and outflow are never one number.
  std::array<f64, k_edge_count> edge_out_m3{};
  f64 ground_m3 = 0.0;        // what the ground's store took
  f64 roundoff_m3 = 0.0;      // depth added by clamping a negative round-off to zero
  f64 scheme_loss_j = 0.0;    // energy the scheme dissipated, signed (docs: "The dissipation")
  f64 friction_work_j = 0.0;  // energy the bed friction took
  f64 time_s = 0.0;
  u64 steps = 0;
  std::array<CarriedLedger, k_max_carried> carried{};
};

/// One rectangle of water. Construction allocates the state, the outputs and every scratch array
/// once; step() allocates nothing.
///
/// The state (structure of arrays, nx * ny doubles each, the index order above):
///   depth          h, m
///   momentum_x/y   hu, hv, m^2/s
///   ground         water the ground's store holds, m (depth of water per area)
///   carried(k)     amount of carried quantity k per area (its unit times m); its concentration
///                  carried(k) / h is what the step keeps bounded
/// The outputs of the last step, per cell:
///   speed          |u|, m/s
///   bed_stress_x/y the stress the flow puts on the bed by the friction law, Pa
///   dissipation    mechanical energy lost per area, W/m^2: the scheme's loss (at a bore, a jump)
///                  where positive, plus the bed friction's work
class Solver {
 public:
  explicit Solver(const Config& config);
  ENGINE_NON_COPYABLE(Solver);
  Solver(Solver&&) noexcept = default;
  Solver& operator=(Solver&&) noexcept = default;

  const Config& config() const noexcept { return config_; }
  u32 cell_count() const noexcept { return cells_; }
  u32 index(u32 x, u32 y) const noexcept { return y * config_.nx + x; }
  f64 cell_area_m2() const noexcept { return config_.cell_m * config_.cell_m; }

  std::span<f64> depth() noexcept { return {h_.data(), cells_}; }
  std::span<f64> momentum_x() noexcept { return {hu_.data(), cells_}; }
  std::span<f64> momentum_y() noexcept { return {hv_.data(), cells_}; }
  std::span<f64> ground() noexcept { return {ground_.data(), cells_}; }
  std::span<f64> carried(u32 k) noexcept { return {carried_.data() + usize{k} * cells_, cells_}; }
  std::span<const f64> depth() const noexcept { return {h_.data(), cells_}; }
  std::span<const f64> momentum_x() const noexcept { return {hu_.data(), cells_}; }
  std::span<const f64> momentum_y() const noexcept { return {hv_.data(), cells_}; }
  std::span<const f64> ground() const noexcept { return {ground_.data(), cells_}; }
  std::span<const f64> carried(u32 k) const noexcept {
    return {carried_.data() + usize{k} * cells_, cells_};
  }

  std::span<const f64> speed() const noexcept { return {speed_.data(), cells_}; }
  std::span<const f64> bed_stress_x() const noexcept { return {tau_x_.data(), cells_}; }
  std::span<const f64> bed_stress_y() const noexcept { return {tau_y_.data(), cells_}; }
  std::span<const f64> dissipation() const noexcept { return {dissipation_.data(), cells_}; }

  const Ledger& ledger() const noexcept { return ledger_; }
  void reset_ledger() noexcept;
  /// Net out through each run of a side that has a list (Config::edge_runs), m^3 since the ledger's
  /// start (in counts negative), one value a run in the list's order; empty for a side with none,
  /// whose sum is the ledger's edge_out_m3. A lip that is one run of a side reads its own water
  /// here (W255; docs/subsystems/water_state.md, "A lip that is one run of a side"). A side listed
  /// as one run of all its cells sums to the bytes of its edge_out_m3; a wall's run stays 0.
  std::span<const f64> edge_run_out_m3(u32 edge) const noexcept {
    return {run_out_.data() + run_first_[edge], config_.edge_runs[edge].size()};
  }

  /// The last step's fluxes through one face (W195): the x face west of cell (f, y), f from 0 to
  /// nx, and the y face south of cell (x, r), r from 0 to ny. A coarse grid beside this one takes
  /// its own from these (join_faces).
  FaceFlux x_face(u32 f, u32 y) const noexcept;
  FaceFlux y_face(u32 x, u32 r) const noexcept;

  /// The step the stability limit allows for the current state, seconds (infinite when no cell
  /// holds water). Reads the state only, so a step through a flux, stage or critical edge may be
  /// shorter: its ghosts' speeds join the limit (docs: "Edges").
  f64 stable_step(jobs::JobSystem* jobs = nullptr);
  /// The same with the ghosts `inputs` puts on those edges, which is the length step() holds itself
  /// to from this state (W436: a caller that must know it before it steps). 0 when the inputs do
  /// not fit the grid. The state is not changed.
  f64 stable_step(const Inputs& inputs, jobs::JobSystem* jobs = nullptr);

  /// One explicit step of min(stable_step(), max_dt) seconds; returns the length taken, or 0 when
  /// the inputs do not fit the grid (nothing is changed then).
  f64 step(const Inputs& inputs, f64 max_dt, jobs::JobSystem* jobs = nullptr);

  /// Steps until exactly `duration_s` has passed, the last step shortened to land on it. Returns
  /// the number of steps, or 0 when the inputs do not fit the grid.
  u64 advance(const Inputs& inputs, f64 duration_s, jobs::JobSystem* jobs = nullptr);

  /// Surface water, m^3, summed in index order.
  f64 surface_volume_m3() const noexcept;
  /// The ground's store, m^3, summed in index order.
  f64 ground_volume_m3() const noexcept;
  /// Carried quantity k's amount in the water, summed in index order (its unit times m^3).
  f64 carried_total(u32 k) const noexcept;
  /// FNV-1a over the state's bytes: depth, the momenta, the ground, the carried quantities.
  u64 state_hash() const noexcept;

 private:
  /// One row's sums, added over rows in row order after a step.
  struct RowSums {
    f64 source = 0.0;
    f64 open = 0.0;
    std::array<f64, k_edge_count> edge{};
    f64 roundoff = 0.0;
    f64 ground = 0.0;
    f64 scheme_loss = 0.0;
    f64 friction = 0.0;
    std::array<CarriedLedger, k_max_carried> carried{};
  };
  /// One direction's face arrays (see the scratch below).
  struct Faces {
    f64* h;
    f64* nl;
    f64* nr;
    f64* t;
    f64* g;
    f64* c;
    // The speed into a front (front_speed), negative where that front stands (front_stands); null
    // when no quantity asks for fronts.
    f64* w;
    u32 count;
  };

  bool inputs_fit(const Inputs& inputs) const noexcept;
  void max_speeds(jobs::JobSystem* jobs, f64& a, f64& b);
  void face(const f64* bed, u32 l, u32 r, f64 ln, f64 lt, f64 rn, f64 rt, const Faces& out,
            u32 index) noexcept;
  // The baked edges (W251), kept apart from the interior's faces: each flux, stage or critical
  // cell's ghost, and the face between an edge cell and its ghost, the kind read cell by cell
  // (W280). ghost_edges() raises a and b to the ghosts' fastest speeds, so the step's limit covers
  // every face.
  void ghost_edges(const Inputs& in, f64& a, f64& b) noexcept;
  void ghost_face(const f64* bed, u32 cell, u32 ghost, bool ghost_first, f64 cn, f64 ct,
                  const Faces& out, u32 index) noexcept;
  void edge_face_x(const f64* bed, u32 edge, u32 y, const Faces& out, u32 index) noexcept;
  void edge_face_y(const f64* bed, u32 edge, u32 x, const Faces& out, u32 index) noexcept;
  template <class F>
  void for_rows(jobs::JobSystem* jobs, u32 rows, F&& body);
  void velocity_rows(u32 begin, u32 end) noexcept;
  void x_face_rows(const Inputs& in, u32 begin, u32 end) noexcept;
  void y_face_rows(const Inputs& in, u32 begin, u32 end) noexcept;
  void update_rows(const Inputs& in, f64 dt, u32 begin, u32 end) noexcept;
  void add_run_sums(f64 dt) noexcept;
  // The faces a finer grid gives (W195, src/levels.cpp).
  bool edge_faces_fit(const Inputs& in) const noexcept;
  void take_edge_faces(const Inputs& in, f64 dt) noexcept;

  Config config_{};
  u32 cells_ = 0;
  Ledger ledger_{};

  // The state.
  Vector<f64> h_, hu_, hv_, ground_, carried_;
  // The outputs.
  Vector<f64> speed_, tau_x_, tau_y_, dissipation_;
  // Scratch, allocated once: velocities, per-row maxima and sums, and the face fluxes. An x face
  // row has nx + 1 faces (face f west of cell f); there are ny + 1 rows of y faces (row r south of
  // cell row r). Per face: the mass flux, the normal momentum's flux less the reconstructed
  // pressure on each side (the hydrostatic reconstruction's two corrections, Audusse et al.), the
  // transverse momentum's flux, the energy's flux (for the dissipation), and each carried
  // quantity's flux.
  Vector<f64> u_, v_;
  Vector<f64> row_a_, row_b_;
  Vector<RowSums> rows_;
  Vector<f64> fx_h_, fx_nl_, fx_nr_, fx_t_, fx_g_, fx_c_;
  Vector<f64> fy_h_, fy_nl_, fy_nr_, fy_t_, fy_g_, fy_c_;
  // Each face's speed into a front, signed as Faces::w (W193); empty unless a carried quantity is
  // fed at fronts only.
  Vector<f64> fx_w_, fy_w_;
  // The baked edges' ghosts, one an edge cell: west's ny, east's ny, south's nx, north's nx, in
  // that order. Depth, the velocity along the face's axis (x for an x face) and the one across it.
  Vector<f64> ghost_h_, ghost_n_, ghost_t_;
  // The edges' kinds (W280): the lists as given (config_.edge_runs names this copy), and the kind
  // of each edge cell in the ghosts' order (edge_kinds()); per edge, whether any of its cells is
  // not a wall, has a ghost, or holds a stage, and how many are flux cells (a flux edge's discharge
  // goes evenly over those when none is wet). edges_fit_ is false when a list does not fit its
  // side.
  Vector<EdgeRun> runs_;
  Vector<Edge> edge_kind_;
  std::array<bool, k_edge_count> edge_open_{};
  std::array<bool, k_edge_count> edge_ghosts_{};
  std::array<bool, k_edge_count> edge_stage_{};
  std::array<u32, k_edge_count> flux_cells_{};
  bool edges_fit_ = true;
  // A value a run (W316): each edge cell's run, its index in its side's list (0 for a side with no
  // list, which takes no run values); each side's first run in runs_; each run's flux cells (its
  // cells for a flux run, 0 otherwise); and each run's conveyance this step, scratch for
  // ghost_edges() when a side's runs carry their own discharges.
  Vector<u32> edge_run_;
  std::array<u32, k_edge_count> run_first_{};
  Vector<u32> run_flux_cells_;
  Vector<f64> run_conveyance_;
  Vector<f64> run_out_;  // net out through each run since the ledger's start, m^3 (W255)
};

}  // namespace engine::water_state
