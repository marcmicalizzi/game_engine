#pragma once

// **A lamp throws a picture** (roadmap R459; docs/subsystems/renderer.md, "A lamp's picture"): a
// spot's light taken through a flat slide across its axis — an image, or stripes or squares drawn by
// a formula — inside `light_sample` (material.slang, `lamp_picture`), where a photometric web is
// read, so the resolve, a traced hit and the reference path tracer see the one slide.
//
// **Where a light's record is, with no word of `ResolveLight` or `ResolveParams` spent.** The
// records lie in the same buffer as the frame's lights, behind them, on the lights' own 64-byte
// step. A pictured light says how many such steps past *itself* its record is, in the low bits of
// `direction_type.w`: the value is the bits of `k_light_spot` (1.0f) plus that distance, a float a
// little over 1. Every other reader of the word asks only whether it is at least 0.5 (a spot), at
// least 1.5 (at infinity) or equal to `k_light_directional`, and reads a pictured spot as a spot.
// The distance is from the light and not from the array's head because the path tracer reads the
// lamps through an address in the array's middle (`PathTraceParams::lamps`).

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/visibility_resolve.h>

#include <bit>

namespace engine::gfx {

// The specialization constant material.slang's `k_scene_lamp_pictures` is: given, true, to the
// resolve's, the bounce's and the reference path tracer's pipelines where a lamp of the scene names
// a picture, and to no pipeline otherwise. Unset, it is false and the read folds away.
inline constexpr u32 k_spec_scene_lamp_pictures = 459u;

// `LampPicture::kind`: what the slide is in the low bits, and whether an image tiles.
inline constexpr u32 k_lamp_picture_bars = 1u;
inline constexpr u32 k_lamp_picture_grid = 2u;
inline constexpr u32 k_lamp_picture_image = 3u;
inline constexpr u32 k_lamp_picture_kind_mask = 3u;
inline constexpr u32 k_lamp_picture_repeat = 4u;

// One light's slide for the frame. Mirrors LampPicture in material.slang. 64 bytes: the step of the
// light array it lies behind.
struct LampPicture {
  Vec3 u_axis{};           // the way the picture's width runs, unit, perpendicular to the light's axis
  f32 widths_a_slope = 0;  // 0.5 / tan(half angle): picture widths a unit of tangent off the axis
  Vec3 v_axis{};           // down the picture: axis x u_axis
  f32 reserved = 0;        // written 0; no shader reads it
  // The picture's plane in widths from the axis times `scale`, less `offset`: a pattern's periods, or
  // an image's UV from its centre. `offset` is the drift at the frame's world time, a fraction.
  Vec2 scale{};
  Vec2 offset{};
  f32 open = 0;  // a pattern's lit share of a period
  u32 kind = 0;  // k_lamp_picture_*
  u32 image = 0;         // an image's bindless slot; 0 with a pattern, which reads none
  u32 sampler_slot = 0;  // and its sampler's
};
static_assert(sizeof(LampPicture) == sizeof(ResolveLight));

// `direction_type.w` of a spot whose record lies `steps` light-sized steps past it. `steps` is at
// least 1 and under 2^22, which keeps the value under 1.5; 0 is a spot with no picture.
inline constexpr u32 k_lamp_picture_max_steps = (1u << 22u) - 1u;
inline f32 lamp_picture_word(u32 steps) noexcept {
  return std::bit_cast<f32>(std::bit_cast<u32>(k_light_spot) + steps);
}
// The distance back, 0 for a light with no picture: material.slang's arithmetic.
inline u32 lamp_picture_steps(f32 word) noexcept {
  if (!(word > k_light_spot) || !(word < 1.5f)) return 0u;
  return std::bit_cast<u32>(word) - std::bit_cast<u32>(k_light_spot);
}

}  // namespace engine::gfx
