#pragma once

// The channels capability (ADR-0027; docs/subsystems/channels.md, roadmap W86): the drainage of a
// region's ground, the channels it carries, and what dresses them.
//
// **What it is.** A placement generator, "channels", that routes the flow over a lattice of the
// ground it is handed (the pits filled, D8 directions, contributing area, all in integers so every
// toolchain agrees), begins a channel where contributing area times slope crosses Montgomery and
// Dietrich's threshold, follows the links downstream, gives each point a bankfull width and depth
// from its area by the downstream hydraulic geometry, low-passes the line off the lattice and bends
// it by Leopold and Wolman's meander rule where the slope allows, and places the bed's gravel skin,
// the bars of finer sediment and the cut-soil banks along it as closed meshes the mesh generator
// "channel" builds through the derived-data cache. The ground already holds the trough (the erosion
// model cut it), so the generator **dresses** it and never cuts it.
//
// **What it is not.** It moves no water and edits no ground. The water a channel carries is drawn
// by the water capability from the description this writes (`water_channels_json`,
// `engine.scene.WaterChannel`), and the subcommand `engine-content channels` writes it from the
// same network the generator places (`plan_channels` is the one function both call).
//
// **Determinism.** A function of the layer, the world seed and the ground's answers at the
// lattice's whole millimetres: heights are taken to the micrometre as integers, the fill and the
// routing order are total orders over (height, index), and the job system only fills the height
// lattice, each row by itself, so the network is the same bytes at any thread count and any tile
// order. A recipe's file is its canonical JSON, keyed by its hash, so a container is the same bytes
// from every toolchain.
//
// Checklist (ADR-0027 decision 2), and where each item is:
//   [x] schema types      schemas/channels.schema, engine_schema_library
//   [ ] scheduler entry   not needed: nothing ticks; the network is decided when a scene is read
//   [ ] render passes     not needed: the meshes are scene instances like any placement's
//   [x] derived data      the mesh generator "channel" (`.channel.json` recipes, the cache)
//   [ ] protocol methods  not needed
//   [ ] tunables          not needed: every number is the layer's
//   [x] LOD policy        the cluster LOD DAG of each piece; nothing per tier
//   [x] determinism       above
//   [x] zero cost unused  a scene with no `channels` entry never calls it (the registry)
//   [x] docs, tests, size table

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/math/world.h>
#include <domain/assets/gltf.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>

#include <schemas/channels.h>
#include <string>

namespace engine::jobs {
class JobSystem;
}
namespace engine::materials {
struct Pack;
}

