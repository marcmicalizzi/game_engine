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

namespace engine::renderer {

struct SceneData;
struct SceneDesc;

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

// A point of an instance's mesh space in the world, in f64 from its cell and its rows (ADR-0053).
WorldPos wind_place_of(const gfx::InstanceDesc& d, Vec3 p) noexcept;

// The boxes the scene's instances declare (`Instance.collision` with shape `Box`), in the world:
// each instance's box, turned and scaled as the instance is, its footprint in the ground plane by
// the instance's x and z axes and its height by its y axis. Instances that collide by their mesh
// or not at all are not obstacles to the field tonight (W216 takes a mesh's proxy).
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

// The field's state for one scene: the build on its worker, the tile once it is there, and what
// the readers sampled from it.
class WindPlaces {
 public:
  WindPlaces() = default;
  ~WindPlaces();
  WindPlaces(const WindPlaces&) = delete;
  WindPlaces& operator=(const WindPlaces&) = delete;

  // Gathers the boxes and starts the build on a worker thread; false and a sentence where the
  // executable carries no builder by the opt-in's name or the tile is refused.
  bool start(const SceneData& data, const WindFieldOptIn& opt_in, std::string* error);
  // Once a frame on the frame's thread: true while the tiles are there. **The first call waits at
  // most `wait_s`** for the worker (the GPU scene hands it `renderer.wind.field_wait_s` while
  // `renderer.wind.field_wait` is on, else 0); if the field is there by then the trees take their
  // places at once, and if not the wait gives up, says so once ("the wind field is not there
  // after the first frame's wait": the tiles built of the tiles asked, the seconds waited) and no
  // later frame waits. **Only a plan of one tile waits**: a plan of several takes the free wind
  // from its first frame (`waits` 0), and only the first call may wait at all, so a `wait_s` that
  // turns positive later (the switch turned on in a session) never stalls a frame. A field that
  // arrives without that wait, or after it gave up, is taken up in the frame the worker finishes
  // before (`late_arrivals`), whole (every tile at once), and the trees ease in from it. The
  // arrival is the log's "the wind field is there"; each tile the worker finishes is a line of its
  // own, "a wind field tile is built" (its index, the tiles built and asked, its seconds and
  // cells).
  bool frame(f64 world_time_s, f64 wait_s);
  // Asks the worker to stop: before its next tile, and a tile under way at its solve's next sweep
  // (`gfx::WindFieldBuildDesc::stop`; a city tile's solve is minutes to hours on one thread), so a
  // release waits for at most one sector's zones and one sweep. The destructor asks it, then joins.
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
  // plus `k_wind_place_ease_s`.
  f32 weight(f64 world_time_s) const noexcept;
  const gfx::WindFieldBuildReport& report() const noexcept { return report_; }
  u32 boxes() const noexcept { return boxes_.size(); }
  u32 tiles() const noexcept { return tiles_.size(); }
  // The tiles the worker has finished (read on any thread).
  u32 tiles_built() const noexcept { return tiles_built_.load(std::memory_order_acquire); }
  // The first frame's waits (at most one, none for a plan of several tiles) and those that gave
  // up; the fields taken up in a later frame than the first's wait (with no wait, or after it gave
  // up). Counts the cases read.
  u32 waits() const noexcept { return waits_; }
  u32 gave_up() const noexcept { return gave_up_; }
  u32 late_arrivals() const noexcept { return late_arrivals_; }
  const std::string& error() const noexcept { return error_; }

  // What the trees read, parallel to the GPU scene's swaying instances; sampled again when the
  // free wind turned past `k_wind_place_turn` or the tile arrived.
  Vector<FloraPlace> trees;
  Vec2 trees_to{0.0f, 0.0f};
  bool trees_fresh = false;
  f32 trees_most = 1.0f;  // the largest factor or turbulence of any tree: the padding's scale
  u64 tree_samples = 0;   // trees sampled since the load (a count the cases read)

 private:
  std::thread worker_;
  std::atomic<bool> done_{false};
  std::atomic<bool> stop_{false};
  std::atomic<u32> tiles_built_{0};
  std::mutex done_mutex_;  // with done_cv_: the first frame's bounded wait for done_
  std::condition_variable done_cv_;
  bool waited_ = false;
  u32 waits_ = 0;
  u32 gave_up_ = 0;
  u32 late_arrivals_ = 0;
  bool ready_ = false;
  bool built_ = false;
  bool failed_ = false;
  u32 warnings_ = 0;
  f64 arrived_s_ = 0.0;
  Vector<gfx::WindFieldBox> boxes_;
  Vector<f64> layers_;
  Vector<gfx::WindFieldBuildDesc> descs_;
  const gfx::WindFieldBuilder* builder_ = nullptr;
  Vector<gfx::WindFieldTile> tiles_;  // one per desc, written by the worker, read once it is done
  gfx::WindFieldBuildReport report_;
  std::string error_;
};

}  // namespace engine::renderer
