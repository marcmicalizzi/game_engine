#pragma once

// A scene's live domain (roadmap W191; ADR-0080, ADR-0081; docs/subsystems/water_live.md, "A
// scene's domain"): one rectangle of the water's state, stepped on the card by the world's 60 Hz
// ticks. The scheduler counts the ticks (`water_live.ticks`, a `Derived` system at `PostPhysics`
// that appends each tick to the host's list of owed ticks); the host arms one frame's work with
// `prepare` before `begin_frame`; the step records it at the top of the frame's graph (`record`,
// which a host adapts from the renderer's frame step, ADR-0081 decision 13: this module does not
// depend on the renderer); `commit`, after the queue accepted the recording, marks it as on the
// card. The read-backs are the frame slot's own, folded when the slot is recorded again.
//
// W191's first stage (2026-11-27). Each tick is recorded whole, `slots_per_tick` sub-steps of the
// reference's step rule with the tick's length as the time left on the card, so the last sub-step
// lands on the tick's end and those after it are of no length and copy the state to the bit. The
// bytes are the same whatever the frame rate and whatever ticks a frame carried, while no tick was
// dropped and no tick ran out of slots (both counted); ADR-0081 decision 6's queue the card walks
// across shared slots is the next stage's (docs/subsystems/water_live.md, "What the first stage is
// and is not").

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <domain/gfx/render_graph.h>
#include <systems/water_live/water_live.h>

#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::sim {
class SimScheduler;
}  // namespace engine::sim

