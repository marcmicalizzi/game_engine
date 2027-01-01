#pragma once

// The scatter capability (docs/subsystems/scatter.md; ADR-0027, ADR-0046; plan 07 §7.6): a
// placement generator that puts instances of a few meshes over the ground **by rule** — a seeded,
// tiled Poisson-disc of each kind at its spacing, thinned to a density field, then the kinds'
// slope, height and region rules, then the layer's exclusions — as a function of the layer, the
// seed and the tile alone, so a tile streamed in never moves a placement already visible and two
// runs on any toolchain give the same bytes.
//
// It registers as the placement generator "scatter" (`src/scene_generator.cpp`), which is how a
// scene names a layer (`{"generator": "scatter", "params": <engine.scatter.Layer>}`) and how the
// renderer's scene reader and the world ring reach it without naming it. Its output is
// `scene_gen::Placements`: instances of the kinds' meshes, which the reader loads once through the
// derived-data cache and every tile shares, and which cull and LOD as everything else does. Nothing
// here touches a document, the GPU or another capability; the ground is `scene_gen::Ground`, the
// view a scene's ground provider hands every placement generator.
//
// ADR-0027's checklist, as this capability answers it:
//
//   [x] schema types      schemas/scatter.schema (`engine.scatter.Layer`), engine_schema_library
//   [-] scheduler entry   none: it runs when a scene is read or a tile is streamed, never per tick
//   [-] render passes     none: its output is instances the renderer already draws
//   [-] derived data      the procedural rock's GLB, written once under a name that is its hash
//   [-] protocol methods  none: a layer reaches the host as a scene's placements entry
//   [-] tunables          none: a layer's budget is its own data
//   [x] LOD policy        the budget: a kind's `far` (rings past it place none of it, or, where the
//                         host asks, only what is still large enough to see: W84) and the layer's
//                         `per_tile` cap; far tiers place fewer kinds, not smaller meshes
//   [x] determinism       "derived": integer millimetres and a pure hash, no C-library rounding
//   [x] zero cost unused  a scene that names no layer never calls it; OFF removes it
//   [x] docs, tests, size table

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/scene_gen/scene_gen.h>

#include <memory>
#include <schemas/scatter.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::scatter {

// The name the generator registers under, which a scene's placements entry gives.
inline constexpr const char* k_placement_generator = "scatter";

// Determinism stance (ADR-0010): "derived" — a layer's output is a pure function of the layer, the
// seed, the tile and the ground, rebuilt wherever it is asked for, never part of the sim's state.
inline constexpr const char* k_determinism = "derived";

// **The packing of the Poisson-disc** (scatter.md, "The density"): the points a square
// metre the two-round process leaves at spacing 1 m, measured over 4 km² (`scatter_tests.cpp`,
// "the packing is what the density divides by"). A kind of spacing r keeps a point with
// probability `density / (k_packing / r²)`, so the density is honoured in expectation up to that
// cap, and past it the kind is as dense as its spacing lets it be.
inline constexpr f64 k_packing = 0.4805;

// The step the slope is measured over, either side of the point: half a metre, millimetres.
inline constexpr i64 k_slope_step_mm = 500;

// The most kinds a layer has: a far tier is named by how many kinds it leaves out, a `u8`.
inline constexpr u32 k_max_kinds = 32;

// The procedural rock's version: part of its file's name, bumped when its shape changes.
inline constexpr u32 k_rock_version = 1;

// One placement as the layer decided it: where (integer millimetres of the world in x and z, the
// ground's height less the sink in y), how it is turned and scaled, which kind, and the priority
// the budget drops by. Sorted by (kind, z, x), which no generation order changes. 56 bytes.
struct Point {
  i64 x_mm = 0;
  i64 z_mm = 0;
  f64 y = 0.0;
  Quat rotation = Quat::identity();
  f32 yaw = 0.0f;  // radians about +y, before the alignment
  f32 scale = 1.0f;
  u32 kind = 0;
  u32 rank = 0;  // the budget's order: lower is kept first
};

