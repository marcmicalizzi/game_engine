#pragma once

// **The wind at a place** (roadmap W215; ADR-0082 decision 3; docs/subsystems/gfx.md, "The wind at
// a place"; the design docs/experiments/wind-field-proposal.md, "How each reader samples it"): the
// field's sampled format and the one sampler every reader asks. The format is gfx's, not the
// wind_field capability's, so the renderer, the sound and a game read it without linking a
// capability, the way `wind.h` is; the capability writes what this header defines, through the
// builder registered below.
//
// **What a tile holds**: a grid of cells on the world's axes from a corner in whole millimetres,
// and in each cell, for each of the sixteen direction sectors, the response to a unit free wind
// blowing to that sector's centre: the mean wind along and across that wind and up, over the free
// wind at the same height, and the gusts' factor, four bytes (`WindCell`, the encoding of
// wind_field::Encoded), at one or more slices (`layers_m` above the ground: the pedestrian layer at
// 2 m, and the crowns' a fixture asks for), with a blending height a cell (the roofs round it). A
// reader between two slices reads their blend, below the first the first; above the last the
// response goes to the free wind's between the larger of the last slice and the blending height and
// twice that (the 2.5-D form the design proposes, with a second slice beside it, which W216
// measures).
//
// **A scene with no field has an empty view**, and every reader that finds the view empty takes
// the free wind exactly as it did before (ADR-0082 decision 4).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <span>
#include <string>

namespace engine::gfx {

inline constexpr u32 k_wind_place_sectors = 16;
inline constexpr f64 k_wind_place_steps = 32.0;       // along, across and up: steps a unit
inline constexpr f64 k_wind_place_turb_steps = 64.0;  // the gusts' factor: steps a unit

// One cell and one sector: along, across and up in steps of 1/32 over -4 to +3.97, the gusts'
// factor in steps of 1/64 to 3.98 (wind_field::Encoded's bytes, in its order).
struct WindCell {
  i8 along = 32;
  i8 across = 0;
  i8 up = 0;
  u8 turbulence = 64;
};

// One tile of a scene's field. Cell (i, k) covers [corner + i cell, corner + (i + 1) cell) in x and
// the same in z; slice l's sector s at `cells[((l * nz + k) * nx + i) * k_wind_place_sectors + s]`;
// sector s is the free wind blowing to s * 22.5 degrees from +x towards +z.
struct WindFieldTile {
  i64 corner_x_mm = 0;
  i64 corner_z_mm = 0;
  u32 nx = 0;
  u32 nz = 0;
  f32 cell_m = 4.0f;
  Vector<f32> layers_m;  // the slices' heights above the ground, ascending
  f32 ground_y = 0.0f;   // the ground the slices stand on, world metres
  Vector<WindCell> cells;
  Vector<u8> blend_m;  // a cell's blending height, whole metres: the roofs that reach it

