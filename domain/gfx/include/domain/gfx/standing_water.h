#pragma once

// **Water standing in the ground's small hollows, as the lighting reads it** (roadmap W409;
// docs/subsystems/terrain.md, "Standing water"): a signed depth of water at the points of a world
// lattice, found once at load by the renderer (systems/renderer/standing_water.h) and named by the
// terrain's record (`TerrainRecord::standing_water`). This header is the buffer's one CPU
// definition — the block at its head, the pages, a point's encoding — and the twin of the shader's
// lookup (shaders/standing_water.slang), operation for operation, so what a test or a caller asks
// here is what a pixel is given.
//
// **The buffer**: `StandingWaterParams`, then `tiles_x * tiles_z` pages, each a stored tile's slot
// or `k_standing_water_no_tile`, then the slots, `tile_words` words each. A tile holds
// (cells + 1)^2 points, its far row and column its neighbours' first, so a cell never reads two
// tiles; a point is sixteen bits, two a word, a signed count of tenths of a millimetre: the water's
// level less the ground, above zero under water and below it beside water. A tile with no point
// under water is not stored.
//
// **Why a signed depth.** The edge of a puddle is where a level plane meets the ground, which is
// between two lattice points and hardly ever at one. Depth is linear along the ground's own
// lattice, so the interpolated sign changes where the ground crosses the level, and the edge has
// the ground's resolution and not a mask's steps.

#include <core/base/types.h>

#include <cmath>
#include <span>

namespace engine::gfx {

// The scene states standing water (standing_water.slang, `k_scene_standing_water`): given to every
// pipeline that shades the ground — the resolve's variants, its two sun passes, the pixel classes,
// the bounce's sample pass and the reference tracer — and to none of a scene that states none. The
// number is the join's to give; until then this does not compile, by its name.
inline constexpr u32 k_spec_scene_standing_water = W409_STANDING_WATER_CONSTANT_OWED;

struct StandingWaterParams {
  i32 tile_x0 = 0;
  i32 tile_z0 = 0;
  u32 tiles_x = 0;
  u32 tiles_z = 0;
  u32 spacing_mm = 0;
  u32 cells = 0;  // a tile's side in cells
  u32 tile_words = 0;
  u32 pad = 0;
};
static_assert(sizeof(StandingWaterParams) == 32);

inline constexpr u32 k_standing_water_no_tile = 0xFFFFFFFFu;
inline constexpr f32 k_standing_water_unit_m = 1e-4f;  // a tenth of a millimetre
inline constexpr i32 k_standing_water_dry = -32768;    // no water within a cell
// The film's weight by its depth, the live water's numbers (water.slang, `water_live_film`).
inline constexpr f32 k_standing_water_from_m = 1e-4f;
inline constexpr f32 k_standing_water_whole_m = 2e-3f;

inline constexpr u32 standing_water_tile_words(u32 cells) noexcept {
  return ((cells + 1u) * (cells + 1u) + 1u) / 2u;
}

// One axis of a point: terrain_material.slang's `terrain_mask_axis`, whose float steps these are.
inline void standing_water_axis(i32 cell, f32 local_mm, i64 spacing, i64 cells, i64& tile,
                                u32& point, f32& frac) noexcept {
  const auto floor_div = [](i64 a, i64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
  const f32 whole = std::floor(local_mm);
  const i64 mm = static_cast<i64>(cell) * 64000 + static_cast<i64>(whole);
  i64 q = floor_div(mm, spacing);
  f32 t = (static_cast<f32>(mm - q * spacing) + (local_mm - whole)) / static_cast<f32>(spacing);
  if (t >= 1.0f) {
    q += 1;
    t -= 1.0f;
  }
  tile = floor_div(q, cells);
  point = static_cast<u32>(q - tile * cells);
  frac = t;
}

// Point `i` of a stored tile, in tenths of a millimetre.
inline i32 standing_water_point(const u32* tile, u32 i) noexcept {
  const u32 word = tile[i >> 1];
  const u32 bits = (i & 1u) != 0u ? word >> 16 : word & 0xFFFFu;
  return static_cast<i32>(bits ^ 0x8000u) - 32768;
}

// The signed depth of water, metres, at a point given as a frame gives it: the eye's 64 m cell and
// the point's millimetres from that cell's corner, both by axis. False, and `depth_m` 0, where the
// buffer holds no water near.
inline bool standing_water_depth_m(std::span<const u32> buffer, i32 cell_x, i32 cell_z,
                                   f32 local_x_mm, f32 local_z_mm, f32& depth_m) noexcept {
  depth_m = 0.0f;
  constexpr u32 head = sizeof(StandingWaterParams) / sizeof(u32);
  if (buffer.size() < head) return false;
  const i32 tile_x0 = static_cast<i32>(buffer[0]);
  const i32 tile_z0 = static_cast<i32>(buffer[1]);
  const u32 tiles_x = buffer[2], tiles_z = buffer[3], spacing = buffer[4], cells = buffer[5];
  const u32 tile_words = buffer[6];
  i64 tx = 0, tz = 0;
  u32 px = 0, pz = 0;
  f32 fx = 0.0f, fz = 0.0f;
  standing_water_axis(cell_x, local_x_mm, spacing, cells, tx, px, fx);
  standing_water_axis(cell_z, local_z_mm, spacing, cells, tz, pz, fz);
  const i64 rx = tx - tile_x0, rz = tz - tile_z0;
  if (rx < 0 || rz < 0 || rx >= static_cast<i64>(tiles_x) || rz >= static_cast<i64>(tiles_z))
    return false;
  const u32* pages = buffer.data() + head;
  const u32 slot = pages[static_cast<u64>(rz) * tiles_x + static_cast<u64>(rx)];
  if (slot == k_standing_water_no_tile) return false;
  const u32* tile = pages + static_cast<u64>(tiles_x) * tiles_z + static_cast<u64>(slot) * tile_words;
  const u32 side = cells + 1u;
  const u32 i = pz * side + px;
  const auto at = [tile](u32 k) {
    return static_cast<f32>(standing_water_point(tile, k)) * k_standing_water_unit_m;
  };
  const auto mix = [](f32 a, f32 b, f32 t) { return a + (b - a) * t; };
  depth_m = mix(mix(at(i), at(i + 1u), fx), mix(at(i + side), at(i + side + 1u), fx), fz);
  return true;
}

// The film's weight there, [0, 1].
inline f32 standing_water_cover(f32 depth_m) noexcept {
  const f32 t = (depth_m - k_standing_water_from_m) /
                (k_standing_water_whole_m - k_standing_water_from_m);
  return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
}

}  // namespace engine::gfx
