#pragma once

// **The wind at a place, read by the trees and the water** (roadmap W215; ADR-0082;
// docs/subsystems/gfx.md, "The wind at a place"; docs/experiments/wind-field-proposal.md, "How
// each reader samples it"). A scene opts in under its wind (`Wind.field`); its tile's field is
// built from the instances' declared collision boxes on a worker when the scene's first frame asks
// for it, through the builder a capability registered in gfx (wind_place.h), and read here by two
// readers: each swaying tree at its crown, and each water body over its area. A scene with no field
// never makes one of these, and every reader draws exactly what it drew.
//
// **The first frame waits for the tile** (`renderer.wind.field_wait`, on), so every picture of the
// scene has its field and a capture does not depend on how fast the frames ran. With the wait off
// every reader takes the free wind until the tile is there, as a scene with no field does; then
// the trees ease from the free wind to their place's over `k_wind_place_ease_s` of the world's
// time, and each body's sea steps to its place's wind by the sea's own growth law
// (`gfx::sea_step`), so the arrival never shows as a step (a streamed tile's arrival, W216).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/wind.h>
#include <domain/gfx/wind_place.h>
#include <systems/renderer/flora_poser.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <schemas/scene.h>
#include <span>
#include <string>
#include <thread>

namespace engine::jobs {
class JobSystem;
class Counter;
}  // namespace engine::jobs