namespace engine::water_live {

/// The world's step the state advances by (ADR-0081 decision 1): never a frame, never a session's
/// own tick.
inline constexpr u32 k_tick_hz = 60;
/// The owner's decision A, as recommended (ADR-0081; not yet answered, 2026-11-27): past a quarter
/// second of owed ticks the domain freezes as it stands, every tick owed while it is frozen is
/// dropped and counted, and it resumes once what it held has been stepped.
inline constexpr u32 k_freeze_lag_ticks = 15;
/// The host's list of owed ticks, made at create (ADR-0081 decision 11: nothing grows in a frame).
inline constexpr u32 k_owed_capacity = 64;
/// The fastest world rate the state follows (ADR-0080, the owner's seventh decision: four times, to
/// start). A tick past it carries no length: the state stands while the rate lasts.
inline constexpr f64 k_fastest_world_rate = 4.0;
/// The frame slots a host may record in (the renderer's frames in flight, at most).
inline constexpr u32 k_max_frame_slots = 4;

/// The domain's grid, fixed at load.
struct DomainGrid {
  u32 nx = 0;
  u32 ny = 0;
  f32 cell_m = 0.0f;
  /// The domain's low corner in the world, metres, y up: cell (x, y) spans world x in
  /// [origin.x + x * cell_m, origin.x + (x + 1) * cell_m) and world z likewise with y; origin.y is
  /// the datum the bed is measured from.
  WorldPos origin;
};

/// **What an open edge meets** (W223; water_live.md, "An open edge meets the water beside it"): of
/// the baked waters drawn just past the edge — at a point half a cell or a cell and a half outside
/// it, abeam each of its cells — the one drawn past the most of its cells. The edge's outflow is
/// handed to that water and counted; what the water does with it is W194's ledger. No name: the
/// edge lets its water into nothing.
struct EdgeMeets {
  std::string name;
  bool channel = false;
  u32 index = 0;  // in `DomainWaters::channels`, or `bodies`
  u32 cells = 0;  // of the edge's cells, those the water is drawn past
  u32 first = 0;  // the first and last of them, along the edge from its low end
  u32 last = 0;
  u32 edge_cells = 0;  // the edge's cells
};

/// The edges in `DomainDesc::meets`' order, and their names.
enum EdgeSide : u32 { k_edge_west = 0, k_edge_east = 1, k_edge_south = 2, k_edge_north = 3 };
inline constexpr const char* k_edge_names[4] = {"west", "east", "south", "north"};
/// How far past an edge its meeting is looked for, in cells: two rows of points.
inline constexpr u32 k_meet_rows = 2;

/// **A stream that runs in** (W223; water_live.md, "A stream that runs in"): a baked channel whose
/// course ends at one of the domain's edges — its last station on the edge's line or no more than
/// `k_meet_rows` cells outside it, within the edge's length, its last stretch heading in within
/// `k_inflow_heading_deg` of the edge's inward normal — enters as a source: its discharge at that
/// station over the edge's own row of cells under the station's wet reach. Only through a wall: a
/// stream that ends at an open edge is listed and not `taken` (a source on an open edge's own row
/// draws water in through its copied ghost, W229). A course that runs on into the domain is drawn
/// there and is refused by the rule beside baked water.
inline constexpr f64 k_inflow_heading_deg = 60.0;
struct EdgeInflow {
  std::string channel;
  u32 index = 0;  // in `DomainWaters::channels`
  u32 edge = 0;   // `EdgeSide`
  u32 first = 0;  // the edge's cells it enters over, along the edge from its low end
  u32 last = 0;
  f64 discharge_m3s = 0.0;
  bool taken = true;  // a source of the domain's; false through an open edge
};

/// **What the rule beside baked water cost, by water** (W246; water_live.md, "What it costs a
/// load"): one entry for the channels together, where the scene has any, and one for each body
/// whose rough footprint reached the domain or an open edge's strip, in the order first met. Its
/// questions to the host (the rule's and the edges' meetings') and the time they took, the host's
/// first reading of the water inside that time; the channels' time also holds their footprints'
/// segment walk.
struct BakedWaterCost {
  std::string name;  // the body's; empty for the channels
  bool channels = false;
  u32 index = 0;  // in `DomainWaters::bodies`, for a body
  u64 cells_asked = 0;
  f64 ms = 0.0;
};

/// A domain as the host made it from the scene's block: the grid, the bed above the datum and the
/// depth at tick 0, cell (x, y) at index y * nx + x; the edges, and the sources as the per-area
/// rate the step takes (W211, 2026-11-28).
struct DomainDesc {
  std::string name;
  bool live = false;  // the block's tier
  DomainGrid grid;
  f64 manning = 0.0;
  Vector<f64> bed_m;
  Vector<f64> depth_m;
  // W252: the momenta at tick 0, m^2/s along world x and z (a mixed area's reach); empty: at rest.
  Vector<f64> hu_m2s;
  Vector<f64> hv_m2s;
  water_state::Edges edges{};  // walls unless the block opens them
  // W305: each edge's kinds cell by cell, in `EdgeSide` order, as water_state::Config::edge_runs
  // reads them (an empty list: the side is `edges`' one kind); LiveWater::create hands them to the
  // step, which keeps its own copy, and refuses a list that does not fit its side.
  Vector<water_state::EdgeRun> edge_runs[4];
  // W252: what each baked edge imposes (W251), in `EdgeSide` order: a flux edge's discharge in,
  // m^3/s, and a stage edge's level, a world height. Read only for an edge of that kind.
  f64 edge_discharge_m3s[4] = {};
  f64 edge_level_m[4] = {};
  Vector<f64> source_m_per_s;  // empty: no source
  f64 discharge_m3s = 0.0;     // the sources' sum, as the block gives it
  bool bed_from_ground = false;
  // W240: what asking the host's ground at every cell's centre took, alone (0 for a floor).
  f64 bed_ms = 0.0;
  std::string start_body;  // the baked body the water at tick 0 came from, or empty
  // W223: the questions the rule beside baked water asked the host, and what the rule took.
  u64 baked_cells_asked = 0;
  f64 baked_check_ms = 0.0;
  // W246: the same split by water; its cells sum to `baked_cells_asked`.
  Vector<BakedWaterCost> baked_by_water;
  // W223: what each open edge meets, in `EdgeSide` order (a wall meets nothing).
  EdgeMeets meets[4];
  // W223: the streams that run in, each a source in `source_m_per_s` and `discharge_m3s`.
  Vector<EdgeInflow> inflows;
};

/// **The scene's ground, as the host reads it** (W211; water_live.md, "A domain over a scene's own
/// ground"): the drawn ground's height at world (x, z), metres, a world y; false where there is no
/// ground there. This module names no ground and no renderer (ADR-0081 decision 13): the host
/// adapts the one it has.
struct DomainGround {
  bool (*height)(const void* context, f64 x, f64 z, f64& out_m) = nullptr;
  const void* context = nullptr;
};

/// **Whether a baked water is drawn at a world point** (W223; water_live.md, "Beside baked water"):
/// the host's one answer, from the water capability's own footprint of what it draws there (a
/// channel's sheet, a body's outline, a fill's flooded region, an open body's sea). `channel` with
/// `index` names `DomainWaters::channels[index]`, otherwise `bodies[index]`. This module names no
/// water capability (ADR-0081 decision 13): the host adapts the one it has.
struct BakedDrawn {
  bool (*at)(const void* context, bool channel, u32 index, f64 x, f64 z) = nullptr;
  const void* context = nullptr;
};

/// The scene's baked water, for the first water and the rule beside it (W211): every body and
/// every channel the scene draws baked, and where each is drawn (W223; without `drawn`, each is
/// judged by its rough footprint, which refuses more and never less).
struct DomainWaters {
  std::span<const scene::WaterBody> bodies;
  std::span<const scene::WaterChannel> channels;
  BakedDrawn drawn{};
  /// W252: the channel a mixed area's reach is (its index in `channels`), claimed and not judged by
  /// the rule beside baked water, nor taken as a stream that runs in; ~0u: none.
  u32 claimed_channel = ~0u;
};

/// The scene's block (`engine.scene.LiveWater`) to a domain: the bed a flat floor at the datum, or
/// with `bed_from_ground` the ground's height at each cell's centre less the datum (`ground` must
/// then be given, and a cell with no ground refuses the block naming its world position), with the
/// boxes and ramps on it (the highest wins at a cell's centre); the water at rest at each region's
/// level and over `start_body`'s outline at its level (the highest wins); the open edges; each
/// source spread over the cells whose centres it covers. Refused, with a sentence, for an empty or
/// uneven grid or one past 4,096 cells a side, a source that covers no cell, a `start_body` the
/// scene does not have or that does not lie wholly inside the domain, and, for a live domain, a
/// baked body or channel the block does not name whose footprint crosses or lies in the domain
/// (water_live.md, "Beside baked water").
bool domain_from_block(const scene::LiveWater& block, DomainDesc& out, std::string* error,
                       const DomainGround* ground = nullptr, const DomainWaters* waters = nullptr);

/// **The domain's wet cells at tick 0, as a ground mask region's outline** (W224; water_live.md,
/// "A mask region over a live domain"): the cells whose depth at tick 0 is above zero, written as
/// `scene::TerrainMaskCells` runs over the domain's own grid (its corner, its cells, their side).
/// Returns how many cells are wet.
u64 wet_cells(const DomainDesc& domain, scene::TerrainMaskCells& out);

/// **One pool of the domain's wet cells at tick 0** (W372; water_live.md, "A mask region over a
/// live domain"): the connected piece (four neighbours, wet as `wet_cells` counts it) holding the
/// cell under world (`x`, `z`), written over the domain's whole grid as `wet_cells` writes all of
/// them, so the pieces of every seed in an area are disjoint and together are its wet cells. False,
/// with a sentence, for a point off the domain or over a dry cell. `wet` is the piece's cells.
bool wet_piece(const DomainDesc& domain, f64 x, f64 z, scene::TerrainMaskCells& out, u64& wet,
               std::string* why);

/// The rule beside baked water alone (`domain_from_block` calls it for a live domain): false with a
/// sentence naming the domain and the body or channel. With `waters.drawn`, a water is refused only
/// where it is drawn at a cell's centre inside the domain (W223), and `cells_asked`, when given,
/// counts the questions that took; `by_water`, when given, gains them by water with their time
/// (W246, `BakedWaterCost`).
bool check_baked_water(const scene::LiveWater& block, const DomainWaters& waters,
                       std::string* error, u64* cells_asked = nullptr,
                       Vector<BakedWaterCost>* by_water = nullptr);

/// What each of the block's open edges meets (W223; `domain_from_block` calls it for a live
/// domain): `out` in `EdgeSide` order, nothing for a wall or without `waters.drawn`. A claimed body
/// (`start_body`) meets no edge. `cells_asked`, when given, grows by the questions it asked, and
/// `by_water` by the same by water (W246).
void edge_meets(const scene::LiveWater& block, const DomainWaters& waters, EdgeMeets out[4],
                u64* cells_asked = nullptr, Vector<BakedWaterCost>* by_water = nullptr);

/// The baked channels that run into the block's domain through an edge (W223; `domain_from_block`
/// calls it for a live domain and adds each as a source), in the channels' order. From the
/// channels' own stations alone: no question is asked of the host.
void edge_inflows(const scene::LiveWater& block, std::span<const scene::WaterChannel> channels,
                  Vector<EdgeInflow>& out);

/// A tick owed: its number and its length in the state's time (1/60 s times the world rate the
/// host published for it; 0 at a rate of 0 or past `k_fastest_world_rate`).
struct OwedTick {
  u64 tick = 0;
  f32 length_s = 0.0f;
};

/// The host's list of owed ticks and the owner's decision A (`k_freeze_lag_ticks`). No device.
class OwedTicks {
 public:
  /// Appends a tick, or drops and counts it: while frozen, or when the list already holds
  /// `k_freeze_lag_ticks` (which freezes the domain, once).
  void owe(const OwedTick& tick) noexcept;
  /// Moves up to `most` of the oldest ticks into `out`, in order; returns how many. Once the list
  /// is empty a frozen domain resumes.
  u32 take(u32 most, OwedTick* out) noexcept;
  void clear() noexcept;
  /// Empties the list and thaws the domain, keeping the counts (a flight's restart).
  void empty() noexcept {
    head_ = 0;
    count_ = 0;
    frozen_ = false;
  }
  u32 size() const noexcept { return count_; }
  bool frozen() const noexcept { return frozen_; }
  u64 dropped() const noexcept { return dropped_; }
  u64 freezes() const noexcept { return freezes_; }
  /// The first tick dropped, or 0.
  u64 first_dropped() const noexcept { return first_dropped_; }

