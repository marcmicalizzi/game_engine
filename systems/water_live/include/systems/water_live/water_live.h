#pragma once

// water_live capability (ADR-0027; docs/plan/02-architecture.md §2.8, roadmap W173 and W175).
//
// The water's shallow-water step on the card: domain/water_state's reference scheme as a compute
// shader in single precision (shaders/water_step.slang), the smallest host code that runs it on a
// device, its device cases against the reference and its bench. It is the capability that will
// run the water's state in a scene: live_water.h holds a scene's domain (W191, 2026-11-27), which
// draws nothing yet. docs/subsystems/water_live.md is the contract; the measurements are
// docs/experiments/water-step-on-the-card.md.
//
// Scaffolded by tools/new-capability.ps1. The module is additive by construction: nothing under
// core/ or foundation/, the render graph, the scheduler, or another capability is edited to add
// it, and ENGINE_WITH_WATER_LIVE=OFF (or ENGINE_MINIMAL=ON) removes it from the build
// entirely. The list is ADR-0027 decision 2; docs/subsystems/water_live.md says why each open box
// is open.
//
//   [x] schema types      the scene's block, engine.scene.LiveWater (W191); a saved state is later
//   [x] scheduler entry   water_live.ticks (Derived, PostPhysics): live_water.h
//   [x] render passes     a frame step the host registers (ADR-0081): LiveWater::record
//   [-] derived data      none
//   [-] protocol methods  none
//   [x] tunables          water_live.fall.sleeping_end (W255) and water_live.fall.toe (W377), both
//                         live_fall.h, water_live.step.wet_groups (W403, live_water.cpp) and
//                         water_live.tiles.* (W195, tile_levels.cpp); the step's run-time
//                         parameters arrive in water_state::Config
//   [-] LOD policy        none: one grid at one resolution; the water's LOD is W173's design
//   [x] determinism       k_determinism below: derived (ADR-0080 decision 11)
//   [x] zero cost unused  nothing is allocated or recorded until a DeviceStep is created
//   [x] docs, tests, size table
//   [x] bench             bench/water_live_bench.cpp, bench/water_live_reach_bench.cpp (W435)

#include <core/base/macros.h>
#include <core/base/types.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/wet_groups.h>

#include <array>
#include <span>
#include <string>

namespace engine::gfx {
class GpuTimer;
}  // namespace engine::gfx