namespace engine::renderer {

struct SceneData;
struct SceneDesc;
struct WindFieldSized;

// The world seconds the trees take to go from the free wind to their place's when the tile arrives.
inline constexpr f64 k_wind_place_ease_s = 2.0;
// A direction the trees are sampled again at, after the free wind turned by more (radians: half a
// degree), or at the tile's arrival. The speed only scales a response, so it never resamples.
inline constexpr f32 k_wind_place_turn = 0.0087f;
// The most cells a scene's tile may have a side, and the most slices: what bounds its memory
// (512 x 512 cells x 4 slices x 16 sectors x 4 bytes = 64 MiB at the most; the fixture's is 0.2).
inline constexpr u32 k_wind_place_max_cells = 512;
inline constexpr u32 k_wind_place_max_layers = 4;
// **A field over many tiles** (W271; wind_field.md, "A field over a city"): a scene whose field
// does not fit one tile (past 512 cells a side, or a sector grid past the build's ceiling), or that
// names an area, is built as tiles of the world, each `k_wind_tile_cells` cells a side from the
// world's origin (256 m at 4 m cells), each with its own grids round the zones that reach it. At
// most `k_wind_place_max_tiles` of them: 1 MiB a tile at four slices, 0.5 MiB at two, so a request
// keeps at most 512 MiB and the Toronto proof of concept's downtown at two slices about 140 MiB.
inline constexpr u32 k_wind_tile_cells = 64;
inline constexpr u32 k_wind_place_max_tiles = 512;

// A scene's opt-in, checked: `Wind.field` read and refused with a sentence where it is out of
// range.
struct WindFieldOptIn {
  std::string builder = "field";
  f64 cell_m = 4.0;
  Vector<f64> layers_m;  // ascending; the pedestrian layer alone when the file gives none
  f64 margin_m = 32.0;
  Vector<f64> area_m;  // W271: empty, the boxes' extent; else x0, z0, x1, z1, world metres
};
// The numbers first and the builder last, so a build without the capability refuses an
// out-of-range number with the same sentence a build with it does.
bool read_scene_wind_field(const scene::WindField& field, const std::string& path,
                           WindFieldOptIn& out, std::string& error);
// The whole check the scene reader makes (`read_scene_file`), everything the schema's `WindField`
// says is refused: the numbers, then the tile the scene's declared boxes make (a box at all, at
// most `k_wind_place_max_cells` a side), then the builder, then the largest sector grid the build
// would solve against `gfx::k_wind_field_max_sector_cells`, the sentence naming both. A file that
// passes is one the first frame can start.
bool check_scene_wind_field(const scene::WindField& field, const SceneDesc& desc,
                            const std::string& path, std::string& error);

// **The plan the field's start will make, sized at the load** (W297; wind_field.md, "What the
// runners may hold"): from the loaded instances (seated and fitted, as `start` reads them), the
// same boxes, tiles and sizing loop as `start`, so the start takes the figure and sizes nothing on
// the frame's thread. `load_scene` calls it last, on the load's thread; `out` is zero where the
// scene names no field or its plan is refused (the start then says why).
void size_scene_wind_field(const SceneData& data, WindFieldSized& out);
// The hash of a plan's boxes, every value's bits in order (`core/hash`): `start` takes the load's
// figure only where its own boxes hash the same, so a box moved or scaled after the sizing is
// sized again rather than trusted.
u64 wind_boxes_hash(std::span<const gfx::WindFieldBox> boxes) noexcept;

// A point of an instance's mesh space in the world, in f64 from its cell and its rows (ADR-0053).
WorldPos wind_place_of(const gfx::InstanceDesc& d, Vec3 p) noexcept;

// The boxes the scene's instances declare (`Instance.collision` with shape `Box`), in the world:
// each instance's box, turned and scaled as the instance is, its footprint in the ground plane by
// the instance's x and z axes and its height by its y axis. Instances that collide by their mesh
// or not at all are not obstacles to the field tonight (W216 takes a mesh's proxy), and neither is
// a box under the roof of a space the scene declares under its terrain (W323; terrain.md, "Spaces
// under the ground": its middle over the footprint and its top at or under the roof).
void scene_wind_boxes(const SceneData& data, Vector<gfx::WindFieldBox>& out);
// The same from a scene file as read (`read_scene_file`), before any mesh is built: the cases'.
void scene_wind_boxes(const SceneDesc& desc, Vector<gfx::WindFieldBox>& out);

// **A stacked box stands from the ground under its stack** (W271; wind_field.md, "A box on a
// box"): a box whose centre stands over a lower box's footprint that reaches up to its base
// (within `k_wind_stack_gap_m`) takes that box's ground as its own base, recursively, so a tower on
// its podium is an obstacle of its top above the ground, as URock's stacked blocks' wakes are
// (from the ground) and its upper block's facade base is (the bottom block's base). A box standing
// on nothing keeps its own base. Both `scene_wind_boxes` call it. Every pair is looked at once:
// quadratic in the boxes, at load (5,257 boxes about 14 million footprint tests).
inline constexpr f64 k_wind_stack_gap_m = 0.5;
void stand_stacked_boxes(std::span<gfx::WindFieldBox> boxes);

// The tile a scene's field covers: its boxes' extent and the opt-in's margin, on whole cells from
// a corner in whole millimetres, at most `k_wind_place_max_cells` a side (false and a sentence
// past it, or with no box).
bool scene_wind_tile(std::span<const gfx::WindFieldBox> boxes, const WindFieldOptIn& opt_in,
                     gfx::WindFieldBuildDesc& out, std::string* error);

// **The tiles a scene's field is built as** (W271). The one tile above when the opt-in names no
// area, the tile is at most `k_wind_place_max_cells` a side and (with `builder`) its largest sector
// grid is under the build's ceiling: so a scene that fits one tile builds what it built. Otherwise
// the tiles of the world's lattice (`k_wind_tile_cells` a side) over the area, or over the boxes'
// extent and the margin, each with every box of the scene (`boxes`, which must outlive the descs)
// and `reach` set, so its build picks the boxes whose zones reach it; a tile's ground is the lowest
// base of the boxes standing in it (the scene's lowest where none does). False and a sentence with
// no box or past `k_wind_place_max_tiles`. `builder` may be null (an executable without one).
bool scene_wind_tiles(std::span<const gfx::WindFieldBox> boxes, const WindFieldOptIn& opt_in,
                      const gfx::WindFieldBuilder* builder, Vector<gfx::WindFieldBuildDesc>& out,
                      std::string* error);

// A tree's wind at its place (the poser's rule; wind-field-proposal.md, "How each reader samples
// it"): the free wind's direction turned by the response, and its strength the mean times the
// place's factor plus the place's turbulence times the free gust over its mean, never below zero.
// `weight` eases the response in from the free wind's (0) to its own (1).
void flora_place_wind(const FloraPlace& place, f32 weight, Vec2 to, f32 strength, f32 mean,
                      Vec2& to_here, f32& strength_here) noexcept;

// The trees' places as the GPU scene samples them: each swaying instance's response at its mesh's
// bound's centre (`bounds[tree.mesh]`, mesh space) placed by its instance (`instances[tree.
// instance]`, cell and rows), parallel to `trees`; the largest factor or turbulence returned (the
// padding's scale, at least 1). Serial, one response a tree (wind_field.md, "What it costs").
f32 sample_tree_places(const gfx::WindFieldView& view, Vec2 to,
                       std::span<const FloraInstance> trees,
                       std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds,
                       Vector<FloraPlace>& out);
// The same for trees [begin, end) alone, written at their own indices of `out` (at least `end`
// long; a tree with no instance or bound leaves its entry as it was), the largest over them
// returned: what the whole is one call of, and a slice of a pass another (W231).
f32 sample_tree_range(const gfx::WindFieldView& view, Vec2 to, std::span<const FloraInstance> trees,
                      std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds,
                      u32 begin, u32 end, std::span<FloraPlace> out) noexcept;

// What the poser reads of the trees' places in one frame: null, every tree takes the free wind; and
// the weight they are eased in at from it (`FloraPoseFrame::places`, `place_weight`).
struct TreePlacesFrame {
  const FloraPlace* places = nullptr;
  f32 weight = 0.0f;
};

// **How the trees take a turn that was sampled in slices** (W231; wind_field.md, "The three forms
// of a turn"): read only where `WindPlacesConfig::trees_a_frame` is not 0. A tile's arrival or
// giving-back is taken the same way in all three, together and eased over `k_wind_place_ease_s`.
enum class TreesTake : u8 {
  Together,  // every tree in the frame after the last slice, at once
  Eased,     // every tree from that frame on, over as long as the pass took to sample
  Landing    // each slice's trees in the frame after that slice, at once
};

// **How a field of several tiles is built** (W277; wind_field.md, "Several workers, nearest the eye
// first"): `workers` runners on a job system of the field's own, each taking the tile nearest the
// eye that is not built (the plan's order with no eye, or while `await_eye` holds them for the
// first), and at most `keep` tiles kept: only the `keep` nearest the eye are built, and a tile
// farther than the `keep`-th nearest by more than a tile's side is given back and built again, to
// the same bytes, or read back (W216), if the eye comes back. The GPU scene fills it from
// `renderer.wind.field_workers` and `renderer.wind.field_keep`, read once at the field's start.
struct WindPlacesConfig {
  u32 workers = 1;
  u32 keep = k_wind_place_max_tiles;
  bool await_eye = false;
  // **The runners' memory budget** (W297; wind_field.md, "What the runners may hold"), bytes: the
  // GPU scene fills it from `renderer.wind.field_memory_mib`; the default, no bound, is the cases'.
  u64 memory_bytes = ~u64{0};
  // **The tiles' solve** (W298; wind_field.md, "The solve by multigrid"): the GPU scene fills it
  // from `renderer.wind.field_multigrid`, off by default; it moves what a runner holds a cell.
  bool multigrid = false;
  // **The plan as the load sized it** (W297; `size_scene_wind_field`), read during `start` only:
  // where its boxes hash as the start's own and it planned as many tiles, its largest grid is
  // taken and no tile is sized again; else (null, a scene made by hand, boxes moved since) the
  // start sizes every tile.
  const WindFieldSized* sized = nullptr;
  // **The most trees sampled in one frame** (W231; wind_field.md, "The trees in slices"): 0, the
  // default, is every tree in the frame that turns or takes up a tile. The GPU scene fills it from
  // `renderer.wind.trees_a_frame`.
  u32 trees_a_frame = 0;
  // How the trees take what the slices sampled, from `renderer.wind.trees_take`; not read at 0.
  TreesTake trees_take = TreesTake::Together;
  // **The derived-data root the built tiles are kept under** (W216; wind_tile_cache.h): empty, the
  // default, keeps none and reads none. The GPU scene fills it from the root the scene's load used,
  // empty for a load with no cache, so `--ddc` and `--no-cache` reach the field and no host names
  // it.
  std::string ddc_root;
};

// **What a runner holds while it builds** (W297; wind_field.md, "What the runners may hold"): one
// sector's grid at a time, 52 bytes a cell, counted from the arrays and not measured (the faces,
// the gusts and the solve's two f64 arrays, two byte arrays, and the face arrays' extra layer:
// wind_field.md, "What bounds the memory"), so a runner's grid peaks at 52 bytes times the largest
// sector grid of the plan's tiles; the tile it writes is beside it. The line solve's two planes
// of doubles (W293: 16 bytes a column) are inside the figure on a grid at least twelve layers
// high and up to 4 bytes a cell over it on one of four; a solve that holds more a cell moves it.
inline constexpr u64 k_wind_runner_bytes_per_cell = 52;
// The same for a multigrid solve (W298; wind_field.md, "What a multigrid holds"): the coarser
// levels' f32 arrays, about 7 bytes a cell of the sector's grid, and the solve's empty border.
// `wind_field::build_bytes` counts it from the arrays: a grid at least 100 cells across each way
// and 40 layers high is under the figure, a smaller one a little over it (61.9 at 48 by 30 by 48).
inline constexpr u64 k_wind_runner_multigrid_bytes_per_cell = 60;
inline constexpr u32 k_wind_runners_max = 64;
// `renderer.wind.field_memory_mib`'s default: the default's four runners on the city fixture's
// largest grid (8.86 million cells, 439 MiB a runner), two at the build's ceiling (793 MiB).
inline constexpr u32 k_wind_runners_budget_mib = 2048;
// The runners a field starts: as many of `asked` (1 to `k_wind_runners_max`) as `budget_bytes`
// holds at `largest_sector_cells` each, and never fewer than one (a single runner's peak is bounded
// by the build's own ceiling, `gfx::k_wind_field_max_sector_cells`). A plan that solves nothing
// (no box reaches any tile: 0 cells) holds nothing and starts what was asked.
u32 wind_field_runners(u32 asked, u64 budget_bytes, u64 largest_sector_cells,
                       u64 bytes_per_cell = k_wind_runner_bytes_per_cell) noexcept;

// The field's state for one scene: the builds on their workers, the tiles that are there, and what
// the readers sampled from them.
class WindPlaces {
 public:
  WindPlaces() = default;
  ~WindPlaces();
  WindPlaces(const WindPlaces&) = delete;
  WindPlaces& operator=(const WindPlaces&) = delete;

