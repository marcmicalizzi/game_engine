#pragma once

// Snow on things (roadmap W410; docs/subsystems/renderer.md, "Snow on things"): the two records
// snow_cover.slang reads, and the constant that compiles it in. The rule itself is the shader's, held
// to a mirror in double by snow_cover_tests.cpp (snow_cover_reference.h).

#include <core/base/types.h>
#include <domain/gfx/visibility_resolve.h>

#include <bit>

namespace engine::gfx {

// The specialization constant material.slang's `k_scene_snow` is: given, true, to the resolve's, the
// sun pass's, the bounce's and the reference path tracer's pipelines where the scene's ground asks
// for its snow on things, and to the half pass's, which is made from the sun pass's word and reads
// nothing of it; to no pipeline otherwise. Unset, it is false.
inline constexpr u32 k_spec_scene_snow = 410u;

// The record's row of the material table: its first, or its second where the scene's wet surfaces
// have a record of their own (`WetSurfaceRecord`, W408), which is always entry 0. The shader's
// `snow_cover_row` asks the same of its constant, `k_spec_scene_wet`.
constexpr u32 snow_cover_row(bool wet_surfaces) noexcept { return wet_surfaces ? 1u : 0u; }

// **The scene's snow**, one material-table entry (128 bytes) no cluster names, at `snow_cover_row`,
// mirrored in snow_cover.slang. A scene without the switch has no such row: its table is as long as
// it was.
struct SnowCover {
  u32 layer = 0;          // the snow layer's row of the table
  u32 record = 0;         // the terrain record's row
  i32 line_cell = 0;      // the snowline's cell on the world's 64 m grid, and its metres in it: a
  f32 line_local = 0.0f;  // height above it is formed from the eye's cell, never a world height
  f32 blend_m = 0.0f;
  f32 aspect_m = 0.0f;
  f32 pole_x = 0.0f;  // of length one
  f32 pole_z = -1.0f;
  f32 sluff_lo = 0.0f;  // rise over run: whole to here, gone from `sluff_hi`
  f32 sluff_hi = 0.0f;
  u32 hold_count = 0;
  u32 pad0 = 0;   // where a material keeps its flags, so a reader of flags finds none
  u64 holds = 0;  // device address of a SnowHold per material row, or 0
  u32 pad[18] = {};
};
static_assert(sizeof(SnowCover) == sizeof(ResolveMaterial),
              "the scene's snow is one material-table entry");

// A material's own hold (`engine.scene.MeshMaterialSnow`), one a row of the table where any mesh of
// the scene states one: the share of the cover it keeps, and the slope its snow slides off at.
struct SnowHold {
  f32 hold = 1.0f;
  f32 sluff_lo = 0.0f;
  f32 sluff_hi = 0.0f;
  f32 pad = 0.0f;
};

inline ResolveMaterial pack_snow_cover(const SnowCover& cover) noexcept {
  return std::bit_cast<ResolveMaterial>(cover);
}

}  // namespace engine::gfx