namespace engine::water_live {

/// Determinism stance (ADR-0010, ADR-0027): "derived". ADR-0080 decision 11: the state on the card
/// is `derived` until measurement shows it can be more, and nothing `hashed` reads it. On one
/// device a step is a function of the state's bytes, the inputs' bytes and the device, in a fixed
/// order with no atomic, so the same device gives the same bytes twice (a case); that is not the
/// same bytes on every device, which "hashed" (the state enters the sim hash and replays exactly
/// everywhere) would need. Across devices it may become so only with Ops::fixed, whose open
/// questions the experiment page lists (the denormal mode above all); not yet: the fixed form also
/// differs between two cards (docs/subsystems/water_live.md, "Two cards").
inline constexpr const char* k_determinism = "derived";

/// How division, the square root and the friction's cube root are taken. `native`: the device's
/// own (Vulkan allows them 2.5 ulp and more, so two devices may differ in a last bit). `fixed`:
/// built from addition, subtraction and multiplication alone, which are correctly rounded
/// everywhere contraction is forbidden — an estimate from the operand's bits and a fixed number of
/// Newton steps (shaders/water_step.slang, "The arithmetic").
enum class Ops : u8 { native = 0, fixed = 1 };

/// The shader's push constants (`WaterStepParams` in shaders/water_step.slang): the buffers by
/// device address and the grid's constants. Pinned in tests/size_table.cpp.
struct StepParams {
  u64 state_in = 0;   // DeviceStep::state_planes() planes of nx * ny floats (k_state_planes, below)
  u64 state_out = 0;  // the same, written by the update
  u64 bed = 0;        // nx * ny floats, metres from the grid's datum
  u64 manning = 0;    // nx * ny floats
  u64 source = 0;     // nx * ny floats, m/s; with k_flag_feet, the feet's three planes behind it
  u64 partials = 0;   // one WaterPartial per workgroup
  u64 ledger = 0;     // one WaterLedger; a grid that carries has a CarriedParams behind it (W193)
  u32 nx = 0;
  u32 ny = 0;
  u32 groups_x = 0;
  u32 group_count = 0;
  u32 flags = 0;  // k_flag_* below
  f32 cell_m = 1.0f;
  f32 gravity = 9.81f;
  f32 cfl = 0.45f;
  f32 dry_depth_m = 1e-9f;
  f32 max_dt = 0.0f;        // 0: fold the ledger's sums in and choose no step (a flush)
  f32 source_scale = 1.0f;  // this step applies source * dt * source_scale (set_source's clock)
  u32 edges = 0;    // each edge's water_state::Edge, four bits an edge, west in the lowest (W251),
                    // or k_edge_by_cell for a side split by cells (W305)
  u64 faces_x = 0;  // with k_flag_stored_faces: (nx + 1) * ny faces of four floats; with
                    // StepOptions::wet_groups, which refuses those, the workgroups' words (W403)
  u64 faces_y = 0;  // nx * (ny + 1) faces; with wet_groups, the update's indirect dispatch
  u64 ghosts = 0;   // the baked edges' values, their ghosts' speeds and their ghosts (W251)
};

/// StepParams::edges' nibble for a side whose kinds differ along it (W305): its cells' kinds are
/// read from the ghosts' buffer, behind the ghosts (shaders/water_step.slang, `cell_kind`). A side
/// of one kind keeps that kind's nibble, so it runs as it ran before sides were split, unless
/// set_edges gives two or more of its runs values of their own (W316).
inline constexpr u32 k_edge_by_cell = 15u;

inline constexpr u32 k_flag_manning = 16u;
inline constexpr u32 k_flag_source = 32u;
inline constexpr u32 k_flag_compensate = 64u;
inline constexpr u32 k_flag_stored_faces = 128u;
inline constexpr u32 k_flag_feet = 256u;  // falls land here: DeviceStep::accept_feet (W255)

/// The state's planes on the card, each nx * ny floats: h, hu, hv, and the source's remainder
/// (kept only with set_source's `compensate`): every grid's. A grid that carries quantities
/// (water_state::Config::carried, W193) has a plane each behind these, amounts per area, and then
/// one more, the last step's dissipation in W/m^2; one that carries none has neither
/// (DeviceStep::state_planes). The ground's store and the bed's mobile layer will come after
/// (docs/subsystems/water_live.md, "The state").
inline constexpr u32 k_state_planes = 4;

/// How a step is formed (docs/subsystems/water_live.md, "Two forms of the faces").
struct StepOptions {
  Ops ops = Ops::native;
  /// false: each cell computes its own four faces (one pass); true: every face is computed once
  /// into a buffer and the update reads it (three passes). The two give the same bytes.
  bool stored_faces = false;
  /// true: before each update one workgroup lists the workgroups water is in or can come into, and
  /// the update is dispatched over the list alone (W403, "Only the wet workgroups"). Both copies of
  /// the state, the records and the ledger are the bytes of the form that steps every cell. Refused
  /// with stored_faces, whose faces are a pass over the whole grid, and with a dry depth that
  /// rounds to zero (a dry cell would divide by its depth, and leave no zero behind). For a scene's
  /// domain the tunable `water_live.step.wet_groups` (off) turns it on as well (live_water.cpp).
  bool wet_groups = false;
};

/// A value a run of each side's list (W316; water_state::Inputs' two spans of the same names):
/// per side, empty, or one value a run of the list DeviceStep::create was given.
struct EdgeRunValues {
  std::array<std::span<const f64>, water_state::k_edge_count> discharge_m3_per_s{};
  std::array<std::span<const f64>, water_state::k_edge_count> level_m{};
};

/// The edges' sums are kept one an edge (W228), in this order: west (least x), east, south (least
/// y), north; the order of StepParams::edges' nibbles, of water_state's per-edge arrays and of
/// live_water.h's `EdgeSide`.
inline constexpr u32 k_edge_count = 4;

/// A workgroup's record (`WaterPartial`): the largest |u| + c and |v| + c of the state it wrote
/// and the volumes its cells added to the ledger in that step, what crossed each open edge apart.
struct WaterPartial {
  f32 speed_x = 0.0f;
  f32 speed_y = 0.0f;
  f32 source_m3 = 0.0f;
  f32 roundoff_m3 = 0.0f;
  f32 open_m3[k_edge_count] = {};  // net out through each edge, k_edge_count's order
};

/// The ledger on the card (`WaterLedger`): each sum a pair, hi + lo, kept by TwoSum; one pair an
/// edge for what crossed it (W228), so two open edges never share a sum.
struct WaterLedger {
  f32 time_hi = 0.0f;
  f32 time_lo = 0.0f;
  f32 source_hi = 0.0f;
  f32 source_lo = 0.0f;
  f32 roundoff_hi = 0.0f;
  f32 roundoff_lo = 0.0f;
  f32 open_hi[k_edge_count] = {};
  f32 open_lo[k_edge_count] = {};
  f32 remaining_s = 0.0f;  // an advance's time left; +inf between advances
  f32 dt = 0.0f;           // the last step's length
  u32 steps = 0;           // steps of non-zero length
  u32 pad = 0;
};

/// What one carried quantity does on the card (`CarriedQuantity`): water_state::CarriedConfig,
/// rounded to float.
struct CarriedQuantity {
  f32 per_joule = 0.0f;
  f32 min_speed_m_per_s = 0.0f;
  f32 decay_s = 0.0f;
  u32 fronts = 0;  // k_carried_fronts, k_carried_standing
};
inline constexpr u32 k_carried_fronts = 1u;    // CarriedConfig::fronts_only
inline constexpr u32 k_carried_standing = 2u;  // CarriedConfig::standing_fronts (ADR-0091)

/// The carried quantities' block (`CarriedParams`), k_carried_params_at bytes into the ledger's
/// buffer, which is that long only for a grid that carries any (W193). Behind the ledger because
/// the push constants are at their limit and the update reads that buffer already.
struct CarriedParams {
  f32 water_density = 0.0f;  // kg/m^3
  f32 front_rise = 0.0f;     // water_state::Config::front_rise
  u32 pad[2] = {};
  CarriedQuantity quantity[water_state::k_max_carried] = {};
};
inline constexpr u64 k_carried_params_at = 80;

/// The workgroup's side: 16 x 16 cells.
inline constexpr u32 k_group_side = 16;
static_assert(k_group_side == k_wet_group_side);

/// The water's account as the card kept it, in the reference's terms (water_state::Ledger).
struct Ledger {
  f64 source_m3 = 0.0;
  f64 open_edge_out_m3 = 0.0;           // the four edges' sums added in double, west to north
  f64 open_edge_m3[k_edge_count] = {};  // net out through each edge (in counts negative)
  f64 roundoff_m3 = 0.0;
  f64 time_s = 0.0;
  f64 remaining_s = 0.0;
  u64 steps = 0;
};

/// The state's buffers as one graph imported them (`DeviceStep::record_ticks`): what a reader in
/// the same graph declares its reads on, so the graph orders it after the step.
struct StepImports {
  gfx::RgBuffer state[2];
  gfx::RgBuffer bed;
};

/// Every buffer of a step as one graph imported it, for a recording made pass by pass
/// (DeviceStep::import_buffers, W255).
struct StepBuffers {
  gfx::RgBuffer state[2];
  gfx::RgBuffer bed, manning, source, partials, ledger, staging, faces_x, faces_y, ghosts;
  gfx::RgBuffer wet_words, wet_args;  // the wet workgroups' (W403); imported only by that form
};

/// One rectangle of water on a device: two copies of the state (each cell gathers from one and
/// writes the other), the bed, Manning's n and the sources as buffers the step reads at every step,
/// the workgroups' records and the ledger. The grid's positions are its own: cell (x, y) at index
/// y * nx + x, and the bed is a height from the grid's datum, so a lake at rest does not depend on
/// where in the world the grid stands. Every call that moves data submits and waits; `record`
/// is how a caller puts steps into a graph of its own instead.
class DeviceStep {
 public:
  DeviceStep() noexcept = default;
  ~DeviceStep();
  ENGINE_NON_COPYABLE(DeviceStep);