  // Gathers the boxes, plans the tiles and starts the runners; false and a sentence where the
  // executable carries no builder by the opt-in's name or the tiles are refused.
  bool start(const SceneData& data, const WindFieldOptIn& opt_in, std::string* error,
             const WindPlacesConfig& config = {});
  // Once a frame on the frame's thread: true while any tile is there. `eye`, where given, is where
  // the runners' next tiles are measured from from now on, and what the kept tiles are counted
  // round. **The first call waits at most `wait_s`** for a plan of one tile (the GPU scene hands it
  // `renderer.wind.field_wait_s` while `renderer.wind.field_wait` is on, else 0); if the tile is
  // there by then the trees take their places at once, and if not the wait gives up, says so once
  // ("the wind field is not there after the first frame's wait") and no later frame waits. **A
  // plan of several tiles never waits**, and only the first call may wait at all, so a `wait_s`
  // that turns positive later never stalls a frame. **A tile is seen when it is done**: each frame
  // takes up the tiles the runners finished since the last (`late_arrivals` counts the frames that
  // took one up after the first's wait) and gives back the tiles past the bound; the trees ease in
  // from what they read before over `k_wind_place_ease_s`. Each finished tile is a log line from
  // its runner, "a wind field tile is built" (its index, the tiles built and asked, its seconds and
  // cells) or, from a kept one, "a wind field tile is read" (W216); the first arrival is "the wind
  // field is there".
  bool frame(f64 world_time_s, f64 wait_s, const WorldPos* eye = nullptr);
  // Asks every runner to stop: before its next tile, and a tile under way at its solve's next sweep
  // (`gfx::WindFieldBuildDesc::stop`; a city tile's solve is minutes on one thread), so a release
  // waits for at most one sector's zones and one sweep of each runner, or for the kept tile it is
  // reading or writing (W216). The destructor asks it, then waits for the runners.
  void stop() noexcept;
  // A start or a build that failed: said once ("the wind field is not built"), and every frame
  // after reads the free wind without a word.
  void fail(const std::string& why);
  bool failed() const noexcept { return failed_; }
  u32 warnings() const noexcept { return warnings_; }
  bool ready() const noexcept { return ready_; }
  gfx::WindFieldView view() const noexcept;
  f64 arrived_s() const noexcept { return arrived_s_; }
  // The ease of the trees' response at `world_time_s`, 0 before the tile and 1 from its arrival
  // plus `k_wind_place_ease_s` (in the eased form, plus a turn's own ease).
  f32 weight(f64 world_time_s) const noexcept;
  // The builds' sums so far (read on the frame's thread once a tile is there). A tile read back
  // (W216) adds what its build clamped and capped, and no cell solved, sweep or second.
  const gfx::WindFieldBuildReport& report() const noexcept { return report_; }
  u32 boxes() const noexcept { return boxes_.size(); }
  u32 tiles() const noexcept { return descs_.size(); }
  // The runners started (W297: the threads of the field's pool, `wind-<i>`, after the budget's
  // cut), the largest sector grid of the plan's tiles and a runner's peak bytes from it.
  u32 runners() const noexcept;
  u64 largest_sector_cells() const noexcept { return largest_cells_; }
  u64 runner_peak_bytes() const noexcept { return largest_cells_ * runner_bytes_per_cell(); }
  // What a runner holds a cell, by the solve the field was started with (W298).
  u64 runner_bytes_per_cell() const noexcept {
    return config_.multigrid ? k_wind_runner_multigrid_bytes_per_cell
                             : k_wind_runner_bytes_per_cell;
  }
  // **What the kept tiles did** (W216; wind_field.md, "A built tile kept and read back"), counts
  // read on any thread: of `tiles_built`, those read from the derived-data root and not built; the
  // files found under a tile's key that were not its answer, whose tiles were built; the tiles
  // written; and the writes that failed, which fail no load and are said once.
  u32 tiles_read() const noexcept { return tiles_read_.load(std::memory_order_acquire); }
  u32 tiles_refused() const noexcept { return tiles_refused_.load(std::memory_order_acquire); }
  u32 tiles_written() const noexcept { return tiles_written_.load(std::memory_order_acquire); }
  u32 tiles_unwritten() const noexcept { return tiles_unwritten_.load(std::memory_order_acquire); }
  // The tiles the runners have finished, rebuilt ones counted again (read on any thread), and the
  // tiles they have started.
  u32 tiles_built() const noexcept { return tiles_built_.load(std::memory_order_acquire); }
  u32 tiles_started() const noexcept { return tiles_started_.load(std::memory_order_acquire); }
  // The tiles the view holds now, the tiles given back past the bound, and the plan index of the
  // `n`th tile the runners started (the cases' order; n < tiles_started()).
  u32 resident() const noexcept { return visible_.size(); }
  u32 evictions() const noexcept { return evictions_; }
  u32 started_tile(u32 n) const noexcept;
  // The plan index of a tile the view holds (parallel to `view().tiles`).
  u32 visible_tile(u32 n) const noexcept { return visible_of_[n]; }
  // The sweeps the runners' solves asked whether to stop, and how many of those asks were answered
  // yes (each answer ends one solve): what the cases count a stop by, never a time.
  u64 stop_asks() const noexcept { return stop_asks_.load(std::memory_order_acquire); }
  u64 stop_answers() const noexcept { return stop_answers_.load(std::memory_order_acquire); }
  // The first frame's waits (at most one, none for a plan of several tiles) and those that gave
  // up; the frames that took up a tile after the first's wait (with no wait, or after it gave up).
  // Counts the cases read.
  u32 waits() const noexcept { return waits_; }
  u32 gave_up() const noexcept { return gave_up_; }
  u32 late_arrivals() const noexcept { return late_arrivals_; }
  const std::string& error() const noexcept { return error_; }