// Where a point stands in the world: its millimetres divided once in f64.
inline WorldPos position(const Point& p) noexcept {
  return WorldPos{static_cast<f64>(p.x_mm) / 1000.0, p.y, static_cast<f64>(p.z_mm) / 1000.0};
}

// A rectangle of the world in millimetres, [x0, x1) x [z0, z1).
struct RectMm {
  i64 x0 = 0;
  i64 z0 = 0;
  i64 x1 = 0;
  i64 z1 = 0;
  bool contains(i64 x, i64 z) const noexcept { return x >= x0 && x < x1 && z >= z0 && z < z1; }
  RectMm grown(i64 by) const noexcept { return RectMm{x0 - by, z0 - by, x1 + by, z1 + by}; }
};

// **The points near a candidate** (scatter.md, "Finding the points near a candidate"; W236): a
// set of points binned on a square grid whose cell is at least the radius tested, so every point
// strictly within the radius of a candidate is in the candidate's cell or one of the eight round
// it. `any_within` answers what a line over every point answers — some point with |dx| < r, |dz| <
// r and dx² + dz² < r², in i64 — and looks only at the points of those nine cells. A side holds at
// most `k_side` cells (the cell grows past the radius over a wider set), so the cells are bounded
// by that and the entries by the points, whatever the radius.
class PointGrid {
 public:
  static constexpr i64 k_side = 128;
  // The cells either side of the candidate's that `any_within` looks in: one, since a cell is at
  // least the radius.
  static constexpr i64 k_reach = 1;

  // The points whose kind is below `kind_below` (every point by default), tested at `radius_mm`;
  // a radius of 0 or less is a set nothing is near.
  void build(std::span<const Point> points, i64 radius_mm, u32 kind_below = ~0u);
  // Whether a point is strictly within the radius of (x, z); `compared` counts the points looked
  // at when it is not null.
  bool any_within(i64 x_mm, i64 z_mm, u64* compared = nullptr) const noexcept;
  u32 size() const noexcept { return xz_.size() / 2u; }
  // What the grid holds, bytes of its two arrays' capacities.
  u64 bytes() const noexcept {
    return static_cast<u64>(starts_.capacity()) * sizeof(u32) +
           static_cast<u64>(xz_.capacity()) * sizeof(i64);
  }

 private:
  i64 r_ = 0;
  i64 r2_ = 0;
  i64 cell_ = 1;
  i64 x0_ = 0;
  i64 z0_ = 0;
  i64 nx_ = 0;
  i64 nz_ = 0;
  Vector<u32> starts_;  // nx * nz + 1: cell c's points are xz_[2 starts_[c] .. 2 starts_[c + 1])
  Vector<i64> xz_;      // x, z of each point, by cell
};

// What placing did, counted where a caller asks for it (`Site::counts`; scatter.md, "What a dense
// tile costs"). Adds to what it holds, so one object may count many calls. Counting runs the line
// each grid replaced beside it, so a counted call is slower than an uncounted one and places the
// same bytes.
struct PlaceCounts {
  u64 tests = 0;          // a candidate tested against a set of points: an excluded layer's, the
                          // earlier kinds'
  u64 compared = 0;       // the points those tests looked at through the grids
  u64 scanned = 0;        // the points a line over each set would have looked at, stopping at the
                          // first near one, as the placer did before W236
  u64 disagreed = 0;      // tests where the grid and the line answered differently
  u64 layers_placed = 0;  // excluded layers placed: a `place_rect` of another layer's file
  u64 layer_points = 0;   // the points those placements made
  u64 held_bytes = 0;     // the most one call held at once of them and their grids, bytes
  u64 turned = 0;         // placements turned, one sin_cos each, the excluded layers' included
};