 private:
  OwedTick ring_[k_owed_capacity]{};
  u32 head_ = 0;
  u32 count_ = 0;
  bool frozen_ = false;
  u64 dropped_ = 0;
  u64 freezes_ = 0;
  u64 first_dropped_ = 0;
};

struct LiveOptions {
  StepOptions step;
  /// Sub-steps recorded for every tick: enough for the domain's fastest tick, or the tick runs out
  /// and is counted (`LiveStats::overruns`). Four: a surf zone's two at the world rate, doubled.
  u32 slots_per_tick = 4;
  /// Sub-steps a frame records at most (ADR-0081's `water_live.frame.max_slots`, 16): the ticks a
  /// frame carries are `max_slots / slots_per_tick`; the rest wait on the host's list as lag.
  u32 max_slots = 16;
  /// The domain carries its foam (W193; docs/subsystems/water_live.md, "Carried quantities"): one
  /// carried quantity, water_state::foam_config's, and the step's dissipation. Off, as by default,
  /// the step is the one with neither; nothing draws the foam yet.
  bool foam = false;
  /// With `foam`: a jump that stands still feeds the foam too (ADR-0091, proposed). Off, ADR-0080's
  /// decision holds as accepted and the white below a weir or in a riffle stays dark.
  bool foam_standing = false;
  water_state::FoamWater foam_water = water_state::FoamWater::fresh;
  /// The depth the foam's bubbles are taken to, m (positive): the air a joule makes is inverse in
  /// it and fresh water's foam clears in it over a bubble's rise.
  f64 foam_plume_m = 0.25;
};

struct LiveStats {
  u64 ticks_owed = 0;       // appended or dropped by the tick system
  u64 ticks_committed = 0;  // recorded into a frame the queue accepted
  u64 ticks_read = 0;       // whose read-back was folded
  u64 ticks_still = 0;      // carried no length (a world rate of 0, or past the fastest)
  u64 substeps = 0;         // sub-steps of non-zero length, by the read-backs
  u32 most_substeps = 0;    // the most one tick took
  u64 overruns = 0;         // ticks that had not landed when their slots ran out
  u64 last_tick_read = 0;   // the last tick a read-back described
  f64 time_s = 0.0;         // the state's time, by the card's ledger at the last read-back
  u64 recordings = 0;       // recordings that recorded the step
  u64 commits = 0;          // of those, accepted by the queue
  u32 most_lag = 0;         // the longest the host's list was at a prepare
  u32 restarts = 0;         // a flight's repeats started the state again (restart)
  u64 ticks_unread = 0;     // committed ticks whose read-back a restart discarded unfolded
  // The card's ledger at the last read-back (W211): each a TwoSum pair summed in double.
  f64 source_m3 = 0.0;    // what the sources gave
  f64 open_out_m3 = 0.0;  // net out through open edges, the four below added
  f64 open_edge_m3[k_edge_count] = {};  // net out through each edge (W228), EdgeSide's order
  f64 roundoff_m3 = 0.0;  // depth added by clamping a negative round-off
};

/// The water's account read back at the end of a run (`LiveWater::read_account`, W211).
struct Account {
  f64 volume_m3 = 0.0;     // held, the depths summed in double
  f64 remainder_m3 = 0.0;  // the sources' remainders not yet added (plane 3)
  f64 max_depth_m = 0.0;
  u64 wet_cells = 0;
};

/// What one recording's reader declares and reads (the interface W192's drawing builds on): the
/// current copy of the state and the bed, as handles of `graph` and as device addresses. The state
/// is DeviceStep::state_planes() planes of nx * ny floats (depth m; hu, hv m^2/s along world x and
/// z; the source's remainder; what a domain that carries its foam adds), the bed nx * ny floats
/// above the datum.
struct StateView {
  gfx::RgBuffer state;
  gfx::RgBuffer bed;
  u64 state_address = 0;
  u64 bed_address = 0;
  u64 tick = 0;  // the last tick this recording's step records, or the last committed
};

/// One live domain on one device.
class LiveWater {
 public:
  LiveWater() noexcept = default;
  ~LiveWater();
  ENGINE_NON_COPYABLE(LiveWater);

