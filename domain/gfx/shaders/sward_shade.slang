// **A sward vertex's own shade** (G245; docs/experiments/grass-kinds.md, "The vertex's own shade").
// No bindings and no entry points, like canopy.slang: the resolve includes it, and
// `domain/gfx/include/domain/gfx/sward_shade.h` is the same arithmetic on the CPU, operation for
// operation, held against the double-precision mirror `domain/gfx/tests/sward_shade_reference.h`.
//
// A record is the container's section 41, four bytes a vertex (`geometry::ClusterFileSwardVertex`),
// read here as one word: the occlusion in bits 0 to 7 (255 the whole sky), the thickness in 8 to
// 15 (read by nothing yet), the hue in 16 to 23 (the leaf's chlorophyll over its material's, 128
// the material's own) and the age in 24 to 31 (0 live, 255 senesced). What made the mesh is never
// asked: a mesh with no section carries the neutral record, which changes nothing.

#pragma once

// gfx::k_sward_shade_neutral: the record of a vertex that declares nothing.
static const uint k_sward_shade_neutral = 0x008080ffu;
// gfx::k_sward_green_over_nir: a live blade's green reflectance over its near-infrared one, what is
// left of the reciprocal law at no chlorophyll (sward_shade.h has the sources of these constants).
static const float k_sward_green_over_nir = 0.342857143;
// gfx::k_sward_senesced_tone: a senesced blade's albedo over the live one's, by channel.
static const float3 k_sward_senesced_tone = float3(4.53066551, 1.75209330, 3.78229665);

// What a pixel takes of its triangle's records: its albedo's multiplier, and the share of the sky's
// and the bounce's light that reaches it. The sun's share is never here (canopy.slang has it).
struct SwardShade {
  float3 tone;
  float sky;
};

SwardShade sward_shade_none() {
  SwardShade none;
  none.tone = float3(1.0, 1.0, 1.0);
  none.sky = 1.0;
  return none;
}

float sward_shade_byte(uint record, uint shift) { return float((record >> shift) & 255u); }

// The albedo's multiplier for a leaf of `chlorophyll` times its material's, `age` of the way to
// senesced.
float3 sward_shade_tone(float chlorophyll, float age) {
  const float green =
      1.0 / (k_sward_green_over_nir + (1.0 - k_sward_green_over_nir) * chlorophyll);
  const float3 live = float3(1.0, green, 1.0);
  return live + (k_sward_senesced_tone - live) * age;
}

// How much of the occlusion is drawn `distance_m` from the eye: 1 up to the fade's start, 0 from
// its end. `fade`: the start in decimetres in the low half, the end in the high one
// (gfx::pack_sward_shade_fade).
float sward_shade_weight(uint fade, float distance_m) {
  const float from = float(fade & 0xffffu) * 0.1;
  const float to = float(fade >> 16) * 0.1;
  if (distance_m <= from) return 1.0;
  if (distance_m >= to) return 0.0;
  return (to - distance_m) / (to - from);
}

// The shade at barycentrics `b` of a triangle of the three records, `distance_m` from the eye.
// Exactly none where all three are neutral, so such a pixel keeps its bytes.
SwardShade sward_shade_at(uint r0, uint r1, uint r2, float3 b, uint fade, float distance_m) {
  SwardShade shade = sward_shade_none();
  if (r0 == k_sward_shade_neutral && r1 == k_sward_shade_neutral && r2 == k_sward_shade_neutral)
    return shade;
  const float open = (b.x * sward_shade_byte(r0, 0u) + b.y * sward_shade_byte(r1, 0u) +
                      b.z * sward_shade_byte(r2, 0u)) * (1.0 / 255.0);
  const float chlorophyll = (b.x * sward_shade_byte(r0, 16u) + b.y * sward_shade_byte(r1, 16u) +
                             b.z * sward_shade_byte(r2, 16u)) * (1.0 / 128.0);
  const float age = (b.x * sward_shade_byte(r0, 24u) + b.y * sward_shade_byte(r1, 24u) +
                     b.z * sward_shade_byte(r2, 24u)) * (1.0 / 255.0);
  shade.tone = sward_shade_tone(saturate(chlorophyll * 0.5) * 2.0, saturate(age));
  shade.sky = 1.0 - sward_shade_weight(fade, distance_m) * (1.0 - saturate(open));
  return shade;
}