// A mask read from a `.tex` file: its level 0's red channel over a world rectangle.
struct Mask {
  u32 width = 0;
  u32 height = 0;
  Vector<u8> red;
  f64 min_x = 0.0, min_z = 0.0, max_x = 0.0, max_z = 0.0;
  bool present() const noexcept { return width != 0; }
  // Bilinear, at texel centres, in [0, 1]; 0 outside the rectangle.
  f64 sample(f64 x_m, f64 z_m) const noexcept;
};

// What one call stands on and what came before it, from `scene_gen::Context`: `ground` decides —
// the slope and height limits and the uphill yaw, at the scene's time — `stand` is where a kind
// standing on the surface stands now, its height and its normal (absent: `ground`; scatter.md, "A
// moving ground"), and `earlier` the placements the scene's earlier entries made near the call's
// tiles, which a kind keeps its `clear` from beyond each one's radius (scatter.md, "Exclusion by
// earlier placements").
struct Site {
  scene_gen::Ground ground;
  scene_gen::Ground stand;
  std::span<const scene_gen::Footprint> earlier;
  // Where nothing is placed (G135; `scene_gen::Context::exclusion`): a candidate in a hole, a
  // stream's bed and banks or under water is dropped. Null: nothing is.
  const scene_gen::Exclusion* exclusion = nullptr;
  // What the ground is like at a candidate (G144; `scene_gen::Context::site`), read by a kind that
  // names a response (scatter.md, "Kinds by site"). Null: `scene_gen::Site::fallback()`.
  const scene_gen::Site* site = nullptr;
  // Where the placer counts its work (W236), or null: nothing is counted and no line is run.
  PlaceCounts* counts = nullptr;
};

// **What a ring places of a layer** (W84; scatter.md, "A large placement is kept by its size"), a
// bit a kind: `whole`, every placement of the kind; `some`, only the ones the ring still sees by
// their own size. A kind in neither is left out.
struct RingKinds {
  u32 whole = 0;
  u32 some = 0;
};

// A ring that keeps part of a kind draws a tier of its own, numbered from here by the ring: past
// every count of kinds left out (`k_max_kinds`).
inline constexpr u32 k_some_tier = 64;
static_assert(k_some_tier > k_max_kinds, "a ring's own tier is no count of kinds");

// The layer read, checked and turned into the integers it decides in: what every query runs
// against. Immutable once opened, so `place` may run on as many threads as there are tiles.
class Placer {
 public:
  Placer();
  ~Placer();
  Placer(Placer&&) noexcept;
  Placer& operator=(Placer&&) noexcept;
  Placer(const Placer&) = delete;
  Placer& operator=(const Placer&) = delete;

  // Reads `params` as an `engine.scatter.Layer` and checks it. `dir` is what relative paths
  // resolve against; `world_seed` stands in for a seed of 0. `excluded_ok` is false for a layer an
  // exclusion names, which may not exclude by layers itself.
  bool open(const Layer& desc, std::string_view dir, u64 world_seed, std::string* error,
            bool layers_allowed = true);

  const Layer& layer() const noexcept;
  u64 seed() const noexcept;
  i64 tile_mm() const noexcept;
  u32 kind_count() const noexcept;

  // **A tile is taken by reference here, on purpose**
  // (docs/experiments/msvc-ob2-avx2-miscompile.md, "A second fault"): MSVC 14.52 at `/O2`, packing
  // a by-value `TileCoord` into its one register from two loop counters, lost z whenever x was
  // negative, and this module's pin was what saw it. Whether the region reaches the tile at all.
  bool occupies(const scene_gen::TileCoord& tile) const noexcept;
  // The tiles a whole read places on, rows of x in order of z: refused for a region of the whole
  // scene, which has no whole.
  bool region_tiles(Vector<scene_gen::TileCoord>& out, std::string* error) const;

