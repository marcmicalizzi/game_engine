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
// gfx::k_sward_leaf_nir: a grass leaf's near-infrared reflectance, where the reciprocal law leaves
// a leaf with no chlorophyll (sward_shade.h has the sources of these constants).
static const float k_sward_leaf_nir = 0.35;
// gfx::k_sward_dead_leaf: a senesced leaf's albedo, linear.
static const float3 k_sward_dead_leaf = float3(0.249186603, 0.210251196, 0.132380383);
// gfx::k_sward_shade_whole_share: the share of the fade's end the occlusion is whole up to.
static const float k_sward_shade_whole_share = 0.5;
// gfx::k_sward_dead_transmit: what a senesced leaf transmits for what it reflects, over what a live
// one does (G312).
static const float k_sward_dead_transmit = 0.851612903;

// What a pixel takes of its triangle's records: the leaf's chlorophyll over its material's and how
// far it has senesced (`sward_shade_albedo` takes both), and the share of the sky's and the
// bounce's light that reaches it. The sun's share is never here (canopy.slang has it).
struct SwardShade {
  float chlorophyll;
  float age;
  float sky;
};

SwardShade sward_shade_none() {
  SwardShade none;
  none.chlorophyll = 1.0;
  none.age = 0.0;
  none.sky = 1.0;
  return none;
}

float sward_shade_byte(uint record, uint shift) { return float((record >> shift) & 255u); }

// The albedo of a leaf whose material's is `albedo`, with `chlorophyll` times that material's and
// `age` of the way to senesced. The law starts from the pixel's own green, so it holds for any
// leaf's material; a green at or over the near-infrared's has no chlorophyll to move. Exactly
// `albedo` where the record says nothing.
float3 sward_shade_albedo(float3 albedo, float chlorophyll, float age) {
  if (chlorophyll == 1.0 && age == 0.0) return albedo;
  const float ratio = saturate(albedo.y / k_sward_leaf_nir);
  const float green = albedo.y / max(ratio + (1.0 - ratio) * chlorophyll, 1e-4);
  const float3 live = float3(albedo.x, green, albedo.z);
  return live + (k_sward_dead_leaf - live) * age;
}

// What a leaf of `age` transmits for what it reflects, over a live leaf's (G312): the material's
// transmitted share is multiplied by it. Exactly 1 for a live leaf.
float sward_shade_transmit(float age) { return 1.0 - (1.0 - k_sward_dead_transmit) * age; }

// The same for a surface that stands for many leaves, `age` of their area dead, whose `albedo`
// (after `sward_shade_albedo`) is their mean: the dead leaves reflect more than the live ones, so
// of what the surface reflects they hold more than their share of the area, by channel.
float3 sward_shade_transmit_mean(float3 albedo, float age) {
  const float3 dead = min(k_sward_dead_leaf * age / max(albedo, float3(1e-6)), float3(1.0));
  return float3(1.0) - (1.0 - k_sward_dead_transmit) * dead;
}

// The fade's end in metres from the resolve's constant (gfx::pack_sward_shade_fade: centimetres),
// for an instance that carries no hand-off band of its own.
float sward_shade_fade_end(uint fade) { return float(fade) * 0.01; }

// How much of the occlusion is drawn `distance_m` from the eye: 1 up to half of `end_m`, 0 from it.
float sward_shade_weight(float end_m, float distance_m) {
  const float whole = end_m * k_sward_shade_whole_share;
  if (distance_m >= end_m) return 0.0;
  if (distance_m <= whole) return 1.0;
  return (end_m - distance_m) / (end_m - whole);
}

// The shade at barycentrics `b` of a triangle of the three records, the occlusion drawn by `weight`
// (`sward_shade_weight`). Exactly none where all three are neutral, so such a pixel keeps its
// bytes.
SwardShade sward_shade_at(uint r0, uint r1, uint r2, float3 b, float weight) {
  SwardShade shade = sward_shade_none();
  if (r0 == k_sward_shade_neutral && r1 == k_sward_shade_neutral && r2 == k_sward_shade_neutral)
    return shade;
  const float open = (b.x * sward_shade_byte(r0, 0u) + b.y * sward_shade_byte(r1, 0u) +
                      b.z * sward_shade_byte(r2, 0u)) * (1.0 / 255.0);
  const float chlorophyll = (b.x * sward_shade_byte(r0, 16u) + b.y * sward_shade_byte(r1, 16u) +
                             b.z * sward_shade_byte(r2, 16u)) * (1.0 / 128.0);
  const float age = (b.x * sward_shade_byte(r0, 24u) + b.y * sward_shade_byte(r1, 24u) +
                     b.z * sward_shade_byte(r2, 24u)) * (1.0 / 255.0);
  shade.chlorophyll = saturate(chlorophyll * 0.5) * 2.0;
  shade.age = saturate(age);
  shade.sky = 1.0 - weight * (1.0 - saturate(open));
  return shade;
}