  // Room for `tree_count` trees' places where the field is sampled in slices (nothing is reserved
  // where it is not), and for `bodies` water bodies' areas, so no frame allocates for either.
  // Called once, at the field's start.
  void reserve(u32 tree_count, u32 bodies);
  // **The trees' places for one frame's poses** (the GPU scene's `wind_places_pose`, once a frame
  // after `frame` answered true): samples what is due and returns what the poser reads. `to` is the
  // free wind's direction now, `list` the swaying trees, `instances` and `bounds` as
  // `sample_tree_places` takes them.
  //
  // With `WindPlacesConfig::trees_a_frame` 0 every tree is sampled in the frame that finds the wind
  // turned past `k_wind_place_turn`, a tile arrived or given back, or the list another length.
  //
  // **In slices** (W231; wind_field.md, "The trees in slices") a turn or a tile starts a **pass**:
  // the trees in the list's order, that many a frame, at the direction the pass began with, into
  // places beside the ones the poser goes on reading. No tree reads a place in the frame that
  // sampled it: that frame raises `trees_most` to it, the next frame's padding (which runs before
  // the poses) reads the raise, and that frame's poses are the first that may read the place. What
  // they then read is `WindPlacesConfig::trees_take`'s: the whole pass at once, the whole pass
  // eased, or the slice that was just sampled. A pass is never abandoned for a later turn or tile,
  // which start the next one, so no wind keeps the trees waiting. Two things are sampled whole
  // whatever the number: the trees of a field the first frame waited for, and a list whose length
  // changed.
  TreePlacesFrame trees_frame(Vec2 to, f64 world_time_s, std::span<const FloraInstance> list,
                              std::span<const gfx::InstanceDesc> instances,
                              std::span<const Vec4> bounds);
  // The passes whose places the trees took (a count the cases read).
  u32 tree_passes() const noexcept { return tree_passes_; }

