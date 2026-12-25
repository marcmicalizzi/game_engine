#pragma once

// **A lamp's shadow map** (roadmap R461; docs/subsystems/gfx.md, "A lamp's shadow map";
// docs/subsystems/renderer.md, "Lamps in the maps"): the block a resolve without ray queries reads
// a spot light's shadow through, and the arithmetic the CPU and shaders/lamp_shadow_map.slang
// share. A lamp's map is one more tile of the sun's depth atlas (`ShadowMapParams`), drawn by the
// same cull pass and the same rasterizer from the lamp instead of from the sun, and answered behind
// the same query (`shadow_visibility` in visibility_resolve.slang). The renderer picks the lamps
// and fits the maps (systems/renderer/lamp_shadow_maps.h).
//
// **One perspective a spot.** With d the depth along the spot's axis, the tile's depth is
// `a + b / d`: 1 at the near plane, 0 at the light's reach (reversed, like every depth here). Over
// a plane, 1 / d is a linear function of the tile's coordinates — n . (d (f + u r + v up)) is
// constant on it — so the depth a flat receiver has at every texel of the filter is exact from its
// normal alone, which is the cascades' receiver-plane bias carried to a perspective map.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>

namespace engine::gfx {

// The most lamps with a map in one frame: the 2 x 2 tiles one cascade's square of the atlas holds.
inline constexpr u32 k_max_lamp_maps = 4;
// The specialization constant lamp_shadow_map.slang's `k_scene_lamp_maps` is, declared by the
// modules that trace no ray and set where `renderer.shadow.lamp_maps` asks for a map. Unset it is
// 0 and the driver folds the whole arm out, so a pipeline made without it is the one the tree made
// before R461. The id is dealt when the row is built (here and in lamp_shadow_map.slang); until
// then neither compiles.
inline constexpr u32 k_spec_scene_lamp_maps = R461_SPEC_CONSTANT_OWED;
// The filter reads two texels each side of the point's own (3 x 3 bilinear taps, a 4 x 4 texel
// footprint) and the point moves by less than half a texel along its normal, so a tile is fit this
// many texels wider than the cone on every side and no point the cone lights reads past the tile.
inline constexpr u32 k_lamp_map_guard_texels = 3;

// Mirrors LampShadowMap in lamp_shadow_map.slang. 80 bytes. Every position and axis is in the
// frame's space, whose origin is the eye (ADR-0053), as the light array is.
struct LampShadowMap {
  Vec4 position{};  // xyz the lamp, w `b`
  Vec4 right{};     // xyz unit, the tile's columns; w 1 / tan(half the tile's angle)
  Vec4 up{};        // xyz unit, against the tile's rows; w a texel's width at a depth of one unit
  Vec4 forward{};   // xyz unit, the spot's axis; w `a`
  u32 owner = 0;    // the light's index in the array plus one, as `shadow_visibility` names it
  u32 x = 0;        // the tile's first texel in the atlas
  u32 y = 0;
  u32 pad = 0;
};
static_assert(sizeof(LampShadowMap) == 80);

// Mirrors LampMapParams in lamp_shadow_map.slang. 336 bytes, **right behind the frame's
// `ShadowMapParams`**, there and read only where `ShadowMapParams::light_right.w` is not zero: the
// atlas's slot, sampler, size, slope clamp and normal offset are that block's.
struct LampMapParams {
  LampShadowMap maps[k_max_lamp_maps];
  u32 count = 0;
  u32 side = 0;            // texels a side of a lamp's tile
  f32 bias_texels = 0.0f;  // the constant half of the bias, in the map's texels at the receiver
  f32 pad = 0.0f;
};
static_assert(sizeof(LampMapParams) == 336);
static_assert(sizeof(LampMapParams) % 16 == 0, "the block is read as float4 rows on the GPU");
static_assert(sizeof(ShadowMapParams) == 400,
              "lamp_shadow_map.slang finds this block by k_shadow_map_params_bytes");

// The map of a spot at `position` (the frame's space) shining along the unit `axis`, whose cone's
// outer half-angle has the tangent `tan_outer`, from `near_m` to `far_m` along the axis, over a
// tile of `side` texels. The tile spans the cone and `k_lamp_map_guard_texels` a side.
// `owner`, `x` and `y` are the caller's.
inline LampShadowMap make_lamp_shadow_map(Vec3 position, Vec3 axis, f32 tan_outer, f32 near_m,
                                          f32 far_m, u32 side) noexcept {
  // `shadow_light`'s frame of the direction **towards** the light: right x up points back at the
  // lamp, as a cascade's points at the sun, so the triangles wind the same way in both.
  const ShadowLight light = shadow_light(axis * -1.0f);
  const f32 texels = static_cast<f32>(side);
  const f32 guard = 2.0f * static_cast<f32>(k_lamp_map_guard_texels);
  const f32 tan_half = tan_outer * texels / (texels - guard);
  const f32 b = near_m * far_m / (far_m - near_m);
  LampShadowMap out;
  out.position = Vec4{position, b};
  out.right = Vec4{light.right, 1.0f / tan_half};
  out.up = Vec4{light.up, 2.0f * tan_half / texels};
  out.forward = Vec4{light.direction * -1.0f, -b / far_m};
  return out;
}

// The frame's space to the map's clip space, for the cull pass's planes and the rasterizer: x and y
// over the tile and depth `a + b / d` once divided by w = d.
inline Mat4 lamp_map_view_proj(const LampShadowMap& map) noexcept {
  const Vec3 position = map.position.xyz();
  const Vec3 forward = map.forward.xyz();
  const auto row = [&](Mat4& m, u32 r, Vec3 axis, f32 scale, f32 offset) {
    m.at(r, 0) = axis.x * scale;
    m.at(r, 1) = axis.y * scale;
    m.at(r, 2) = axis.z * scale;
    m.at(r, 3) = -dot(axis, position) * scale + offset;
  };
  Mat4 m;
  row(m, 0, map.right.xyz(), map.right.w, 0.0f);
  row(m, 1, map.up.xyz(), map.right.w, 0.0f);
  row(m, 2, forward, map.forward.w, map.position.w);
  row(m, 3, forward, 1.0f, 0.0f);
  return m;
}

// What the filter compares a receiver against: the point's place in the tile in texels (texel k's
// centre at k), its depth there, and the depth its plane gains a texel along the columns and the
// rows. `inside` is false for a point the map holds nothing about, which is lit.
struct LampMapLookup {
  bool inside = false;
  f32 u = 0.0f;
  f32 v = 0.0f;
  f32 z = 0.0f;
  f32 dzdu = 0.0f;
  f32 dzdv = 0.0f;
};

// The lookup in lamp_shadow_map.slang's `lamp_tile_visibility`, operation for operation, without
// the normal offset before it and the constant bias after it.
inline LampMapLookup lamp_map_lookup(const LampShadowMap& map, u32 side, Vec3 point, Vec3 normal,
                                     f32 max_slope) noexcept {
  LampMapLookup out;
  const Vec3 to = point - map.position.xyz();
  const f32 d = dot(to, map.forward.xyz());
  if (!(d > 0.0f)) return out;
  const f32 inv_d = 1.0f / d;
  const f32 res = static_cast<f32>(side);
  const f32 x = dot(to, map.right.xyz()) * inv_d * map.right.w;
  const f32 y = dot(to, map.up.xyz()) * inv_d * map.right.w;
  out.u = (x * 0.5f + 0.5f) * res - 0.5f;
  out.v = (0.5f - y * 0.5f) * res - 0.5f;
  out.z = map.forward.w + map.position.w * inv_d;
  // The receiver's plane: how far along the axis it runs for a unit across it, at the point.
  const f32 facing = -dot(normal, to) * inv_d;
  const f32 inv_facing = 1.0f / (facing > 1.0e-4f ? facing : 1.0e-4f);
  const auto slope = [&](Vec3 across) {
    const f32 s = dot(normal, across) * inv_facing;
    return s < -max_slope ? -max_slope : s > max_slope ? max_slope : s;
  };
  const f32 scale = map.position.w * inv_d * map.up.w;  // depth units a unit of slope, a texel
  out.dzdu = -slope(map.right.xyz()) * scale;
  out.dzdv = slope(map.up.xyz()) * scale;
  out.inside = out.z >= 0.0f && out.z <= 1.0f;
  return out;
}

}  // namespace engine::gfx
