#pragma once

// **Projected decals** (roadmap R467; docs/subsystems/renderer.md, "Projected decals"): a scene's
// boxes, each with a material laid over the surfaces inside it, as the card reads them.
//
// One block holds them: this header, the boxes in the scene's order, and the grid that lists them
// by region, which is the light grid's own (light_grid.h) built over each box's bounding sphere.
// The block lies behind a frame's lights, and a pipeline of a scene with decals is made with the
// bytes from the lights to it (`k_spec_scene_decals`), so no parameter block carries a word for it
// and a pipeline made without the constant holds no line of it. shaders/decal.slang mirrors the
// structs once and holds the blend; tests/decal_reference.h is the blend in double.
//
// Everything is in the frame's space, whose origin is the eye (ADR-0053): the caller hands each
// centre as it stands from the eye, and nothing here is a world position.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/light_grid.h>
#include <domain/gfx/visibility_resolve.h>

#include <span>

namespace engine::gfx {

// decal.slang's `k_scene_decals`: the bytes from the light array to the decals' block. 0, which is
// what a pipeline not given it reads, is a scene with none.
inline constexpr u32 k_spec_scene_decals = 467u;
// The boxes a scene may hold. It bounds the block and the words a grid's cell takes (eight).
inline constexpr u32 k_max_decals = 256;
// The words of the grid's cells at most (64 KiB): fewer, larger cells past it, never a box left
// out. A quarter of the lights' own, whose 322 spheres are larger and overlap more.
inline constexpr u32 k_decal_grid_words = 16384;

// Mirrors DecalHeader in decal.slang.
struct DecalHeader {
  u32 count = 0;
  u32 grid = 0;  // bytes from this header to the grid's; 0: none, every box is walked in order
  u32 pad[2] = {};
};

// Mirrors DecalBox in decal.slang. A point p of the frame's space is at `q[i] = dot(rows[i].xyz,
// p - centre)` in the box, whose faces are at -0.5 and 0.5; the centre is the rows' fourth
// components, so the difference is taken before the turn and holds its precision.
struct DecalBox {
  Vec4 rows[3]{};     // xyz the box's axis over its size, w the centre's x, y and z
  u32 material = 0;   // its row of the scene's material table
  f32 opacity = 1.0f;
  f32 cos_full = 0.5f;  // the facing's cosine at and past which it is whole
  f32 cos_none = 0.17f;  // at and under which it is gone; below `cos_full`
};

// What a caller knows of a decal, its centre in the frame's space.
struct DecalPlace {
  Vec3 centre{};
  Quat turn{};
  Vec3 size{1.0f, 1.0f, 1.0f};
};

// The box's rows for `place`; the other four fields are left as they were.
void place_decal(const DecalPlace& place, DecalBox& box) noexcept;

// The sphere round a box, as the light whose reach it is: what the grid is built over.
ResolveLight decal_reach(const DecalPlace& place) noexcept;

// The most a block of `count` decals takes; 0 for none.
u64 decal_block_room(u32 count) noexcept;

// Writes the block into `out` (at least `decal_block_room(boxes.size())` bytes) and returns the
// bytes written, 0 with no box or too many. `reach` is `decal_reach` of each box, in the same
// order, and `cells` the grid's working words: with none of them, or a centre that is not a number,
// the block has no grid and every box is walked, the same picture. Allocates nothing.
u64 write_decal_block(std::span<const DecalBox> boxes, std::span<const ResolveLight> reach,
                      std::span<u32> cells, u8* out) noexcept;

}  // namespace engine::gfx
