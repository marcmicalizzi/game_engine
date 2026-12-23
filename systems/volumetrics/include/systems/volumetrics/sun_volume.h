#pragma once

// **The sun's visibility in the air, for the medium under traced shadows** (roadmap R465;
// docs/subsystems/volumetrics.md, "Shafts under traced shadows"; the grounding and the choice of
// form are docs/experiments/medium-shafts-grounding.md). Off by default (`volumetrics.shafts.on`).
//
// A few nested lattices of points round the eye, each a plain lattice of the *world*, hold one bit a
// point: whether the ray from it to the sun's middle meets the frame's structures. A froxel reads
// them along its own line to the sun. The points do not turn with the view, so a turn of the camera
// asks the same questions; the froxels, which do turn, only choose where to read the answers.
//
// Everything here is the CPU half, with no device: how the lattices lie round an eye, which points a
// frame asks, which it asks again, and what a froxel makes of the answers. The shader's half
// (shaders/sun_volume.slang) is the same arithmetic in the same order; change one and the other in
// the same commit (tests/sun_volume_tests.cpp).
//
// **Three axes, in the volume's order.** Points are asked in slices across `a`, the world axis the
// sun's direction has most of; `u` and `v` are the two after it. A slice is `slice` metres from the
// next, twice a point's distance to its neighbours in the slice (`cell`).
//
// **No absolute position reaches the card** (ADR-0053): a lattice's place is found here in whole
// steps from the eye's 64 m cell, and the card is given the window's corner from the eye and the low
// bits of its index.

#include <core/base/types.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <systems/renderer/frame_pass.h>

