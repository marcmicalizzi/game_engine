#pragma once

// **Puddles: where water stands on a scene's ground** (roadmap W409; docs/subsystems/terrain.md,
// "Standing water"; the grounding, docs/experiments/puddles-grounding.md). The scene states an
// amount of water over a square of the ground (`engine.scene.TerrainStandingWater`); the load asks
// the ground its own heights on the world's lattice there, finds every hollow, fills each from the
// water that fell on it, and hands the lighting a signed depth of water a point
// (domain/gfx/standing_water.h). Never the drawn triangles, whose cut changes with the eye: the map
// is a function of the scene alone.
//
// **The rule between a film and a body of water** is here and nowhere else. A point of the ground
// under a body the scene states, in a water channel or over a hole is a drain: it holds no film and
// water runs off into it. And a hollow whose water would stand deeper than `k_standing_water_body_mm`
// holds none either, counted (`left_to_bodies`): water that deep is `Scene.water`'s to state. So the
// two never draw on one point.
//
// Everything is integers past the heights' rounding, one thread, ties by index: the same scene gives
// the same words on every toolchain whose heights agree, whatever the pool.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <systems/renderer/terrain.h>

#include <span>
#include <string>

namespace engine::renderer {

// What a scene may state (scene.schema, `TerrainStandingWater`).
inline constexpr f32 k_standing_water_min_amount_mm = 0.1f;
inline constexpr f32 k_standing_water_max_amount_mm = 100.0f;
inline constexpr i64 k_standing_water_min_cell_mm = 50;
inline constexpr i64 k_standing_water_max_cell_mm = 1000;
inline constexpr u32 k_standing_water_max_cells = 2048;  // a side of the square
// The deepest water a film stands for, millimetres: the most a kerb's design lets stand, borrowed
// as a boundary; no measured difference between a puddle and a pond was found
// (puddles-grounding.md, "What the code takes").
inline constexpr i32 k_standing_water_body_mm = 100;
// A stored tile's side in cells: (32 + 1)^2 points in 2,180 bytes, and four bytes a page.
inline constexpr u32 k_standing_water_tile_cells = 32;

// A rectangle of the world's lattice at `cell_mm`: point (i, j) stands at ((i0 + i) cell_mm,
// (j0 + j) cell_mm), and the arrays below are nz rows of nx.
struct StandingWaterGrid {
  i64 i0 = 0;
  i64 j0 = 0;
  u32 nx = 0;
  u32 nz = 0;
  i64 cell_mm = 0;
};

// What was found: the signed depth of water at every point in tenths of a millimetre — the level
// less the ground where water stands and at the dry points beside it (at most -1 there), and
// `gfx::k_standing_water_dry` elsewhere — with what the load says of it.
struct StandingWaterField {
  StandingWaterGrid grid;
  Vector<i16> depth;
  u32 hollows = 0;         // that hold a film
  u32 spilled = 0;         // of them, full to their lowest rim, the rest run off
  u32 left_to_bodies = 0;  // hollows left dry because their water would be a body's
  u32 wet_points = 0;
  i32 deepest = 0;  // tenths of a millimetre
};

// **The hollows and their levels.** `heights` in metres; `drains`, a byte a point, not zero where
// the ground holds no film and lets water out, or empty for none; the rectangle's edge always
// drains. A hollow is a connected set of points (each beside its eight neighbours) under its lowest
// way out, found by Priority-Flood; its water is `amount_mm` over each of its points and no more,
// and stands at the level that holds it, or at the way out where there is more than it holds. False,
// with a sentence, for spans that do not fit the grid and for a height that is no number.
bool find_standing_water(const StandingWaterGrid& grid, std::span<const f32> heights,
                         std::span<const u8> drains, f32 amount_mm, StandingWaterField& out,
                         std::string* error);

// The buffer the shaders read (domain/gfx/standing_water.h), empty where nothing stands.
struct StandingWaterUpload {
  Vector<u32> words;
  u32 tiles = 0;  // stored
  // The field's counts, for the log.
  u32 hollows = 0;
  u32 spilled = 0;
  u32 left_to_bodies = 0;
  i32 deepest = 0;
};
void pack_standing_water(const StandingWaterField& field, StandingWaterUpload& out);

// Whether the scene states standing water: what the pipelines' constant is decided by, before
// anything is searched, so the early compile and the load give the same answer.
bool standing_water_stated(const TerrainDesc& terrain) noexcept;

// The scene's numbers in their ranges, over a ground with layers that does not move; true for a
// terrain that states none. What the scene reader refuses by.
bool check_standing_water(const TerrainDesc& terrain, std::string* error);

// The load's step: the ground's heights sampled, the hollows found, the buffer laid out. Empty for
// a terrain that states none, and nothing is asked of its ground.
bool prepare_standing_water(const TerrainDesc& terrain, StandingWaterUpload& out,
                            std::string* error);

// The same, uploaded: `out` is the buffer the terrain's record names, and stays empty (address 0)
// where nothing stands.
bool upload_standing_water(const gfx::Device& device, const TerrainDesc& terrain,
                           gfx::BufferResource& out, std::string* error);

// `gfx::k_spec_scene_standing_water` where the scene states standing water, and `spec` as it was
// otherwise: a scene that states none names no new constant to any pipeline.
void scene_standing_water_specialize(gfx::Specialization& spec, bool stated) noexcept;

}  // namespace engine::renderer