  /// Makes the step, its read-back blocks and the host's list, and writes the bed and the water at
  /// tick 0 (submitted and waited for: a load, not a frame). False with the device's sentence when
  /// the device refuses it; the scene then runs without it (ADR-0081 decision 12).
  bool create(const gfx::Device& device, const DomainDesc& domain, const LiveOptions& options,
              std::string* error = nullptr);
  void destroy() noexcept;
  bool stepping() const noexcept { return step_.valid(); }
  const DomainGrid& grid() const noexcept { return grid_; }
  const std::string& name() const noexcept { return name_; }
  const LiveOptions& options() const noexcept { return options_; }

  // ---- the ticks ------------------------------------------------------------------------------

  /// Installs `water_live.ticks` (`Derived`, `PostPhysics`) in `scheduler`; its index.
  u16 install(sim::SimScheduler& scheduler);
  /// The world rate the host published for the ticks it steps next (ADR-0056).
  void set_world_rate(f64 rate) noexcept { world_rate_ = rate; }
  /// What the tick system does with tick `tick`: appended at the published rate's length.
  void owe_tick(u64 tick) noexcept;
  const OwedTicks& owed() const noexcept { return owed_; }

  // ---- the frame (ADR-0081 decisions 2 to 4) ----------------------------------------------------

