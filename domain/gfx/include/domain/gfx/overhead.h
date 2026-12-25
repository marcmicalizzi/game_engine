#pragma once

// **What stands overhead** (roadmap W407; docs/subsystems/precipitation.md, "The overhead map"): a
// coarse map of the highest thing over each place round the eye, and the one sampler every reader
// asks — the rain, and the wetness and the snow that are to follow it. The format is gfx's and not
// a capability's, as the wind at a place is (wind_place.h), so a reader links nothing for it; the
// renderer fills it (systems/renderer/overhead_map.h).
//
// **What a cell holds**: `k_overhead_cell_m` of ground a side, one 32-bit word. The low half is the
// height of the highest geometry over the cell, signed, in steps of 1/32 m from the map's base; the
// high half a bit for each of the cell's 4 x 4 sub-cells, set where geometry stands over the
// sub-cell's centre. The height says whether a point is under something, the bits put the
// something's edge to an eighth of a metre. A cell with nothing over it is `k_overhead_open`.
//
// **It holds what can shelter, never the ground**: a terrain's own surface is not in it, so a point
// on open ground is open whatever the ground's shape.
//
// **No absolute world position** (ADR-0053): the map wraps on the world's cells, and a reader finds
// its place from where the eye is in its own cell, which the CPU worked out in f64. A scene and its
// eye moved by whole 64 m cells give a reader the same answers from the same operands but one: the
// map is two world cells a side, so after a move of an odd number of them the same words stand half
// a map along, and `eye_cell` with them. `overhead_covered` in shaders/overhead.slang is this
// file's, operation for operation.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <algorithm>
#include <cmath>