namespace engine::volumetrics {

inline constexpr u32 k_sun_volume_max_levels = 6;
// A frame-pass view is one of at most this many (renderer::k_max_views, asserted in the source).
inline constexpr u32 k_sun_volume_max_views = 8;
// The tiles a view's farthest surfaces are kept in, so a point behind them asks nothing.
inline constexpr u32 k_sun_tiles_x = 20;
inline constexpr u32 k_sun_tiles_y = 12;
inline constexpr u32 k_sun_tiles = k_sun_tiles_x * k_sun_tiles_y;
// A level answers for the air within `side / 2 - k_sun_volume_margin` of its cells of the eye, the
// largest of the three axes' distances: what is left holds the spline's two cells, the four the
// sun's line can lean over two slices, and the cell the window snaps by. Over the last
// `k_sun_volume_band` of them it hands over to the next.
inline constexpr u32 k_sun_volume_margin = 8;
inline constexpr u32 k_sun_volume_band = 4;
// Below this height of the sun's direction the volume is not made: the sun's middle is 2.9 degrees
// under the horizon and its light in the air near the ground is none.
inline constexpr f32 k_sun_volume_low_sun = -0.05f;
// A sun that turned by more than this since the last frame (0.1 degrees, in radians) is a jump: the
// kept answers are another sun's.
inline constexpr f32 k_sun_volume_jump = 1.745e-3f;

// What a volume is made of. `sun_volume_desc` brings any request to one that can be made.
struct SunVolumeDesc {
  f32 cell_m = 0.25f;  // the finest level's cell: a power of two, 1/8 to 1 m
  u32 side = 64;       // cells a side of a slice, 64 or 128; half as many slices
  u32 levels = 6;      // each twice the last, 1 to k_sun_volume_max_levels
  u32 refresh = 1;     // frames in which every point is asked once: 1 (no history), 2, 4 or 8
};
SunVolumeDesc sun_volume_desc(f32 cell_m, u32 side, u32 levels, u32 refresh) noexcept;
u32 sun_volume_level_words(const SunVolumeDesc& desc) noexcept;  // of 32 cells, eight bytes each
u64 sun_volume_bytes(const SunVolumeDesc& desc) noexcept;

// One level, GPU-mirrored (48 bytes; shaders/sun_volume.slang's `SunVolumeLevel`), in u, v, a.
struct SunVolumeLevel {
  f32 corner[3] = {};  // the window's lowest corner from the eye, metres
  f32 cell = 0.0f;
  i32 lo[3] = {};  // the low 32 bits of that corner's index in the world's lattice
  f32 slice = 0.0f;
  i32 shift[3] = {};  // cells the window has moved since the frame before
  u32 kept = 0;       // 1: the frame before asked this very lattice of this very sun
};

// One view, GPU-mirrored (144 bytes).
struct SunVolumeView {
  Vec4 row_x;  // the rows of the view's projection a point's place in the picture is read from
  Vec4 row_y;
  Vec4 row_w;
  Mat4 clip_to_eye;
  u64 visibility = 0;
  u32 width = 0;  // its region of the visibility buffer; 0: a view the medium does not draw
  u32 height = 0;
  u32 tile_w = 1;  // pixels a tile
  u32 tile_h = 1;
  f32 column_x = 0.0f;  // a froxel column in clip units: what the apply reads beside a pixel's own
  f32 column_y = 0.0f;
};

// The frame's block, GPU-mirrored (1,536 bytes).
struct SunVolumeParams {
  Vec4 sun;             // xyz towards the sun's middle, w the depth ratio of two froxel slices
  f32 lean_u = 0.0f;    // the sun's line across a metre of `a`
  f32 lean_v = 0.0f;
  f32 sunward = 1.0f;   // the sign of the sun's direction along `a`
  u32 axis = 1;
  u32 side = 0;
  u32 levels = 0;
  u32 refresh = 1;
  u32 turn = 0;  // which of the `refresh` turns this frame is
  f32 reach = 0.0f;   // cells of a level from the eye it answers within
  f32 near_m = 0.0f;  // the froxels' near distance
  u32 view_count = 0;
  u32 level_words = 0;
  u64 cells = 0;    // uint2[levels * level_words]: blocked bits, known bits
  u64 tiles = 0;    // float[view_count * k_sun_tiles]: the farthest surface, metres
  u64 resolve = 0;  // a view's gfx::ResolveParams: the frame's structures and the shadow's flags
  u64 frame = 0;    // the volume's own count of frames, for a capture
  SunVolumeLevel level[k_sun_volume_max_levels];
  SunVolumeView view[k_sun_volume_max_views];
};

// What a frame leaves for the next: where its windows stood and whose sun it asked. CPU only.
struct SunVolumeState {
  bool valid = false;
  u32 axis = 0;
  Vec3 sun{};
  i64 lo[k_sun_volume_max_levels][3] = {};
  u64 frame = 0;
};

// The world axis a sun's slices are across: the one its direction has most of, the lowest of equals.
u32 sun_volume_axis(Vec3 sun) noexcept;
// Frame axes to the volume's order and back.
Vec3 sun_volume_to_uva(u32 axis, Vec3 x) noexcept;
Vec3 sun_volume_from_uva(u32 axis, Vec3 x) noexcept;

// Lays the levels round `eye` for a sun, moves `state` on to this frame, and leaves the views and
// the addresses to the caller. With `state.valid` false nothing is kept.
void sun_volume_layout(const SunVolumeDesc& desc, Vec3 sun, const WorldEye& eye,
                       SunVolumeState& state, SunVolumeParams& out) noexcept;
// One view's rows, rectangle, tiles and columns.
void sun_volume_view(const renderer::FramePassView& view, u32 froxels_x, u32 froxels_y,
                     SunVolumeView& out) noexcept;

// ---- the shader's functions, on the CPU --------------------------------------------------------

// Where the ray of the cell at window index `c` (u, v, a) leaves from: its middle, in the frame's
// axes, metres from the eye.
Vec3 sun_volume_centre(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept;
// The cell's index inside its own 64 m cell of the world: what the cross-fade's pattern is keyed on,
// so that a scene and its eye moved by whole cells keep it (ADR-0053).
void sun_volume_cell_index(const SunVolumeParams& p, u32 level, const u32 c[3],
                           u32 out[3]) noexcept;
// The word of a window's cell in the buffer, and its bit.
u32 sun_volume_word(const SunVolumeParams& p, u32 level, const u32 c[3], u32& bit) noexcept;
// Whether this frame's turn asks the cell: a function of its index in the world's lattice.
bool sun_volume_turn(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept;
// Whether the frame before's answer at the cell's place is this cell's.
bool sun_volume_kept(const SunVolumeParams& p, u32 level, const u32 c[3]) noexcept;
// Whether any froxel in front of a view's surfaces can read the cell. `tiles` null: no surface.
bool sun_volume_needed(const SunVolumeParams& p, const f32* tiles, u32 level,
                       const u32 c[3]) noexcept;
// The uniform cubic B-spline's four weights at `t` in [0, 1) past the second point.
void sun_volume_spline(f32 t, f32 out[4]) noexcept;
// The level that answers at a distance of `r` metres (the largest axis), and the next one's share.
// False past the last level's reach, where the air is lit.
bool sun_volume_pick(const SunVolumeParams& p, f32 r, u32& level, f32& next) noexcept;
// The sun's visibility at `x`, metres from the eye. `cells` are the buffer's words, two a word of 32
// cells. `missing`, when given, counts the cells it wanted that hold no answer.
f32 sun_volume_lit(const SunVolumeParams& p, const u32* cells, Vec3 x,
                   u32* missing = nullptr) noexcept;

}  // namespace engine::volumetrics