  /// The grid is `config`'s (nx, ny, cell_m, gravity, cfl, dry_depth_m, edges and edge_runs;
  /// rows_per_job is not read). Its carried quantities ride the water as the reference carries them
  /// (W193): moved, made by the dissipation or at fronts, faded; a carried source or an exchange
  /// with the bed is the reference's alone, and so is their account. `carried` zero, the default,
  /// makes no plane and no block and sets no constant of the pipelines. Refused with
  /// StepOptions::stored_faces, whose faces have no room for them. The edges' lists
  /// are the reference's (water_state::edge_kinds, W280), copied here: refused as the reference
  /// refuses one that does not fit its side. The state starts dry over a bed of zero, the ledger
  /// empty.
  bool create(const gfx::Device& device, const water_state::Config& config,
              const StepOptions& options, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  const water_state::Config& config() const noexcept { return config_; }
  const StepOptions& options() const noexcept { return options_; }
  u32 cell_count() const noexcept { return cells_; }
  u32 group_count() const noexcept { return groups_x_ * groups_y_; }
  /// The planes of one copy of the state: k_state_planes, and for a grid that carries quantities
  /// one each and the dissipation's.
  u32 state_planes() const noexcept {
    return config_.carried == 0 ? k_state_planes : k_state_planes + config_.carried + 1;
  }

  /// Writes the state (each span nx * ny values, rounded to float) and empties the ledger, the
  /// carried quantities and the dissipation.
  bool write_state(std::span<const f64> depth, std::span<const f64> momentum_x,
                   std::span<const f64> momentum_y, std::string* error = nullptr);
  /// Reads the state back, widened to double.
  bool read_state(std::span<f64> depth, std::span<f64> momentum_x, std::span<f64> momentum_y,
                  std::string* error = nullptr);
  /// The same as the card holds it: state_planes() * nx * ny floats, plane by plane.
  bool read_state_bits(std::span<f32> planes, std::string* error = nullptr);
  /// Carried quantity k's amount per area (its unit times m), written after write_state and read
  /// back widened (W193); refused for a quantity the grid does not carry.
  bool write_carried(u32 k, std::span<const f64> amount, std::string* error = nullptr);
  bool read_carried(u32 k, std::span<f64> amount, std::string* error = nullptr);
  /// The last step's dissipation, W/m^2, as water_state::Solver::dissipation gives it: what the
  /// scheme lost where positive, and the bed friction's work. Only a grid that carries keeps it.
  bool read_dissipation(std::span<f64> watts_per_m2, std::string* error = nullptr);
  /// The ledger, after folding in the last step's sums.
  bool read_ledger(Ledger& out, std::string* error = nullptr);

  /// The bed's heights in metres, any datum; the card holds bed_m - datum_m, taken in double and
  /// rounded once. Refused (false, nothing changed) unless it has nx * ny values.
  bool set_bed(std::span<const f64> bed_m, f64 datum_m, std::string* error = nullptr);
  /// Manning's n per cell; empty turns friction off.
  bool set_manning(std::span<const f64> manning, std::string* error = nullptr);
  /// Water added per area, m/s (negative takes); empty turns sources off. `every` > 1 applies it on
  /// a coarser clock: on one step in `every`, `every` times the step's amount. `compensate` keeps
  /// what rounding left out of each cell's depth (plane 3) and adds it to the next step's amount.
  bool set_source(std::span<const f64> source_m_per_s, u32 every = 1, bool compensate = false,
                  std::string* error = nullptr);
  /// What each baked edge imposes (W251), water_state::Inputs' two arrays: a flux edge's discharge
  /// in, m^3/s, and a stage edge's level, m, which the card holds less `datum_m` (set_bed's datum),
  /// rounded once. Read only for an edge of that kind; refused as the reference refuses them (a
  /// negative or unbounded discharge, an unbounded level). Both start at zero.
  bool set_edges(const std::array<f64, water_state::k_edge_count>& discharge_m3_per_s,
                 const std::array<f64, water_state::k_edge_count>& level_m, f64 datum_m,
                 std::string* error = nullptr) {
    return set_edges(discharge_m3_per_s, level_m, datum_m, EdgeRunValues{}, error);
  }
  /// The same with a value a run (W316): water_state::Inputs' edge_run_discharge_m3_per_s and
  /// edge_run_level_m, each side's span empty or one value a run of its list, read and refused as
  /// the reference reads and refuses them (a level, as above, less `datum_m`). A side whose list
  /// holds one flux run (one stage run) takes that run's value as its one value, the bytes of the
  /// side given it; a side holding two or more (create made room for it) reads its runs' values
  /// cell by cell, and runs the split side's path even where its runs are all one kind. Refused for
  /// a side of more than 256 runs (the edges' pass sums a run's conveyance in a workgroup's slot).
  bool set_edges(const std::array<f64, water_state::k_edge_count>& discharge_m3_per_s,
                 const std::array<f64, water_state::k_edge_count>& level_m, f64 datum_m,
                 const EdgeRunValues& runs, std::string* error = nullptr);

  /// Adds `count` steps of min(stable step, max_dt) seconds to `graph`: per step a pass choosing
  /// the step's length and the ledger's sums (one workgroup) and a pass stepping every cell. Once
  /// per graph: it imports the buffers. With `timer`, each pass is a zone ("water.dt",
  /// "water.update"); the caller brackets the frame. The state's copy flips with each step.
  void record(gfx::RenderGraph& graph, u32 count, f32 max_dt, gfx::GpuTimer* timer = nullptr);
  /// `count` steps, submitted and waited for.
  bool run_steps(u32 count, f32 max_dt, std::string* error = nullptr);
  /// A run of whole ticks (W191, docs/subsystems/water_live.md, "Where a step runs in a frame"):
  /// for each length, the time left on the card is set to it and `slots` steps of min(stable step,
  /// time left) are recorded, so the last lands on the tick's end and those after it are of no
  /// length (the state copied to the bit); then the ledger is copied into `readback` at
  /// `readback_offset` + k * sizeof(WaterLedger), where k counts the lengths that are not 0 (a
  /// length of 0 records nothing). With `timer`, one zone `zone` spans every pass. Returns the
  /// imports, for a reader in the same graph. The state's copy flips with each slot.
  StepImports record_ticks(gfx::RenderGraph& graph, std::span<const f32> lengths, u32 slots,
                           const gfx::BufferResource& readback, u64 readback_offset,
                           gfx::GpuTimer* timer, const char* zone);
  // ---- a grid a fall joins to another (W255; device_fall.h records these) ----

  /// Falls land in this grid: its source buffer is made again with three planes behind its own, the
  /// water landing on each cell (m/s) and its momentum over the density along x and y (m^2/s^2),
  /// all zero, and the step reads them. Called after create and before set_source; refused after.
  /// A grid no fall lands in keeps one plane and the step it had.
  bool accept_feet(std::string* error = nullptr);
  bool accepts_feet() const noexcept { return (flags_ & k_flag_feet) != 0u; }
  /// The cells a fall lands on (W403): with StepOptions::wet_groups their workgroups run at every
  /// step, wet or not. Until a first call every workgroup of a grid that accepts feet does; each
  /// call adds to those before it. DeviceFall::create makes it; whoever else writes the feet's
  /// planes must name every cell it writes. Nothing to do, and true, without wet_groups.
  bool add_feet(std::span<const u32> cells, std::string* error = nullptr);
  /// Whether the update runs over the wet workgroups alone: asked for (StepOptions::wet_groups) and
  /// the grid within an indirect dispatch's reach (wet_groups_fit). A larger one steps every cell.
  bool runs_wet_groups() const noexcept { return wet_; }
  /// Diagnosis: the workgroups' words as the card holds them, k_wet_words_a_group * group_count()
  /// (wet_groups.h), and how many workgroups the last update ran. Refused without that form.
  bool read_wet_groups(std::span<u32> words, u32& ran, std::string* error = nullptr);
  /// A recording pass by pass: the step's buffers, imported once a graph; one tick of `length_s`
  /// in `slots` steps, as record_ticks records it; and the last step's sums folded into the ledger,
  /// which leaves the state's bytes and the ledger's sums what they would have been.
  StepBuffers import_buffers(gfx::RenderGraph& graph) const;
  void record_tick(gfx::RenderGraph& graph, const StepBuffers& buffers, f32 length_s, u32 slots);
  void record_flush(gfx::RenderGraph& graph, const StepBuffers& buffers);
  const gfx::BufferResource& source_buffer() const noexcept { return source_; }
  const gfx::BufferResource& ledger_buffer() const noexcept { return ledger_; }

  /// Imports the state's buffers into `graph` for a reader, recording nothing.
  StepImports import_for_reader(gfx::RenderGraph& graph) const;
  /// The copy that holds the state, as recorded so far; a host that records a step again after a
  /// recording that was not submitted puts back the copy it had.
  u32 current_copy() const noexcept { return current_; }
  void set_current_copy(u32 copy) noexcept { current_ = copy & 1u; }
  const gfx::BufferResource& state_buffer(u32 copy) const noexcept { return state_[copy & 1u]; }
  const gfx::BufferResource& bed_buffer() const noexcept { return bed_; }
  /// Steps until `duration_s` has passed, the last step shortened to land on it; returns the
  /// steps taken (0 on an error). The time left is kept on the card in float. Refused (0) while a
  /// source is on a coarser clock (set_source's `every` > 1), which holds with run_steps only.
  u64 advance(f64 duration_s, std::string* error = nullptr);

  /// FNV-1a over the state's float bytes (every plane, the carried ones too); 0 on an error.
  u64 state_hash(std::string* error = nullptr);

  /// Diagnosis (docs/subsystems/water_live.md, "Two cards"): the workgroups' records and the
  /// ledger as the card holds them, copied without a flush, so the ledger's `dt` is the length the
  /// last step's length pass chose. `out` holds group_count() records.
  bool read_partials_bits(std::span<WaterPartial> out, std::string* error = nullptr);
  bool read_ledger_bits(WaterLedger& out, std::string* error = nullptr);
  /// Diagnosis: the step's length pass alone (the records to a length and the ledger's sums), with
  /// no update after it. Not read-only: the state does not move, but the ledger's length and sums
  /// are written and the records' volumes are folded in and zeroed, so a diagnosis runs it on a
  /// step it then discards, never between the steps of a run it means to compare. The two reads
  /// above are copies and change nothing.
  bool run_length_pass(f32 max_dt, std::string* error = nullptr);

 private:
  struct GraphImports;
  // One step from the current copy into the other (its length pass, its faces where stored, its
  // update); with `timer`, each pass is a zone of its own.
  void add_step(gfx::RenderGraph& graph, const GraphImports& imports, f32 max_dt,
                gfx::GpuTimer* timer);
  bool upload(const gfx::BufferResource& target, const void* data, u64 bytes, std::string* error,
              u64 offset = 0);
  bool set_remaining(f32 remaining_s, std::string* error);
  bool read_plane(u32 plane, std::span<f64> values, std::string* error);
  StepParams params(u32 from) const noexcept;
  // The wet workgroups' form (W403): its two buffers into a graph that primes or steps; the pass
  // that lists the workgroups the step's update will run; the inputs' words to the card. Each does
  // nothing without the form.
  void import_wet(gfx::RenderGraph& graph, StepBuffers& buffers) const;
  void add_mark_pass(gfx::RenderGraph& graph, const StepBuffers& buffers, const StepParams& p,
                     gfx::GpuTimer* timer);
  bool upload_wet_inputs(std::string* error);

  const gfx::Device* device_ = nullptr;
  water_state::Config config_{};
  StepOptions options_{};
  u32 source_every_ = 1;
  u32 source_phase_ = 0;  // steps since the source last applied
  u32 cells_ = 0;
  u32 groups_x_ = 0;
  u32 groups_y_ = 0;
  u32 flags_ = 0;
  u32 edges_ = 0;             // StepParams::edges
  bool ghost_edges_ = false;  // a flux, stage or critical edge or a side split by cells: edges_main
                              // runs each step
  bool by_cell_ = false;      // a side split by cells (W305), or one that may carry a value a run
                              // (W316): its kinds and runs behind the ghosts
  u32 flux_sides_ = 0;        // the sides holding a flux cell, a bit a side (set_edges)
  u32 stage_sides_ = 0;       // the sides holding a stage cell
  u32 edges_made_ = 0;        // StepParams::edges as create chose it, before values a run
  Vector<water_state::EdgeRun> runs_;  // the edges' lists; config_.edge_runs names this copy
  // A value a run (W316): the runs' block behind the kinds as the card holds it (each side's
  // valued bits, first run and run count, each edge cell's run, a value and a flux count a run),
  // which set_edges updates and uploads whole.
  Vector<u32> run_block_;
  u32 current_ = 0;  // the state copy that holds the state
  gfx::ShaderModuleHandle module_;
  gfx::ComputePipeline prime_;
  gfx::ComputePipeline dt_;
  gfx::ComputePipeline update_;
  gfx::ComputePipeline faces_x_;
  gfx::ComputePipeline faces_y_;
  gfx::ComputePipeline edges_pipeline_;
  gfx::BufferResource ghosts_;  // the edges' values, their ghosts' speeds and their ghosts
  gfx::BufferResource state_[2];
  gfx::BufferResource bed_;
  gfx::BufferResource manning_;
  gfx::BufferResource source_;
  gfx::BufferResource partials_;
  gfx::BufferResource ledger_;
  gfx::BufferResource faces_x_buffer_;
  gfx::BufferResource faces_y_buffer_;
  gfx::BufferResource staging_;  // host visible: uploads and readbacks
  // The wet workgroups' form (W403), all of it empty without: whether the step runs it, whether a
  // fall has named its cells, each workgroup's inputs as the card holds them, and its own pipeline
  // and buffers.
  bool wet_ = false;
  bool feet_named_ = false;
  Vector<u32> wet_inputs_;
  gfx::ComputePipeline mark_;
  gfx::BufferResource wet_words_;
  gfx::BufferResource wet_args_;
};

/// FNV-1a over float bytes, in order: the hash the device cases compare.
u64 hash_floats(std::span<const f32> values) noexcept;

/// Each edge's pair of `ledger` summed in double into `each` (k_edge_count's order); returns the
/// four added west to north, which is the one open sum the ledger kept before W228.
f64 open_edges_m3(const WaterLedger& ledger, f64 (&each)[k_edge_count]) noexcept;

}  // namespace engine::water_live