namespace engine::channels {

// Bumped when a change makes an old network or recipe wrong: it is in every recipe's hash.
// 2 (W89): the bed is the cut's flat bed and no bank piece is placed.
// 3 (W90): pieces by reach (boulder steps, nothing on bedrock and colluvial), mouths, confluences.
// 4 (W91): steps on step-pool reaches alone, cascade clusters, knickpoints, the line in its trough.
// 5 (W93): the section follows the bends (the bed toward the outer bank, the bars the ground's own
//    point bars with a skin on them), the flood bed.
// 6 (W93, continued): no bed slab and no bar skin; the boulders alone are placed.
// 7 (W93, continued): the kinks low-passed out of every line, a steep line's wander, the pool
//    downstream of its bend's apex, the steep reaches' section, boulders at a step's banks.
// 8 (W97): the bed's sediment in the plan, and the clasts above `clast_min_mm` laid on the bed,
//    the bars and the banks' feet as one merged mesh a tile; the steps' domes are clasts.
// 9 (W97b): a tile's piece handed with the tile (no recipe file written), its stones of four
//    lithologies in two tones as material constants, a DAG a material, no pack set applied.
// 10 (W116): a line across a slope is seated under its lower bank (`ChannelLink::seat`), its flood
//    bed reaches no further than the ground holds its level, and the line is moved toward a bank
//    only where the move finds one.
// 11 (W121): a link that ends in a body is cut to the body's own level and nowhere under it
//    outside the body (its base level), and a mouth's fan begins below a cliff.
// 12 (W122): a hollow deeper than the breach limit is a body of the plan or a sink and no line
//    crosses it; a link's bed never rises downstream, in itself or across a junction; the cut's
//    top widens with what the bed is held under its section; the seat reads no bank past a step.
// 13 (W122, to the gate): what moved a plan's content inside 12 without moving it (a hollow's
//    catchment read at its spill, the fan's running minimum, the sill held by every link that
//    begins on a lake's lip), and with them a line's turn bounded after its points are moved, a
//    mouth for a line that ends at an authored body under its spill, a body of the plan written
//    with its own look, and a dry hollow's floor.
// 14 (W122, the same night): that mouth asked of the cell under the line's last point, so a
//    line the shorelines split off (it holds no cells) ends in the body too; the forest had
//    been planned under 13 by then, so the constant moved rather than its plan be deleted.
// 15 (W122, the same night): the links that met at a confluence whose trunk a body took whole
//    end in that body, at its level (what the forest's two lines at mark 8 were; 14 had been
//    cooked by then).
// 16 (W140): a steep line held to its trough on both sides (a point standing more than half a
//    depth under the trough has left it down the hillside), and a knickpoint's foot seated by its
//    own read (channels.md, "A line across a slope"). The plan file's layout is unchanged.
inline constexpr u32 k_channels_version = 16;

// **The bed's surface sediment at a point** (W97; channels.md, "Bed sediment"; the sources in
// docs/experiments/channels.md, "Bed sediment"): the surface grain-size distribution a pebble count
// would give there, lognormal in size (Bunte & Abt 2001), its median from the bankfull flow that
// just moves it (Lamb, Dietrich & Venditti 2008) under the reach's relative roughness (Montgomery &
// Buffington 1997), its sorting by reach, the clasts' roundness by how far the network has carried
// them (Domokos et al. 2014), the share of the bed's surface under clasts drawn as geometry, and
// where a point bar lies on the inner bank, how far along it from head to tail (the bar fines that
// way: Rice & Church 2010). What the water (S101) reads of the bed is `d50_m` and `d84_m`.
struct ChannelSediment {
  f32 d16_m = 0;
  f32 d50_m = 0;
  f32 d84_m = 0;
  f32 sorting = 0;      // sigma, phi units: D84 / D50 = D50 / D16 = 2^sorting
  f32 roundness = 0;    // 0 angular to 1 rounded
  f32 cover = 0;        // share of the bed's surface under clasts of `clast_min_mm` or larger
  f32 bar = -1;         // on a point bar's run: 0 at its head to 1 at its tail; -1 none
  f32 transport_m = 0;  // channel length upstream of the point, along the network
};

// A point of a channel's line, downstream order: where it is (y the ground under it, metres), its
// bankfull width and depth, the bed's fall per metre there, and the contributing area.
struct ChannelPoint {
  WorldPos at{};
  f32 width_m = 0;
  f32 depth_m = 0;
  f32 slope = 0;
  f32 area_m2 = 0;
};

// A link: the stretch of channel between a head or a junction and the next junction or the region's
// edge. `cells` are lattice indices downstream, the first the link's start and the last the
// junction (shared with the link below) or the outlet; `line` is the resampled, smoothed, meandered
// line.
struct ChannelLink {
  Vector<u32> cells;
  Vector<ChannelPoint> line;
  f64 length_m = 0;   // of `line`
  f64 slope = 0;      // the link's mean fall per metre along its cells, from the ground
  f64 meander = 0;    // the share of the meander amplitude the slope allowed, 0 to 1
  bool head = false;  // the link begins at a channel head
  u64 seed = 0;
  // The contributing area at the link's last cell, in lattice cells: what orders the junctions,
  // kept on the link so a plan read from its file (which holds no lattice) orders them the same.
  u32 area_end = 0;
  // **W90** (channels.md, "Reaches", "Mouths", "Confluences"), one per point of `line`:
  Vector<u8> reach;        // the reach's `ChannelReach` code
  Vector<f32> step_depth;  // how far a step-pool's pool lowers the cut's bed below its line, m
  Vector<f64> bed;  // the cut's bed, metres: the thalweg's, the steps', the fan's, the grade's
  // **W116** (channels.md, "A line across a slope"), one per point of `line`: how far the section's
  // top of bank stands under the ground at the line, metres — the ground at the line less the
  // ground at its lower bank top, where that is lower. The section is seated by it: its top, its
  // bed, its flood bed and the water in it stand that much lower, so the downhill bank stands over
  // all of them. 0 where both bank tops stand at or over the ground at the line.
  Vector<f32> seat;
  // The steps' crests (indices into `line`) and their heights: where the boulders stand.
  Vector<u32> step_at;
  Vector<f32> step_height;
  // **W91** (channels.md, "Reaches"): a cascade's boulder clusters (indices into `line`) and their
  // clasts' size, metres; 1 at each point of a knickpoint, where the cut's bed follows the ground
  // and the water falls; the knickpoints; the stretches still at 45 degrees or steeper away from a
  // knickpoint after the chute's limit; the points of `line` the trough test drew back.
  Vector<u32> cluster_at;
  Vector<f32> cluster_size;
  Vector<u8> knick;
  u32 knickpoints = 0;
  f64 lip_convexity = 0;  // the knickpoints' second differences at their lips, summed
  u32 steep_left = 0;
  u32 trough_pulled = 0;
  // W93 (channels.md, "A line across a slope"): the points moved across the line so that neither
  // bank's ground stands more than half a depth under the line's.
  u32 bank_moved = 0;
  // **W93** (channels.md, "The section", "The flood bed"), one per point of `line`: the section's
  // asymmetry, -1 to 1 — positive where the line bends left (toward (-dz, dx)), so the point bar
  // is on the left and the cut bank and the thalweg on the right; 0 at a riffle, and on a steep
  // reach an irregular wander of the thalweg between the banks; how much wider the cut is than
  // the hydraulic geometry's width, as a share of it (`swell`: up to half `riffle_widening` wider
  // at a riffle and narrower at a pool's apex, half `step_widening` narrower at a step's crest and
  // wider over its pool, 0 where a reach has neither); the flood bed's reach from the line each
  // side, metres (0: none); and the entrenchment ratio measured there (the flood-prone width over
  // the bankfull width; 0 where it was not measured).
  Vector<f32> asym;
  Vector<f32> swell;
  Vector<f32> flood_left;
  Vector<f32> flood_right;
  Vector<f32> entrenchment;
  // **W122** (channels.md, "Hollows"), one per point of `line`: how much wider than its section
  // the cut's top is, metres, where the bed is held through a lip more than a thalweg under the
  // section's own depth and the ground beside the line stands high enough to carry the banks out.
  Vector<f32> widen;
  // **W97** (channels.md, "Bed sediment"), one per point of `line`: the bed's surface sediment.
  Vector<ChannelSediment> sediment;
  // The points the water and the pieces run to: `line.size()`, less for a tributary whose last
  // points lie within the trunk's banks.
  u32 keep = 0;
  // The link this one joins as a tributary (its index), or ~0u.
  u32 trunk = ~0u;
  // Ends at a water body's shoreline (the last point), whose level is `mouth_level`; begins at
  // one (a lake's outlet).
  bool mouth = false;
  bool outlet = false;
  f64 mouth_level = 0;
  // W121: the level of the body an outlet begins in (its first point is that body's shoreline),
  // which its cut stands under nowhere the ground stood over it; 0 for a link that is no outlet.
  // W122: for a body of the plan it is the body's sill, two centimetres over its level.
  f64 outlet_level = 0;
};

// **A hollow of the ground, and what the plan made of it** (W122; channels.md, "Hollows"; the
// grounding in docs/experiments/hollows.md). A hollow is a pit the fill raised: the cells
// connected under one spill. Its `spill_m` is the ground at the cell the flood entered it from
// (the lowest point of its rim, on the lattice), its `floor_m` its lowest cell's ground, its area
// and volume what lies under the spill, its catchment the area that drains through its spill.
enum class HollowKind : u8 {
  // No deeper than `breach_max_m`: the lines cross it, their bed carried through its lip.
  Breached = 0,
  // A standing body of the plan at `level_m` (the spill less `basin_notch_m`), with an outlet.
  Lake = 1,
  // A scene's own body stands in it more than `breach_max_m` under its spill: the body is where
  // the hollow's water ends, and nothing leaves it. `level_m` is the body's.
  AuthoredTerminal = 2,
  // No water stands in it: the author named it dry (`ChannelLayer.basins`), or its losses take
  // all its inflow. Its lowest cell is where its lines end.
  Dry = 3,
  // Deeper than the limit and under `basin_min_area_m2`: breached all the same.
  DeepBreach = 4,
  // Its inflow does not cover its water's losses at the spill: a body of the plan at the level
  // where the two are equal, `level_m`, with no outlet.
  Terminal = 5,
  // A scene's own body stands in it within `breach_max_m` of its spill: the author's lake, with
  // the outlet it had.
  Authored = 6,
  // The author named it `infilled`: a lake that silted up. The hollow is ground, filled flat to
  // its spill (`fill_*`: the floor, which the plan writes as a ground edit), and the lines cross
  // it as they cross any ground. `level_m` is the floor's, the spill.
  Infilled = 7,
};
struct Hollow {
  HollowKind kind = HollowKind::Breached;
  f64 level_m = 0;  // the water's, for a kind that holds any; else the spill
  f64 spill_m = 0;
  f64 floor_m = 0;
  f64 floor_x = 0, floor_z = 0;  // the lowest cell, world metres
  f64 spill_x = 0, spill_z = 0;  // the cell the flood entered it from
  f64 area_m2 = 0;               // under the spill
  f64 volume_m3 = 0;             // under the spill
  f64 catchment_m2 = 0;          // what drains through the spill, the hollow itself included
  f64 extent_m = 0;              // the farthest cell from the lowest, in x or z
  // The balance at the year's mean, m3/s: what runs in (the runoff over the catchment less the
  // water's own area, and the named sources) and what the water loses at the level it stands at
  // (evaporation and seepage over its area, and the basin's leak). A lake's outlet carries the
  // difference; a body with none stands where the two meet.
  f64 inflow_m3s = 0;
  f64 loss_m3s = 0;
  // A body of the plan's own water: its area and volume under `level_m`, on the lattice (a
  // shallow pond a notch under its spill floods far less than its hollow does under the spill).
  f64 water_m2 = 0;
  f64 water_m3 = 0;
  std::string name;  // a body's name (the plan's or the author's `basins` entry)
  // **An infilled hollow's floor** (channels.md, "A dried lake's floor"): a grid of heights on
  // the plan's own lattice, `fill_nx` by `fill_nz` points from the corner (`fill_x_mm`,
  // `fill_z_mm`), rows of x in order of z, each whole millimetres over `level_m`: 0 on the
  // hollow's own cells and on the cells of its rim (so the floor runs flat to its walls, with
  // no slot between, and raises nothing over the level), and `k_fill_none_mm` everywhere else,
  // far under any ground, so the edit raises nothing there. Empty on every other kind.
  i64 fill_x_mm = 0, fill_z_mm = 0;
  u32 fill_nx = 0, fill_nz = 0;
  Vector<i32> fill_mm;
  f64 depth_m() const noexcept { return spill_m - floor_m; }
  // Whether the plan writes a body for it.
  bool body() const noexcept { return kind == HollowKind::Lake || kind == HollowKind::Terminal; }
};
// What the fill found and the plan did with it. `hollows` holds every hollow that is not simply
// breached, deepest first within a kind's order of discovery (by lowest cell); the breached ones
// are counted.
struct ChannelHollows {
  Vector<Hollow> hollows;
  u32 breached = 0;          // pits deeper than a millimetre, no deeper than the limit
  f64 breached_max_m = 0;    // the deepest of them
  f64 breached_area_m2 = 0;  // their area under their spills
  u32 passes = 0;            // how many times the fill ran
};

// What the water bodies did to a network (W90): the links that end at a shoreline, the links
// dropped whole (begun under a body and never out of it), the outlets split off, and the points
// taken out from under the water.
struct ChannelWaterCounts {
  u32 mouths = 0;
  u32 dropped = 0;
  u32 outlets = 0;
  u32 confluences = 0;
  u64 points_removed = 0;
};

// The network over a layer's region: the lattice, its routing, and the links.
struct ChannelNetwork {
  u32 width = 0;  // lattice points along x
  u32 depth = 0;  // along z
  i64 x_mm = 0;   // point (0, 0), world millimetres
  i64 z_mm = 0;
  i64 spacing_mm = 0;
  Vector<i64> ground_um;      // the ground, micrometres
  Vector<i64> filled_um;      // the ground with its pits filled (Barnes et al. 2014, with epsilon)
  Vector<u32> receiver;       // D8 steepest descent over `filled_um`; ~0u at the region's edge
  Vector<u32> area_cells;     // contributing area, in cells (the cell itself counted)
  Vector<u8> channel;         // 1 where a channel runs
  Vector<u32> heads;          // channel heads, ascending index
  Vector<ChannelLink> links;  // by their first cell, ascending
  f64 length_m = 0;           // every link's line, summed
  ChannelWaterCounts water;   // W90
  // W122: the hollows, and over the lattice (empty in a plan read from its file) 1 + the index of
  // the plan's body whose water stands over each cell, 0 where none does.
  ChannelHollows basins;
  Vector<u32> body_of;
  f64 area_m2() const noexcept {
    const f64 s = static_cast<f64>(spacing_mm) / 1000.0;
    return static_cast<f64>(width - 1) * s * static_cast<f64>(depth - 1) * s;
  }
};

// The layer's numbers in range, and its region aligned to its spacing. False with a sentence.
bool layer_in_range(const ChannelLayer& layer, std::string& error);

// **The one function** the generator and `engine-content channels` both call: the network over the
// layer's region standing on `ground`. `jobs` (nullable) samples the lattice a row a job; the
// result does not depend on it. `seed` is mixed into every link's (the world seed for the
// generator). Refuses an absent or non-finite ground and an exceeded budget; `out` clears on error.
// `water` (nullable; W90): the scene's water bodies, read through `Exclusion::excluded_mm`'s water
// kind — a link ends at the first shoreline it meets (a mouth), a link begun under a body is
// dropped, and what leaves a body again is an outlet of its own; null, or with no bodies, nothing
// is cut.
bool plan_channels(const ChannelLayer& layer, const scene_gen::Ground& ground, u64 seed,
                   jobs::JobSystem* jobs, ChannelNetwork& out, std::string& error,
                   const scene_gen::Exclusion* water = nullptr);

// **The plan** (channels.md, "One plan"; W93, the proof of concept's solver needs 2.1 item 9): the
// network of a layer over the ground **before its cuts**, made once and kept as a derived file,
// `<derived-data root>/channels/plan-<key>.channel-plan`. Everything that needs a channel's line
// reads this one object: `terrain_cuts_json` (the cut), `water_channels_json` (the water's
// description, and through it the exclusion's corridor) and `place_pieces` (what the generator
// still places). `network` holds the links, the heads and the counts; the lattice's own arrays
// (heights, fill, receivers, areas) are in it when the plan was made by this call and empty when
// it was read, since no reader of a plan asks them.
//
// **The key** is what the plan was made from: the layer (every field but `plan`), the world's
// seed, `k_channels_version`, the ground's heights at every point of the layer's lattice to the
// micrometre and whether a water body covers each. A layer that names no plan is keyed that way
// from the ground it is handed, which must then be the ground before any cut; a hit reads the
// file and plans nothing. **A layer on a cut ground names its plan** (`ChannelLayer.plan`, the
// key `engine-content channels` printed, 16 hexadecimal digits): the cut ground's heights are not
// what the plan was made from, so the key cannot be made again from them, and the generator
// never plans over a ground its own cuts lowered. A named plan that is not in the directory, or
// that records another layer or seed than the entry's, is refused with the command that makes it.
struct ChannelPlan {
  u64 key = 0;
  u64 layer_hash = 0;  // `plan_layer_hash` of the layer it was made from
  u64 seed = 0;        // the world's seed it was made with
  ChannelNetwork network;
  bool planned = false;  // made by this call (a miss); false: read from its file
};
// Over the layer's canonical JSON with `plan` cleared, and `k_channels_version`.
u64 plan_layer_hash(const ChannelLayer& layer);
// "<dir>/plan-<key as 16 lower-case hex digits>.channel-plan".
std::string plan_path(std::string_view dir, u64 key);
std::string plan_key_text(u64 key);
// Where the capability's derived files live: `<ddc>/channels`, `ddc` the host's root when it named
// one, else the repository's found from `scene_dir`, else `<scene_dir>/ddc` — the rule the
// generator's recipes always had. Made when it is not there, unless `make` is false, which names it
// alone (a host that keeps nothing; W459). False with a sentence.
bool derived_dir(std::string_view ddc, std::string_view scene_dir, std::string& out,
                 std::string& error, bool make = true);
// **The one way to a plan.** `context` is what a generator is handed: its ground, the world's
// seed, the job system (asked only on a miss) and the exclusion whose water bodies end a link at a
// shoreline. With `layer.plan` empty: keys the plan from the ground, reads it on a hit, plans and
// writes it on a miss; with `context.keep` false it neither looks for the plan nor writes it
// (scene_gen.md, "The derived-data root"; W459). With `layer.plan` a key: reads that file, whatever
// `context.keep` says, and plans nothing, whatever the ground. `dir` is `derived_dir`'s.
bool ensure_plan(const ChannelLayer& layer, const scene_gen::Context& context, std::string_view dir,
                 ChannelPlan& out, std::string& error);
// The file's bytes for a plan, and a plan from them: the same bytes from every toolchain (integers
// and IEEE bits, little-endian), closed by a hash of the whole. `read_plan` refuses a file that is
// short, of another version, or whose arrays disagree with one another.
std::string plan_bytes(const ChannelPlan& plan);
bool read_plan(std::string_view bytes, ChannelPlan& out, std::string& error);
// How many times this process has run the planner (`plan_channels`): what a test holds a cached
// load to.
u64 plans_made() noexcept;

// The reach of a fall per metre by the layer's bounds (Montgomery & Buffington 1997); `colluvial`
// picks colluvial over bedrock above `slope_steep`.
ChannelReach reach_of(const ChannelLayer& layer, f64 slope, bool colluvial);

// **The description the water draws** (`engine.scene.WaterChannel` version 1, declared by the water
// capability): one object per link whose last point drains at least `min_area_m2`, in link order,
// each `{name, points, width_m, depth_m, slope, seed}` — `points` the line as `worldpos`, y the
// water's surface at `stage` of the bankfull depth over the bed, `depth_m` that water's depth, the
// bed below the surface by it — as a JSON array. `cut` (W89): the bed is the cut's
// (`terrain_cuts_json`) and the stage a share of its thalweg depth, so the surface lies inside the
// banks the cut makes; without it the surface stands on the ground as W86 laid it. `ground`
// (nullable; W91, channels.md "Invariants"): the ribbon is fitted to it — an edge over lower
// ground is drawn in to where the ground meets the surface, the point moved and its width
// narrowed to the two edges, or where the bed itself stands over the downhill ground the surface
// lowered under it — and each block carries `fit`, one code a point (0 as planned, 1 narrowed, 2
// lowered); `water` (nullable) the bodies whose points are left as they are, and which **cover** a
// ribbon's ends: a run of points at either end of a ribbon lying inside a body's outline with its
// surface under the body's level (or under an open body's level anywhere) is trimmed off, since the
// body's own water stands over it (W91 continuation, channels.md "Mouths"); a ribbon left with
// fewer than two points is not written. `trim` (nullable) counts what that took. A layer whose
// `bank_width_widths` or `bank_width_m` is not the default writes both on every block (T78), which
// is how the placements' exclusion reads the bank's reach; at the defaults neither is written.
struct RibbonTrim {
  u64 points = 0;      // points trimmed off the ribbons' ends
  u64 blocks = 0;      // ribbons that lost any
  u64 dropped = 0;     // ribbons left with fewer than two points, so not written
  u64 mouth_fans = 0;  // mouths whose trailing (fan) points were trimmed
  // Each trimmed point (x, the water's surface there, z), for the caller to name the body.
  Vector<WorldPos> at;
};
JsonValue water_channels_json(const ChannelLayer& layer, const ChannelNetwork& network,
                              f64 min_area_m2, f32 stage, bool cut = false,
                              const scene_gen::Ground* ground = nullptr,
                              const scene_gen::Exclusion* water = nullptr,
                              RibbonTrim* trim = nullptr);

// **The cuts** (`engine.scene.TerrainCut`, the `tiles` block's `cuts`; channels.md, "The cut";
// W89): one object per link of the network (every link, the rills' too), in link order, each
// `{name, points, width_m, depth_m, bank_slope}` — `points` the line with y the top of the bank
// (the ground under the line), `width_m` the bankfull width, `depth_m` the bed below the top: the
// section's thalweg (`bank_slope`'s trapezoid of the hydraulic geometry's area), the bed held at
// its running minimum down the line (W122: it never rises downstream), and `width_m` wider than
// the section by `ChannelLink::widen` where a breach is held deep — as a JSON array.
JsonValue terrain_cuts_json(const ChannelLayer& layer, const ChannelNetwork& network);

// **The plan's standing bodies** (W122; channels.md, "Hollows"): one `engine.scene.WaterBody` a
// hollow the plan stands water in (`Hollow::body`), in the hollows' order, each `{name, level_m,
// shape: {fill: {seed, max_extent_m}}}` — seeded at the hollow's lowest cell, the extent the
// hollow's own reach from it and a margin — for the scene's `water`, where the water capability
// floods it over the ground as it does any body that fills. **Its look is its size's** (W122;
// channels.md, "A lake's look"; the grounding in docs/experiments/hollows.md): `wind_m_s` the
// layer's `basin_wind_m_s` times the cube root of Hondzo & Stefan's sheltering by area (none
// written at 0), `wet_m` a sand's capillary rise and that wind's fetch-limited wave over the
// body's own reach, `shore_m` and `depth_fade_m` by its area and its mean depth, `seed` its
// place in the list. Every other field is the body's default, the author's to set on the block.
JsonValue plan_bodies_json(const ChannelLayer& layer, const ChannelNetwork& network);

// **A dried lake's floor** (W122; channels.md, "A dried lake's floor"): one
// `engine.scene.TerrainEdit` of mode `Fill` an infilled hollow, in the hollows' order — a patch
// over the hollow's box whose grid is the hollow's floor (`Hollow::fill_mm`) — for the `tiles`
// block's `edits`, before the cuts: the ground is raised to the floor, and the cuts of the lines
// that cross it are made in it. Empty for a plan with no infilled hollow.
inline constexpr i32 k_fill_none_mm = -1'000'000;
JsonValue terrain_fills_json(const ChannelLayer& layer, const ChannelNetwork& network);
// **The ground with the plan's floors in it**: `base` raised to every infilled hollow's floor,
// by the edit's own rule (the grid's bilinear surface where it stands over the ground). What
// the planner lays its lines on after the hollows are decided, and what a reader of the plan
// that holds the ground **before its edits** asks in its place (`engine-content channels`); a
// host's ground has the edit in it already. `held` must outlive the returned ground; with no
// infilled hollow the result is `base` itself.
struct FlooredGround {
  scene_gen::Ground base;
  const ChannelNetwork* network = nullptr;
};
scene_gen::Ground floored_ground(const ChannelNetwork& network, const scene_gen::Ground& base,
                                 FlooredGround& held);

// **The rule, measured on a plan** (W122; channels.md, "Hollows"): a link climbs where its bed's
// line — the cut's bed with a step-pool's own pool taken back out, since a pool below a step is a
// hollow the reach is made of — stands over the same line a point upstream by more than a
// millimetre. `trench` is how far the bed is held under its section's own depth (the top less the
// thalweg): what a breach digs.
struct HollowStats {
  u32 links = 0;         // links with a line
  u32 climbing = 0;      // of them, those whose bed's line rises anywhere
  f64 rise_max_m = 0;    // the largest single rise between two neighbours
  u32 rise_link = ~0u;   // and its link
  f64 trench_max_m = 0;  // the deepest hold under the section
  u32 trench_link = ~0u;
  f64 trench_line_m = 0;  // metres of line held more than a thalweg under its section
  u32 ends_higher = 0;    // links whose last bed stands over their first
};
HollowStats measure_hollows(const ChannelLayer& layer, const ChannelNetwork& network);

// **The bed's material** (channels.md, "The flood bed"; W93): each stretch of bed — the cut between
// its bank tops and its flood bed — as an `engine.scene.TerrainMaskRegion` naming the layer's
// `bed_material`, in link order: what the terrain's `masks.regions` take so the bed is drawn with
// the ground's own material and not a mesh laid on it. Empty for a layer that names no material.
JsonValue bed_regions_json(const ChannelLayer& layer, const ChannelNetwork& network);

// **What the water's description draws, measured** (W91; channels.md, "Against the proof of
// concept"): over `WaterChannel` blocks as `water_channels_json` writes them, against the ground
// (the ground before any cut: a cut only lowers it, so a ribbon edge over it is over the cut ground
// too). A stretch is a fall as the water draws one (water.md, "Channels": its surface drops at
// least its horizontal run, 45 degrees); a fall is a run of such stretches. A ribbon edge is a
// point's surface carried `k_ribbon_half_widths` of its width across the line each way, across the
// mean of its two stretches' headings as the water's mesher lays a section; a point under a water
// body (`water`, nullable) is left out, since the body stands over it.
inline constexpr f64 k_ribbon_half_widths = .75;  // half the width and the water's 0.25 past it
struct WaterStats {
  u64 points = 0;
  u64 stretches = 0;
  u64 stretches_by_reach[7] = {};
  u64 fall_stretches = 0;
  u64 fall_stretches_by_reach[7] = {};  // by the reach of the stretch's upstream point
  u64 falls = 0;                        // runs of fall stretches
  f64 highest_fall_m = 0;               // the largest single stretch's drop
  u64 edges = 0;                        // ribbon edges measured (two a dry point)
  u64 edges_above_005 = 0;              // standing more than 5 cm over the ground beside them
  u64 edges_above_03 = 0;               // more than 0.3 m
  f64 edge_max_m = 0;                   // the most, and where
  WorldPos edge_max_at{};
  std::string edge_max_block;
  // Within `border_m` of the region's edge, where the routing's outlet is the region's border and
  // a line may run along it: counted apart, with the blocks they belong to.
  u64 border_edges_above_005 = 0;
  f64 border_edge_max_m = 0;
  Vector<std::string> border_blocks;
  // `depth_m` entries that are not positive, which the water capability refuses (W91
  // continuation: v36's link 690 wrote five at its fan), and the first block holding one.
  u64 depths_not_positive = 0;
  std::string depth_block;
};
// `region` (nullable): min x, min z, max x, max z of the layer's region.
WaterStats measure_water(const JsonValue& blocks, const scene_gen::Ground& ground,
                         const scene_gen::Exclusion* water = nullptr, const f64* region = nullptr,
                         f64 border_m = 0);

// **The section against the hillside** (W116; channels.md, "A line across a slope"): the rule is
// that at every point of a link nothing of the cut's section stands over the ground beside it by
// more than `k_seat_bound_m` — the top of the bank (and with it the bed, the bars and the water
// under it) over the ground at its lower bank top, and the flood bed's level over the ground at
// its outer edge. Each point of every kept stretch at least `bar_min_width_m` wide is read across
// the line's heading over a width, at the section's half width (`bend_section`'s, with its swell)
// and at each side's flood reach (a fan, a knickpoint and a tributary's confluence grade are not
// read: a body's level or the trunk stands over their banks), against `ground` (the ground before
// any cut: a cut only lowers,
// so where the section stands over that ground the cut leaves it standing in the air). The
// section is the trapezoid or triangle the cut writes, its faces rising to its top at the bank
// tops, so on ground that is a plane across a width a section whose top holds holds everywhere
// between the line and its banks.
inline constexpr f64 k_seat_bound_m = .02;
struct SeatStats {
  u64 points = 0;       // points read
  u64 bank_over = 0;    // whose top stands over the lower bank's ground by more than the bound
  f64 bank_over_m = 0;  // the most, and where
  WorldPos bank_over_at{};
  f64 bank_over_line_m = 0;  // metres of line with a top over the bound
  u64 flood_sides = 0;       // sides with a flood bed read
  u64 flood_over = 0;  // whose level stands over the ground at its edge by more than the bound
  f64 flood_over_m = 0;
  WorldPos flood_over_at{};
  f64 seat_max_m = 0;  // the largest `ChannelLink::seat`, and the metres of line seated at all
  f64 seated_line_m = 0;
};
SeatStats measure_seat(const ChannelLayer& layer, const ChannelNetwork& network,
                       const scene_gen::Ground& ground);

// One placed piece (W97: every clast of one world tile, merged): where its frame stands (the
// tile's corner, whole millimetres; y the lowest clast centre's whole millimetre), its world tile,
// its recipe and a stable id within the entry (the tiles' order by z, then x).
struct PlacedPiece {
  WorldPos origin{};
  scene_gen::TileCoord tile{};
  ChannelPiece recipe;
  u32 id = 0;
};
// **A clast in a recipe** (`ChannelPiece::clasts`, `k_clast_ints` integers each; channels.md,
// "The clasts"): its centre, millimetres from the piece's origin; the lowest ground under its
// footprint, the same frame; its half axes a >= b >= c, millimetres; its a axis's horizontal
// direction (x, z) and the tangent of its a-b plane's dip upstream, in ten-thousandths; its
// roundness in thousandths; and the seed its facets are cut from. The b axis's horizontal
// direction is (a.z, -a.x), downstream; the plane through a and b rises downstream by `dip`.
inline constexpr u32 k_clast_ints = 12;
struct Clast {
  i64 x_mm = 0, y_mm = 0, z_mm = 0;
  i64 ground_mm = 0;
  i64 a_mm = 0, b_mm = 0, c_mm = 0;
  f64 ax = 1, az = 0;  // unit
  f64 dip = 0;         // tangent
  f64 roundness = 0;
  u32 seed = 0;
  // Whence it came, kept by `place_pieces` for tests and statistics (not in a recipe): 0 the bed,
  // 1 a point bar's inner bank, 2 a bank's foot, 3 the flood bed, 4 a step's keystone, 5 a
  // cascade's cluster.
  u8 zone = 0;
  f32 bar = -1;  // the sediment's `bar` where it lies on a bar
  u32 link = 0;
  u32 point = 0;  // the station (point of the link's line) it was drawn at
};
inline constexpr u32 k_clast_zones = 6;
Clast clast_of(const ChannelPiece& piece, u32 index);
inline u32 clast_count(const ChannelPiece& piece) { return piece.clasts.size() / k_clast_ints; }
// What `place_pieces` laid, for the tests and the page's numbers: every clast in world
// millimetres (the same order as the pieces hold them), and the bed's area each zone drew over.
struct ClastLog {
  Vector<Clast> clasts;
  f64 area_m2[k_clast_zones] = {};
};
// **What the generator places** (W97; channels.md, "What it places", "The clasts"): every clast
// of `clast_min_mm` or larger the plan's sediment puts on the bed, the bars, the banks' feet and
// the flood bed, and the steps' and cascades' boulders, drawn from the plan alone, each at a whole
// millimetre with its burial from the ground there, then bucketed by the world tile its centre
// stands in: one piece a tile, its clasts in link, station and draw order. `log` (nullable) is
// filled with what was laid.
bool place_pieces(const ChannelLayer& layer, const ChannelNetwork& network,
                  const scene_gen::Ground& ground, f32 tile_size, Vector<PlacedPiece>& out,
                  std::string& error, ClastLog* log = nullptr);

// A recipe's numbers in range: the clasts' count, sizes, axes and directions.
bool piece_in_range(const ChannelPiece& piece, std::string& error);
// The merged mesh of a recipe: every clast an ellipsoid cut by facets as angular as its roundness
// says, on a cube-sphere grid by its size, its triangles wholly under the ground left out; one
// material. Counted by `pieces_solved`, which a test holds `open` to none.
bool solve_piece(const ChannelPiece& piece, assets::MeshData& out, std::string& error);
u64 pieces_solved() noexcept;
// How far a piece's mesh reaches on the ground from its origin (the tile's corner), metres: the
// farthest clast centre plus its a axis. What a tile hands as `PlacementMesh::reach`, since a later
// entry is handed the footprint before any host has built the mesh.
f32 piece_reach_m(const ChannelPiece& piece);
// Over the recipe's canonical JSON and the version: what its `.channel.json` file is named and
// keyed by.
u64 piece_source_hash(const ChannelPiece& piece);
// The canonical JSON a recipe is written as.
std::string piece_json(const ChannelPiece& piece);
bool build_piece_container(const ChannelPiece& piece, const geometry::ClusterLodOptions& lod,
                           u32 page_bytes, geometry::ClusterFileData& out, std::string& error,
                           const materials::Pack* pack = nullptr);

}  // namespace engine::channels
