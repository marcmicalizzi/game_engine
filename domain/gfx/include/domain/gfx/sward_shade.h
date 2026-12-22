// A sward vertex's own shade on the CPU (G245; docs/experiments/grass-kinds.md, "The vertex's own
// shade"): shaders/sward_shade.slang operation for operation in f32, the record's word, and the
// value of the resolve's constant. The double-precision mirror the two are held to is
// tests/sward_shade_reference.h.
#pragma once

#include <core/base/types.h>
#include <core/math/math.h>

namespace engine::gfx {

// The resolve's specialization constant (visibility_resolve.slang, `k_sward_shade_fade`): 0, the
// module's default, compiles no read of the records; else the occlusion's fade
// (`pack_sward_shade_fade`), which is never 0. A constant of its own because the diagnose word has
// no bit left; and the fade rides in it because it is one pair of numbers a session.
inline constexpr u32 k_spec_sward_shade = 245u;

// The record of a vertex that declares nothing: `geometry::ClusterFileSwardVertex{}` as a
// little-endian word (all the sky, a middle thickness and hue, live).
inline constexpr u32 k_sward_shade_neutral = 0x008080ffu;

// **The hue** is the leaf's chlorophyll over its material's, byte / 128. The reciprocal of a leaf's
// reflectance less its near-infrared's is linear in its chlorophyll from 525 to 555 nm, r2 above
// 0.94 over four species (Gitelson, Gritz and Merzlyak 2003; the abstract read), so with a live
// blade's green 0.12 (`k_sward_leaf_albedo`) and a grass leaf's near-infrared 0.35 (CLM 5's
// technical note, table 2.3.1) the green goes as 1 / (0.12 / 0.35 + (1 - 0.12 / 0.35) c).
inline constexpr f32 k_sward_green_over_nir = 0.342857143f;

// **The age** goes to a senesced leaf: visible reflectance 0.31 against a live one's 0.11 (CLM 5's
// technical note, table 2.3.1, grasses' stem and leaf, which it derives from Asner and others
// 1998; reading its grass stem as a senesced leaf is this engine's, not the note's), so 2.82 times
// the live blade's mean, in the colour the sward's standing dead canopy has (0.16, 0.135, 0.085;
// grass-sward.md, "The canopy's colour").
inline constexpr Vec3 k_sward_senesced_tone{4.53066551f, 1.75209330f, 3.78229665f};

// The share of the fade's end the occlusion is whole up to (chosen; the page says why).
inline constexpr f32 k_sward_shade_whole_share = 0.5f;

// The occlusion's fade in the constant's word: whole up to half of `end_m`, none from `end_m`, each
// in decimetres. Never 0, so a session whose blades hand over at the eye still reads the tones.
inline constexpr u32 pack_sward_shade_fade(f32 end_m) noexcept {
  const f32 dm = end_m * 10.0f + 0.5f;
  const u32 end = !(dm >= 1.0f) ? 1u : dm >= 65535.0f ? 65535u : static_cast<u32>(dm);
  const u32 start = static_cast<u32>(static_cast<f32>(end) * k_sward_shade_whole_share);
  return start | (end << 16);
}

struct SwardShade {
  Vec3 tone{1.0f, 1.0f, 1.0f};
  f32 sky = 1.0f;
};

// shaders/sward_shade.slang, function by function.
inline f32 sward_shade_byte(u32 record, u32 shift) noexcept {
  return static_cast<f32>((record >> shift) & 255u);
}
inline f32 sward_shade_saturate(f32 x) noexcept {
  return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x;
}
inline Vec3 sward_shade_tone(f32 chlorophyll, f32 age) noexcept {
  const f32 green =
      1.0f / (k_sward_green_over_nir + (1.0f - k_sward_green_over_nir) * chlorophyll);
  const Vec3 live{1.0f, green, 1.0f};
  return Vec3{live.x + (k_sward_senesced_tone.x - live.x) * age,
              live.y + (k_sward_senesced_tone.y - live.y) * age,
              live.z + (k_sward_senesced_tone.z - live.z) * age};
}
inline f32 sward_shade_weight(u32 fade, f32 distance_m) noexcept {
  const f32 from = static_cast<f32>(fade & 0xffffu) * 0.1f;
  const f32 to = static_cast<f32>(fade >> 16) * 0.1f;
  if (distance_m <= from) return 1.0f;
  if (distance_m >= to) return 0.0f;
  return (to - distance_m) / (to - from);
}
inline SwardShade sward_shade_at(u32 r0, u32 r1, u32 r2, Vec3 b, u32 fade,
                                 f32 distance_m) noexcept {
  SwardShade shade;
  if (r0 == k_sward_shade_neutral && r1 == k_sward_shade_neutral && r2 == k_sward_shade_neutral)
    return shade;
  const auto mix = [&](u32 shift) {
    return b.x * sward_shade_byte(r0, shift) + b.y * sward_shade_byte(r1, shift) +
           b.z * sward_shade_byte(r2, shift);
  };
  const f32 open = mix(0u) * (1.0f / 255.0f);
  const f32 chlorophyll = mix(16u) * (1.0f / 128.0f);
  const f32 age = mix(24u) * (1.0f / 255.0f);
  shade.tone = sward_shade_tone(sward_shade_saturate(chlorophyll * 0.5f) * 2.0f,
                                sward_shade_saturate(age));
  shade.sky = 1.0f - sward_shade_weight(fade, distance_m) * (1.0f - sward_shade_saturate(open));
  return shade;
}

}  // namespace engine::gfx