  u64 bytes() const noexcept {
    return u64{cells.size()} * sizeof(WindCell) + blend_m.size() + layers_m.size() * sizeof(f32);
  }
};

// What a reader samples: the tiles a scene holds now. Empty for a scene with no field, or before
// a field's first tile is built.
struct WindFieldView {
  std::span<const WindFieldTile> tiles;
  bool empty() const noexcept { return tiles.empty(); }
};

// A place's response to a free wind blowing to `to`: along and across that wind, up, the gusts'
// factor; `inside` false (and the free wind's response, 1, 0, 0, 1) where no tile covers it.
struct WindResponse {
  f64 along = 1.0;
  f64 across = 0.0;
  f64 up = 0.0;
  f64 turbulence = 1.0;
  bool inside = false;
};

// **The sampler.** The two sectors either side of `to` (a unit vector in the ground plane, x and
// z), each cell's response bilinear between the four cells round the place, turned into the world
// at its sector's centre, blended linearly by the angle and **renormalised** by the blend of two
// open responses (so open air reads 1 between sectors, where the plain blend loses 1.9 % at a
// sector's middle: the design page), and expressed back along and across `to`. Above the cell's
// blending height the response goes linearly to the free wind's by twice it. A pure function of
// the view, the direction and the place.
WindResponse wind_response(const WindFieldView& view, Vec2 to, const WorldPos& place,
                           f64 height_m) noexcept;

// The mean of a response over a rectangle of the ground plane [x0, x1] x [z0, z1] (world metres)
// at `height_m`, sampled at the cells' spacing: along and across averaged, and `speed` the root of
// the mean of the squared speed factor (a wave's forcing goes as the wind's square: the design's
// rule for a water body). `inside` when any sample was.
struct WindAreaResponse {
  f64 along = 1.0;
  f64 across = 0.0;
  f64 speed = 1.0;
  bool inside = false;
  u32 samples = 0;  // the responses it took (a count the cases read)
};
// The rectangle is clipped to the tiles' extent first, and the share outside it is the free wind's
// (1, 0, 1) with no sample taken; the clipped part is sampled on a lattice of at most
// `samples_side` a side (fewer where the cells are fewer), so a sea beside a city tile costs the
// tile's share and never the sea's extent.
inline constexpr u32 k_wind_area_samples_side = 32;
WindAreaResponse wind_area_response(const WindFieldView& view, Vec2 to, f64 x0, f64 z0, f64 x1,
                                    f64 z1, f64 height_m,
                                    u32 samples_side = k_wind_area_samples_side) noexcept;

// The free wind's direction turned by a response: unit, in the ground plane. `along` and `across`
// are over the free wind, so the speed factor is their length.
inline Vec2 wind_turned(Vec2 to, f64 along, f64 across) noexcept {
  const f64 x = along * static_cast<f64>(to.x) - across * static_cast<f64>(to.y);
  const f64 z = along * static_cast<f64>(to.y) + across * static_cast<f64>(to.x);
  const f64 len = x * x + z * z;
  if (!(len > 0.0)) return to;
  const f64 inv = 1.0 / std::sqrt(len);
  return Vec2{static_cast<f32>(x * inv), static_cast<f32>(z * inv)};
}

// ---- the builder (the capability's registration point)
// -------------------------------------------

// A building as the field sees it: a footprint in the ground plane (centre, half extents along its
// own axes, its x axis a unit vector), standing from `base_y` to `top_y`, world metres.
struct WindFieldBox {
  f64 x = 0.0;
  f64 z = 0.0;
  f64 half_x = 1.0;
  f64 half_z = 1.0;
  f64 axis_x = 1.0;
  f64 axis_z = 0.0;
  f64 base_y = 0.0;
  f64 top_y = 1.0;
};

// The most 3-D cells one sector's grid of a build may have: what bounds a build's own memory and
// time, where the tile bounds only what is kept. The grids are built one sector at a time at about
// 50 bytes a cell (wind_field's `u`, `v`, `w`, gusts, the solve's two f64 arrays and two byte
// arrays), so 16 million cells peak under 0.9 GiB with the largest tile beside them
// (docs/subsystems/wind_field.md, "What it costs"); by multigrid at up to 60 bytes a cell, 0.9 GiB
// before the tile ("The solve by multigrid" there).
inline constexpr u64 k_wind_field_max_sector_cells = 16'000'000;

// What a build did, for the load's summary.
struct WindFieldBuildReport {
  u64 cells_solved = 0;  // the 3-D cells of every sector's grid
  u64 clamped = 0;       // cell-sectors the encoding clamped
  u32 sweeps_max = 0;    // the most relaxation sweeps a sector took
  f64 seconds = 0.0;
  // The zones' places evaluated and the boxes they visited (W271: their quotient is a place's
  // comparisons, the handful of boxes binned near it rather than every box the grid holds).
  u64 zone_places = 0;
  u64 zone_visits = 0;
  // **Each sector's solve** (W277; wind_field.md, "What a city tile costs"): its grid's cells (0
  // where no box reaches the tile and nothing was solved), its relaxation sweeps, its seconds and
  // the zones' share of them, and the largest divergence it left (the solve's tolerance is 10^-4);
  // `capped` counts the sectors whose solve reached its sweep ceiling before the tolerance.
  u64 sector_cells[k_wind_place_sectors] = {};
  u32 sector_sweeps[k_wind_place_sectors] = {};
  f64 sector_seconds[k_wind_place_sectors] = {};
  f64 sector_zone_seconds[k_wind_place_sectors] = {};
  f64 sector_divergence[k_wind_place_sectors] = {};
  u32 capped = 0;
  // **The solves' work, whichever ran** (W298; wind_field.md, "The solve by multigrid"): the cells
  // relaxed over every sector and level, and a sector's whole multigrid cycles (0: the line solve).
  u64 cell_sweeps = 0;
  u32 sector_cycles[k_wind_place_sectors] = {};
};

// One tile's build: its boxes (the tile's own and its apron's), its corner and cells, the slices'
// heights (ascending; empty: the pedestrian layer alone, 2 m), the ground's roughness the free
// wind's profile has, and the ceiling on a sector grid's cells (a build past it is refused before
// anything is allocated, and the load refuses it first through `WindFieldBuilder::sector_cells`).
struct WindFieldBuildDesc {
  std::span<const WindFieldBox> boxes;
  i64 corner_x_mm = 0;
  i64 corner_z_mm = 0;
  u32 nx = 0;
  u32 nz = 0;
  f64 cell_m = 4.0;
  std::span<const f64> layers_m;
  f64 ground_y = 0.0;
  f64 z0_m = 0.5;
  u64 max_sector_cells = k_wind_field_max_sector_cells;
  // **A tile of a field over many tiles** (W271; wind_field.md, "A field over a city"): false is
  // the one-tile form (each sector's grid the tile plus an apron of the tallest box's heights, so a
  // scene that fits one tile draws what it drew); true takes, for each sector, only the boxes whose
  // zones reach the tile and the grid round those zones, on the sector's lattice from the world's
  // origin, so two neighbouring tiles' grids share their cells. `boxes` may then be every box of
  // the scene: the build picks.
  bool reach = false;
  // **The mass-consistent step by multigrid** (W298; wind_field.md, "The solve by multigrid"):
  // false is the line relaxation; true reaches the same tolerance in fewer passes over a sector's
  // grid and holds more a cell while it does. The renderer sets it from
  // `renderer.wind.field_multigrid`.
  bool multigrid = false;
  // **A stop asked while the tile builds** (W271, W277; wind_field.md, "What a load waits for"):
  // null, or a function the builder calls with `stop_context` before each relaxation sweep, giving
  // the tile up (false, the error saying it was stopped) once it answers true. A city tile's solve
  // is minutes on one thread, so a scene's release waits for one sweep and not for the tile. A
  // function and not a flag, so the renderer's several workers share one flag and a case can count
  // the sweeps that asked.
  bool (*stop)(const void* context) = nullptr;
  const void* stop_context = nullptr;
  // **Each sector's end** (W277): null, or called on the building thread as each sector's solve
  // ends, with the report so far, so a long form says where a tile is before its bound ends it.
  void (*sector_done)(const void* context, u32 sector,
                      const WindFieldBuildReport& so_far) = nullptr;
  const void* sector_context = nullptr;
};

// **What a built tile is kept under** (W216; wind_field.md, "A built tile kept and read back"): the
// hash of everything `WindFieldBuilder::build` reads for a desc and of nothing else, and the
// builder's own version, which the hash holds too and a stored file repeats. A `key` of 0 is none.
struct WindFieldTileKey {
  u64 key = 0;
  u32 version = 0;
};

// A field builder: a capability registers one under a name (wind_field's is "field"); the renderer
// asks for it by name and refuses a scene whose field no builder in the executable can build.
struct WindFieldBuilder {
  const char* name = nullptr;
  bool (*build)(const WindFieldBuildDesc& desc, WindFieldTile& out, WindFieldBuildReport* report,
                std::string* error) = nullptr;
  // The cells of the largest sector grid `build` would solve for `desc`, computed without building
  // or allocating: what the load holds to `desc.max_sector_cells`.
  u64 (*sector_cells)(const WindFieldBuildDesc& desc) = nullptr;
  // The key `build`'s tile for `desc` is kept under, computed without building. Two descs of one
  // key build one tile's bytes, so whatever moves a byte moves the key. Null: its tiles are never
  // kept, and each load builds them.
  WindFieldTileKey (*tile_key)(const WindFieldBuildDesc& desc) = nullptr;
};
// Registers a builder; false (and nothing registered) for a null name or function, or a second
// builder under a name. Called from a capability's static registrar, before main.
bool add_wind_field_builder(const WindFieldBuilder& builder) noexcept;
const WindFieldBuilder* find_wind_field_builder(std::string_view name) noexcept;
Vector<std::string_view> wind_field_builder_names();

}  // namespace engine::gfx
