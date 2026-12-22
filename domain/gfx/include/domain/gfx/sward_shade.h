// A sward vertex's own shade on the CPU (G245; docs/experiments/grass-kinds.md, "The vertex's own
// shade"): shaders/sward_shade.slang operation for operation in f32, the record's word, and the
// value of the resolve's constant. The double-precision mirror the two are held to is
// tests/sward_shade_reference.h.
#pragma once

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/cluster_cull.h>

namespace engine::gfx {

// The resolve's specialization constant (visibility_resolve.slang, `k_sward_shade_fade`): 0, the
// module's default, compiles no read of the records; else where the occlusion's fade ends for an
// instance with no hand-off band of its own (`pack_sward_shade_fade`), which is never 0. A constant
// of its own because the diagnose word has no bit left.
inline constexpr u32 k_spec_sward_shade = 245u;

// The record of a vertex that declares nothing: `geometry::ClusterFileSwardVertex{}` as a
// little-endian word (all the sky, a middle thickness and hue, live). Held to it by
// `renderer: a sward vertex's neutral word is the container's default record`.
inline constexpr u32 k_sward_shade_neutral = 0x008080ffu;

// **The hue** is the leaf's chlorophyll over its material's, byte / 128. The reciprocal of a leaf's
// reflectance less its near-infrared's is linear in its chlorophyll from 525 to 555 nm, r2 above
// 0.94 over four species (Gitelson, Gritz and Merzlyak 2003; the abstract read), so with the
// pixel's own green g and a grass leaf's near-infrared n, 0.35 (CLM 5.0's technical note, table
// 2.3.1), the green goes to g / (g / n + (1 - g / n) c).
inline constexpr f32 k_sward_leaf_nir = 0.35f;

// **The age** goes to a senesced leaf's albedo, a colour and not a multiplier, so it is the same
// dead leaf whatever the live one's material is: visible reflectance 0.31 against a live leaf's
// 0.11 (CLM 5.0's technical note, table 2.3.1, grasses' stem and leaf, which it derives from Asner
// and others 1998; reading its grass stem as a senesced leaf is this engine's, not the note's), so
// 2.82 times a live blade's mean (`flora::k_sward_leaf_albedo`), in the proportions of the sward's
// standing dead canopy (0.16, 0.135, 0.085; grass-sward.md, "The canopy's colour").
inline constexpr Vec3 k_sward_dead_leaf{0.249186603f, 0.210251196f, 0.132380383f};

// **What a dead leaf transmits** (G312) is less of what it reflects than a live one's: 0.12 of 0.31
// against 0.05 of 0.11 in the visible (the same table, the same reading of its stem), 0.39 and
// 0.45. A blade's material states its own share, 0.8 (`geometry::k_grass_blade_transmission`), so
// what is taken from the table is the ratio of the two, (0.12 / 0.31) / (0.05 / 0.11), and a dead
// leaf's share is that many times its material's. SOURCE-OWED: the table's own origin, Asner and
// others 1998, has not been read for a dead leaf's transmittance.
inline constexpr f32 k_sward_dead_transmit = 0.851612903f;

// The share of the fade's end the occlusion is whole up to (chosen; the page says why).
inline constexpr f32 k_sward_shade_whole_share = 0.5f;

// The fade's end in the constant's word, centimetres as the hand-off band's are. Never 0, so a
// session whose blades hand over at the eye still reads the tones.
inline constexpr u32 pack_sward_shade_fade(f32 end_m) noexcept {
  const f32 cm = end_m * 100.0f + 0.5f;
  return !(cm >= 1.0f) ? 1u : cm >= 65535.0f ? 65535u : static_cast<u32>(cm);
}

struct SwardShade {
  f32 chlorophyll = 1.0f;
  f32 age = 0.0f;
  f32 sky = 1.0f;
};

// shaders/sward_shade.slang, function by function.
inline f32 sward_shade_byte(u32 record, u32 shift) noexcept {
  return static_cast<f32>((record >> shift) & 255u);
}
inline f32 sward_shade_saturate(f32 x) noexcept {
  return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x;
}
inline Vec3 sward_shade_albedo(Vec3 albedo, f32 chlorophyll, f32 age) noexcept {
  const bool neutral = chlorophyll == 1.0f && age == 0.0f;
  if (neutral) return albedo;
  const f32 ratio = sward_shade_saturate(albedo.y / k_sward_leaf_nir);
  const f32 mixed = ratio + (1.0f - ratio) * chlorophyll;
  const f32 green = albedo.y / (mixed > 1e-4f ? mixed : 1e-4f);
  const Vec3 live{albedo.x, green, albedo.z};
  return Vec3{live.x + (k_sward_dead_leaf.x - live.x) * age,
              live.y + (k_sward_dead_leaf.y - live.y) * age,
              live.z + (k_sward_dead_leaf.z - live.z) * age};
}
inline f32 sward_shade_transmit(f32 age) noexcept {
  return 1.0f - (1.0f - k_sward_dead_transmit) * age;
}
inline Vec3 sward_shade_transmit_mean(Vec3 albedo, f32 age) noexcept {
  const auto of = [age](f32 dead, f32 mean) {
    const f32 held = dead * age / (mean > 1e-6f ? mean : 1e-6f);
    return 1.0f - (1.0f - k_sward_dead_transmit) * (held < 1.0f ? held : 1.0f);
  };
  return Vec3{of(k_sward_dead_leaf.x, albedo.x), of(k_sward_dead_leaf.y, albedo.y),
              of(k_sward_dead_leaf.z, albedo.z)};
}
inline f32 sward_shade_fade_end(u32 fade) noexcept { return static_cast<f32>(fade) * 0.01f; }
// visibility_resolve.slang's choice in `sward_vertex_shade`: where the occlusion's fade ends for an
// instance, the start of the hand-off band it carries, or the constant's for one with no role.
inline f32 sward_shade_end_m(const InstanceDesc& instance, u32 fade) noexcept {
  return (instance.flags & k_instance_handoff_mask) != 0u ? handoff_from_m(instance.band)
                                                          : sward_shade_fade_end(fade);
}
inline f32 sward_shade_weight(f32 end_m, f32 distance_m) noexcept {
  const f32 whole = end_m * k_sward_shade_whole_share;
  if (distance_m >= end_m) return 0.0f;
  if (distance_m <= whole) return 1.0f;
  return (end_m - distance_m) / (end_m - whole);
}
inline SwardShade sward_shade_at(u32 r0, u32 r1, u32 r2, Vec3 b, f32 weight) noexcept {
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
  shade.chlorophyll = sward_shade_saturate(chlorophyll * 0.5f) * 2.0f;
  shade.age = sward_shade_saturate(age);
  shade.sky = 1.0f - weight * (1.0f - sward_shade_saturate(open));
  return shade;
}

}  // namespace engine::gfx