  // **Water body `body`'s area** (W231): `gfx::wind_area_response` over the rectangle at
  // `height_m`, sampled again only where the free wind's direction, the rectangle or the view is
  // not the last call's to the bit, so a wind that holds its direction samples a body once and the
  // answer is always the one a fresh sampling gives.
  const gfx::WindAreaResponse& water_area(u32 body, Vec2 to, f64 x0, f64 z0, f64 x1, f64 z1,
                                          f64 height_m);
  // The responses the bodies' areas took since the load (a count the cases read).
  u64 water_samples() const noexcept { return water_samples_; }

  // What the trees read, parallel to the GPU scene's swaying instances; sampled again when the
  // free wind turned past `k_wind_place_turn` or the tile arrived.
  Vector<FloraPlace> trees;
  Vec2 trees_to{0.0f, 0.0f};
  bool trees_fresh = false;  // nothing is due: no sampling, and in slices no pass under way
  // The largest factor or turbulence of any tree: the padding's scale. In slices, of every place
  // the poser reads or will read next frame.
  f32 trees_most = 1.0f;
  u64 tree_samples = 0;   // trees sampled since the load (a count the cases read)
  // **A later arrival eases from what the trees read** (W277): when the view changes after the
  // trees first took their places (a tile arrives or is given back), `trees_from` is what each
  // tree read at that moment and the trees go from it to `trees` over the ease; `trees_now` is the
  // blend the poser reads meanwhile. Before that the first arrival eases from the free wind as
  // since W215 (`trees_from_free`).
  Vector<FloraPlace> trees_from;
  Vector<FloraPlace> trees_now;
  bool trees_from_free = true;
  // Set by `frame` when the view changed this frame, with the ease's weight just before it;
  // `trees_frame` takes it and clears it (in slices, as the next pass begins).
  bool view_changed = false;
  f32 weight_before = 0.0f;