namespace engine::gfx {

inline constexpr f32 k_overhead_cell_m = 0.5f;
inline constexpr u32 k_overhead_cells = 256;       // a side; the map wraps past it
inline constexpr u32 k_overhead_sub = 4;           // sub-cells a side of a cell
inline constexpr u32 k_overhead_block_cells = 16;  // a block a side: the unit that is filled
inline constexpr u32 k_overhead_blocks = k_overhead_cells / k_overhead_block_cells;
// The blocks a reader sees: the eye's own and six on every side, all of them filled before a frame
// reads the map. The one block beyond them on every side is filled ahead of the eye and never read,
// so what a frame draws does not depend on how the eye came.
inline constexpr i32 k_overhead_reach_blocks = 6;
inline constexpr u32 k_overhead_window_cells =
    static_cast<u32>(2 * k_overhead_reach_blocks + 1) * k_overhead_block_cells;
inline constexpr f32 k_overhead_steps = 32.0f;  // height steps a metre
inline constexpr i32 k_overhead_none = -32768;  // the low half of a cell with nothing over it
inline constexpr u32 k_overhead_open = 0x00008000u;
inline constexpr u64 k_overhead_bytes = u64{k_overhead_cells} * k_overhead_cells * sizeof(u32);

static_assert((k_overhead_cells & (k_overhead_cells - 1)) == 0);
static_assert(k_overhead_window_cells <= k_overhead_cells);

// Mirrored in shaders/overhead.slang.
struct OverheadParams {
  Vec2 frac;              // the eye's place in its own cell, in cells, [0, 1)
  i32 eye_cell[2] = {};   // the eye's cell on the map, x and z, [0, k_overhead_cells)
  i32 first[2] = {};      // the window's first cell, in cells from the eye's
  f32 base = 0.0f;        // height zero, metres above the eye
  u32 pad = 0;
  u64 cells = 0;          // u32[k_overhead_cells^2], x first; 0: no map, and nothing is overhead
  u64 pad1 = 0;
};

constexpr u32 overhead_word(i32 steps, u32 mask) noexcept {
  return (mask << 16) | (static_cast<u32>(steps) & 0xffffu);
}
constexpr i32 overhead_steps_of(u32 word) noexcept {
  return static_cast<i32>(static_cast<i16>(static_cast<u16>(word & 0xffffu)));
}

// The highest thing over a point of the eye's frame. False where nothing stands over it, where the
// point is past the window, or without a map; else `top` is its height in the eye's frame.
inline bool overhead_top(const OverheadParams& m, const u32* cells, Vec2 xz, f32& top) noexcept {
  top = 0.0f;
  if (cells == nullptr) return false;
  const f32 ux = m.frac.x + xz.x * (1.0f / k_overhead_cell_m);
  const f32 uz = m.frac.y + xz.y * (1.0f / k_overhead_cell_m);
  const f32 fx = std::floor(ux);
  const f32 fz = std::floor(uz);
  // Compared as floats: a far point's cell is outside an integer's range before it is outside the
  // window.
  const f32 wx = fx - static_cast<f32>(m.first[0]);
  const f32 wz = fz - static_cast<f32>(m.first[1]);
  const f32 window = static_cast<f32>(k_overhead_window_cells);
  if (!(wx >= 0.0f && wx < window && wz >= 0.0f && wz < window)) return false;
  const u32 tx = static_cast<u32>(m.eye_cell[0] + static_cast<i32>(fx)) & (k_overhead_cells - 1);
  const u32 tz = static_cast<u32>(m.eye_cell[1] + static_cast<i32>(fz)) & (k_overhead_cells - 1);
  const u32 word = cells[tz * k_overhead_cells + tx];
  const u32 sx = std::min(static_cast<u32>((ux - fx) * static_cast<f32>(k_overhead_sub)),
                          k_overhead_sub - 1);
  const u32 sz = std::min(static_cast<u32>((uz - fz) * static_cast<f32>(k_overhead_sub)),
                          k_overhead_sub - 1);
  if (((word >> (16 + sz * k_overhead_sub + sx)) & 1u) == 0) return false;
  top = m.base + static_cast<f32>(overhead_steps_of(word)) / k_overhead_steps;
  return true;
}

// Whether a point of the eye's frame has something more than `margin` above it. A cell keeps one
// height, its highest, so the low side of a sloped roof reads as under the high side: a reader on
// surfaces gives at least a cell's width times the steepest slope it means to call open.
inline bool overhead_covered(const OverheadParams& m, const u32* cells, Vec3 p,
                             f32 margin) noexcept {
  f32 top = 0.0f;
  return overhead_top(m, cells, Vec2{p.x, p.z}, top) && top > p.y + margin;
}

// Whether a drop reaches `p`. `slope` is how far it moves over the ground (x and z) for each metre
// it falls, so it came from upwind: a point under a roof is still wet where the slanted path passed
// the roof's edge at the roof's height. Something upwind that does not stand over the point (a wall
// in driving rain) is not looked for.
inline bool overhead_sheltered(const OverheadParams& m, const u32* cells, Vec3 p, Vec2 slope,
                               f32 margin) noexcept {
  f32 top = 0.0f;
  if (!overhead_top(m, cells, Vec2{p.x, p.z}, top) || !(top > p.y + margin)) return false;
  const f32 rise = top - p.y;
  const Vec3 above{p.x - slope.x * rise, p.y, p.z - slope.y * rise};
  return overhead_covered(m, cells, above, margin);
}

// The eye's half of the block, in f64 (the world's own arithmetic): its cell on the map, its place
// in the cell and where the window starts. `base_y` is the height the map's steps count from.
inline OverheadParams overhead_params(WorldPos eye, f64 base_y, u64 cells) noexcept {
  OverheadParams p;
  const f64 at[2] = {eye.x / static_cast<f64>(k_overhead_cell_m),
                     eye.z / static_cast<f64>(k_overhead_cell_m)};
  f32 frac[2] = {};
  for (u32 a = 0; a < 2; ++a) {
    const f64 whole = std::floor(at[a]);
    const i64 cell = static_cast<i64>(whole);
    const i64 block = cell >> 4;  // k_overhead_block_cells, rounded down below zero too
    // Below one always: a float32 rounds a fraction just under one up to it.
    frac[a] = std::min(static_cast<f32>(at[a] - whole), 0.99999994f);
    p.eye_cell[a] = static_cast<i32>(cell & static_cast<i64>(k_overhead_cells - 1));
    p.first[a] = static_cast<i32>((block - k_overhead_reach_blocks) *
                                      static_cast<i64>(k_overhead_block_cells) -
                                  cell);
  }
  p.frac = Vec2{frac[0], frac[1]};
  p.base = static_cast<f32>(base_y - eye.y);
  p.cells = cells;
  return p;
}
static_assert(k_overhead_block_cells == 16);  // the shift above

}  // namespace engine::gfx