  // Every placement of the kinds in `kind_mask` (bit k, kind k) on `tile`, standing on `ground`,
  // after the budget's cap, sorted by (kind, z, x). The cap and every rule are decided over every
  // kind, so the mask only leaves some out: a far ring draws a subset of a near ring's placements.
  void place_tile(const scene_gen::TileCoord& tile, const scene_gen::Ground& ground, u32 kind_mask,
                  Vector<Point>& out) const;
  void place_tile(const scene_gen::TileCoord& tile, const Site& site, u32 kind_mask,
                  Vector<Point>& out) const;
  // The density field at a point, placements a square metre before the kinds share it.
  f64 density_at(i64 x_mm, i64 z_mm) const noexcept;
  // Every placement of every kind in `rect`, before the budget (the budget is per tile), sorted.
  void place_rect(const RectMm& rect, const scene_gen::Ground& ground, Vector<Point>& out) const;
  void place_rect(const RectMm& rect, const Site& site, Vector<Point>& out) const;
  // How far an earlier placement's footprint can keep this layer's candidates away, beyond its
  // radius: the largest `clear` of the kinds, millimetres.
  i64 earlier_reach_mm() const noexcept;

  // The same with some kinds kept by size: every placement of the kinds in `kinds.whole`, and of
  // those in `kinds.some` the ones scaled at least `kept_scale[kind]`. Decided after the cap like
  // the mask, so it only leaves some out.
  void place_tile(const scene_gen::TileCoord& tile, const Site& site, RingKinds kinds,
                  std::span<const f32> kept_scale, Vector<Point>& out) const;

  // The kinds a ring's distance places: those whose `far` is 0 or past the ring's nearest tile.
  u32 ring_kind_mask(const scene_gen::Context& context) const noexcept;
  // The kinds a ring places (W84): those, and past their `far` the kinds the host still sees some
  // or all of by size (`scene_gen::Context::kept_scale`). With none said it is the mask, whole.
  RingKinds ring_kinds(const scene_gen::Context& context) const noexcept;
  // The far tier a ring draws, the generator's `representation`: how many kinds it leaves out, or
  // `k_some_tier` and the ring where it keeps part of one.
  u8 ring_tier(const scene_gen::Context& context) const noexcept;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// The kinds' meshes: a named file resolved against `dir`, or the procedural rock, written into the
// layer's mesh directory under its hash when it is not there yet. One per kind, in kind order.
// That directory is the layer's `meshes` when it names one; else `<ddc>/scatter` under the host's
// derived-data root (`scene_gen::Context::ddc`, `--ddc`) when `ddc` is not empty; else the
// checkout's root found by walking up from `dir`; else `scatter` beside the scene (scatter.md,
// "What a layer is"). With `keep` false (`scene_gen::Context::keep`; W459) a rock's bytes are
// handed under the name its file would have had, and no file is looked for or written.
bool kind_meshes(const Layer& desc, std::string_view dir, Vector<scene_gen::PlacementMesh>& out,
                 std::string* error, std::string_view ddc = {}, bool keep = true);

// The procedural rock as positions, normals and indices; and as a GLB.
struct RockMesh {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<u32> indices;
};
void make_rock(const scatter::Rock& rock, RockMesh& out);
Vector<u8> rock_glb(const scatter::Rock& rock);
// The rock's file name: "rock-<16 hex of its fields' hash and k_rock_version>.glb".
std::string rock_file_name(const scatter::Rock& rock);

// The hash of placements' bytes, in the order given: what the determinism test pins.
u64 hash_points(std::span<const Point> points) noexcept;

// sin and cos with no C library: an argument reduction and a fixed polynomial, + and * alone, so
// every toolchain rounds every placement's rotation the same (AGENTS.md: no `std::` function whose
// rounding the C library decides inside a decision). Within 2e-15 of the C library over ±30 rad.
void sin_cos(f64 radians, f64& s, f64& c) noexcept;

}  // namespace engine::scatter