 private:
  static void runner(void* self);
  static bool ask_stop(const void* self);
  // A runner's, outside the lock (W216): the key tile `t` is kept under (0: it is not kept), its
  // tile read into the slot (true: nothing is left to build), and the built one kept.
  gfx::WindFieldTileKey kept_key(u32 t);
  bool read_kept(u32 t, const gfx::WindFieldTileKey& key, gfx::WindFieldBuildReport& report);
  void keep_built(u32 t, const gfx::WindFieldTileKey& key, const gfx::WindFieldBuildReport& report);
  // Under `mutex_`: the next tile a runner builds, or `k_no_tile` (nothing to build now).
  u32 pick_locked();
  void evict();
  f64 eye_distance2(u32 tile) const noexcept;  // under `mutex_` or on the frame's thread
  // Every tree sampled now (the form since W215).
  void sample_whole(Vec2 to, std::span<const FloraInstance> list,
                    std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds);
  // A frame with a number set and something due (W231), false while no tree has a place yet:
  // `slices_frame` samples the list whole where it must be, and else calls `sample_slice`.
  bool slices_frame(Vec2 to, f64 world_time_s, std::span<const FloraInstance> list,
                    std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds);
  bool sample_slice(Vec2 to, f64 world_time_s, std::span<const FloraInstance> list,
                    std::span<const gfx::InstanceDesc> instances, std::span<const Vec4> bounds);
  // The trees take the finished pass together: at once, or eased (a tile's pass in every form, a
  // turn's in the eased one).
  void adopt_pass(f64 world_time_s);
  // The trees sampled since the last call take their places, in a pass that lands.
  void land_slice();
  // `trees_from` becomes what the trees read at the ease's weight `w`.
  void ease_from_read(f32 w);