  /// Once per frame the host hands over, before `begin_frame`: arms the next recording with the
  /// oldest owed ticks it has room for. A recording that was never committed keeps its ticks armed.
  void prepare() noexcept;
  bool armed() const noexcept { return armed_count_ != 0; }
  /// At the top of a recording (the frame step): folds the read-back slot `slot` holds from a
  /// committed recording, then, if armed, records the armed ticks. Records nothing otherwise.
  bool record(gfx::RenderGraph& graph, gfx::GpuTimer* timer, const char* zone, u32 slot,
              std::string* error = nullptr);
  /// After the queue accepted the recording made in `slot`: the armed ticks are on the card.
  void commit(u32 slot) noexcept;
  /// The reader's handles for this recording (see StateView). Imports the buffers itself when the
  /// step recorded nothing in this recording.
  StateView reader(gfx::RenderGraph& graph);

  /// After the device is idle (the end of a run): folds every read-back not yet folded, in the
  /// order committed.
  void finish() noexcept;
  /// The water's volume, m^3, as the card holds it now (reads the state back: submits and waits).
  bool read_volume(f64& volume_m3, std::string* error = nullptr);
  /// The same read, with the sources' remainders, the deepest cell and the wet cells (W211).
  bool read_account(Account& out, std::string* error = nullptr);
  /// The sources' discharge the domain was made with, m^3/s; 0 without one.
  f64 discharge_m3s() const noexcept { return discharge_m3s_; }
  const water_state::Edges& edges() const noexcept { return edges_; }
  /// The volume at tick 0, the floats the card was given summed in double.
  f64 initial_volume_m3() const noexcept { return initial_volume_m3_; }
  /// A flight's repeat (ADR-0081 decision 7): the state written back to its tick-0 water (the bed
  /// as it stands), the ledger emptied, the host's list, the armed ticks and the read-backs not yet
  /// folded cleared; the counts stay, and `restarts` says how many. Submits and waits: between
  /// frames, never in one. The ticks after it are new ticks; their numbers go on.
  bool restart(std::string* error = nullptr);
  /// The last tick committed to the card.
  u64 committed_tick() const noexcept { return committed_tick_; }
  const LiveStats& stats() const noexcept { return stats_; }
  DeviceStep& step() noexcept { return step_; }

 private:
  struct SlotRead {
    bool pending = false;
    u64 sequence = 0;
    u32 count = 0;
    u64 ticks[k_owed_capacity] = {};
  };
  void fold(u32 slot) noexcept;
  u32 ticks_per_frame() const noexcept;

  const gfx::Device* device_ = nullptr;
  DeviceStep step_;
  LiveOptions options_{};
  DomainGrid grid_{};
  std::string name_;
  f64 initial_volume_m3_ = 0.0;
  f64 discharge_m3s_ = 0.0;
  water_state::Edges edges_{};
  Vector<f64> start_depth_;  // the water at tick 0, kept for restart
  Vector<f64> start_hu_;     // W252: its momenta, or empty (at rest: `zeros_`)
  Vector<f64> start_hv_;
  Vector<f64> zeros_;
  f64 world_rate_ = 1.0;
  OwedTicks owed_;
  OwedTick armed_[k_owed_capacity]{};
  u32 armed_count_ = 0;
  f32 lengths_[k_owed_capacity] = {};
  u64 committed_tick_ = 0;
  u32 committed_copy_ = 0;
  i32 recorded_slot_ = -1;  // the slot the armed ticks were recorded in, this recording
  u64 recorded_tick_ = 0;
  u64 sequence_ = 0;
  u64 last_steps_ = 0;
  SlotRead reads_[k_max_frame_slots];
  gfx::BufferResource readback_;  // k_max_frame_slots blocks of ticks_per_frame() WaterLedgers
  // The handles this recording's step imported, for its reader.
  const gfx::RenderGraph* imported_graph_ = nullptr;
  const gfx::RenderGraph* recorded_graph_ = nullptr;  // the graph this recording's ticks went into
  StepImports imports_{};
  bool imports_valid_ = false;
  LiveStats stats_{};
};

/// **Whether this device can step a domain, asked before the scene's read decides what the domain
/// claims** (W227; water_live.md, "Beside baked water"; ADR-0081 decision 12). The domain's step is
/// made as `LiveWater::create` makes it, from the same grid, edges and options, and let go again:
/// true when the device makes it, false with `DeviceStep::create`'s sentence when it refuses (an
/// empty grid before the device is touched; an edge list that does not fit its side; a shader
/// module, a pipeline or a buffer the device will not make). Nothing of the domain's water is
/// written. A load, not a frame: it submits and waits as the step's creation does.
bool try_live_step(const gfx::Device& device, const DomainDesc& domain, const LiveOptions& options,
                   std::string* why = nullptr);

/// The same trial from the scene's block, before the scene's water is read: the domain made by
/// `domain_from_block` from the block's grid and edges alone, with no ground (the bed is a floor),
/// no start body and no baked water asked, since the step is made from none of them. A block that
/// `domain_from_block` refuses is refused with its sentence and the device is not touched; the load
/// that reads the block again refuses it the same way.
bool try_live_step(const gfx::Device& device, const scene::LiveWater& block,
                   const LiveOptions& options, std::string* why = nullptr);

}  // namespace engine::water_live