  // A pass in slices (W231): none, sampling at `pass_at_`, or sampled whole and taken next frame.
  enum class Pass : u8 { none, sampling, sampled };
  // One body's area as last sampled (`water_area`): what it was sampled for, and the answer.
  struct WaterArea {
    u32 view = 0;  // `view_version_` then; 0: never sampled
    Vec2 to{};
    f64 rect[5] = {};  // x0, z0, x1, z1 and the height
    gfx::WindAreaResponse area;
  };

  static constexpr u32 k_no_tile = ~0u;
  static constexpr u32 k_started_kept = 4096;
  enum : u8 { k_idle = 0, k_building = 1, k_built = 2, k_seen = 3 };
  std::unique_ptr<jobs::JobSystem> jobs_;
  std::unique_ptr<jobs::Counter> runners_;
  WindPlacesConfig config_;
  u64 largest_cells_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<u32> tiles_built_{0};
  std::atomic<u32> tiles_started_{0};
  std::atomic<u64> stop_asks_{0};
  std::atomic<u64> stop_answers_{0};
  // The kept tiles' counts, and whether a runner has swept the folder's stale temporaries (W216).
  std::atomic<u32> tiles_read_{0};
  std::atomic<u32> tiles_refused_{0};
  std::atomic<u32> tiles_written_{0};
  std::atomic<u32> tiles_unwritten_{0};
  std::atomic<bool> swept_{false};
  // The runners' and the frame's shared state, under `mutex_`: each tile's state, the tiles built
  // and not yet taken up, the order the tiles were started in, the eye, a build's failure.
  std::mutex mutex_;
  std::condition_variable work_cv_;  // the runners: an eye, a tile given back, the stop
  std::condition_variable done_cv_;  // the first frame's bounded wait for its one tile
  Vector<u8> state_;
  Vector<u32> finished_;
  Vector<u32> started_;  // the first `k_started_kept` starts, for the cases
  f64 eye_x_ = 0.0;
  f64 eye_z_ = 0.0;
  bool eye_known_ = false;
  bool build_failed_ = false;
  u32 logged_ = 0;  // the tiles the runners have said they built
  std::string build_error_;
  gfx::WindFieldBuildReport built_report_;
  // The frame's own.
  Vector<u32> taking_;         // the tiles taken up this frame (reserved to the plan's count)
  Vector<f64> kept_distance_;  // the frame's scratch for the bound
  Vector<gfx::WindFieldTile> visible_;  // the view: the tiles that are there
  Vector<u32> visible_of_;              // each one's plan index
  bool waited_ = false;
  u32 waits_ = 0;
  u32 gave_up_ = 0;
  u32 late_arrivals_ = 0;
  u32 evictions_ = 0;
  bool ready_ = false;
  bool failed_ = false;
  bool arrived_ = false;  // a tile has been taken up once
  u32 warnings_ = 0;
  // When the trees' ease began and its length: the last tile's arrival or giving-back and
  // `k_wind_place_ease_s`. In slices (W231) the frame the trees took the pass that sampled the
  // tile, and in the eased form the frame they took any pass and a turn's own length.
  f64 arrived_s_ = 0.0;
  f64 ease_s_ = k_wind_place_ease_s;
  u32 view_version_ = 0;  // the changes of the view: a tile taken up or given back
  // The pass in slices: where it stands; whether a tile changed the view before it began or under
  // it (the trees then ease into it over `k_wind_place_ease_s`, together, in every form); whether
  // its slices land one by one, and the trees that have; its next tree, the frame and the
  // direction it began with, its largest place so far, and the places it writes.
  Pass pass_ = Pass::none;
  bool pass_eases_ = false;
  bool pass_lands_ = false;
  u32 landed_ = 0;
  u32 pass_at_ = 0;
  f64 pass_began_s_ = 0.0;
  Vec2 pass_to_{};
  f32 pass_most_ = 1.0f;
  // Bounds of what the trees read, for `trees_most`: of `trees`, and of `trees_from`.
  f32 own_most_ = 1.0f;
  f32 from_most_ = 1.0f;
  f64 tile_ease_s_ = 0.0;  // when the ease into the last tile's pass began
  u32 tree_passes_ = 0;
  Vector<FloraPlace> trees_next_;
  Vector<WaterArea> water_;
  u64 water_samples_ = 0;
  Vector<gfx::WindFieldBox> boxes_;
  Vector<f64> layers_;
  Vector<gfx::WindFieldBuildDesc> descs_;
  Vector<f64> centre_x_;  // each tile's centre, world metres
  Vector<f64> centre_z_;
  f64 side_m_ = 0.0;
  const gfx::WindFieldBuilder* builder_ = nullptr;
  Vector<gfx::WindFieldTile> tiles_;  // one per desc, written by its runner, moved into the view
  gfx::WindFieldBuildReport report_;
  std::string error_;
};

}  // namespace engine::renderer
