// A sward's card shaded as the blades it stands for, on the CPU (G305; docs/experiments/
// grass-sward.md, "The card's law (G305)"): the geometry of shaders/sward_card.slang operation for
// operation in f32, and the resolve's constant. The BSDF it is the mean of is brdf.slang's, whose
// mirror is tests/brdf_reference.h; the double-precision mean the two are held to is
// tests/sward_card_reference.h.
#pragma once

#include <core/base/types.h>
#include <core/math/math.h>

#include <algorithm>
#include <cmath>

namespace engine::gfx {

// The resolve's specialization constant (visibility_resolve.slang, `k_sward_card_law`): 0, the
// module's default, compiles none of the law; else a sward's card takes it. Of its own, whatever
// `k_spec_sward_shade` says.
inline constexpr u32 k_spec_sward_card_law = 305u;

// The leaves' normals' part along the patch's up axis and across it: k(90 degrees) of the canopy
// law at `k_canopy_chi`, chi / (chi + 1.774 (chi + 1.182)^-0.733), and the rest of a unit vector.
inline constexpr f32 k_sward_card_up = 0.292093904f;
inline constexpr f32 k_sward_card_across = 0.956389644f;
inline constexpr f32 k_sward_card_pi = 3.14159265f;

struct SwardCard {
  f32 leaf_up = k_sward_card_up;
  f32 leaf_across = k_sward_card_across;
  Vec3 up;
  Vec3 toward;
  f32 view_up = 0.0f;
  f32 view_across = 0.0f;
  f32 turn = 0.0f;
  f32 reach = 0.0f;
  f32 area = 0.0f;
  Vec3 normal;
  f32 facing = 0.0f;
  f32 n_dot_v = 0.0f;
};

// shaders/sward_card.slang, function by function. `leaf_up`, `leaf_across`: the kind's own pair
// where its material declares how its leaves lean (G316; canopy.h, `k_canopy_lean`).
inline SwardCard sward_card_of(Vec3 up, Vec3 view, f32 leaf_up = k_sward_card_up,
                               f32 leaf_across = k_sward_card_across) noexcept {
  SwardCard card;
  card.leaf_up = leaf_up;
  card.leaf_across = leaf_across;
  card.up = up;
  card.view_up = dot(up, view);
  const Vec3 level = view - up * card.view_up;
  card.view_across = std::sqrt(dot(level, level));
  card.toward = card.view_across > 1e-4f
                    ? level / card.view_across
                    : normalize(cross(up, std::fabs(up.x) < 0.9f ? Vec3{1.0f, 0.0f, 0.0f}
                                                                 : Vec3{0.0f, 0.0f, 1.0f}));
  const f32 along = leaf_up * std::fabs(card.view_up);
  const f32 across = leaf_across * card.view_across;
  f32 root = 0.0f;
  card.turn = k_sward_card_pi;
  card.reach = along;
  if (along < across) {
    card.turn = std::acos(-along / across);
    card.reach = across;
    root = std::sqrt(across * across - along * along);
  }
  card.area = 4.0f * (along * card.turn + root) - 2.0f * k_sward_card_pi * along;
  const Vec3 mean = level * (k_sward_card_pi * leaf_across * leaf_across / card.area) +
                    up * (2.0f * k_sward_card_pi * leaf_up * leaf_up * card.view_up / card.area);
  card.facing = std::sqrt(dot(mean, mean));
  card.normal = mean / card.facing;
  card.n_dot_v = dot(mean, view);
  return card;
}

struct SwardCardCosines {
  f32 reflected = 0.0f;
  f32 through = 0.0f;
};
inline SwardCardCosines sward_card_cosines(const SwardCard& card, Vec3 light_dir) noexcept {
  const f32 light_up = dot(card.up, light_dir);
  const Vec3 level = light_dir - card.up * light_up;
  const f32 light_across = std::sqrt(dot(level, level));
  const f32 both = card.view_across * light_across;
  f32 c = both > 1e-8f
              ? std::clamp(dot(level, card.toward) * card.view_across / both, -1.0f, 1.0f)
              : 1.0f;
  const bool far_side = card.view_up * light_up < 0.0f;
  if (far_side) c = -c;
  const f32 along = card.leaf_up * std::fabs(light_up);
  const f32 across = card.leaf_across * light_across;
  f32 turn = k_sward_card_pi;
  f32 reach = along;
  if (along < across) {
    turn = std::acos(-along / across);
    reach = across;
  }
  const f32 azimuth = std::acos(c);
  const f32 low = std::fabs(card.turn - turn);
  const f32 high = k_sward_card_pi - std::fabs(card.turn + turn - k_sward_card_pi);
  const f32 first = std::min(azimuth, low);
  const f32 middle = std::max(low, std::min(azimuth, high));
  const f32 last = std::max(azimuth, high);
  const f32 level_product = card.leaf_across * card.leaf_across * both;
  const f32 t1 = 2.0f * card.leaf_up * std::fabs(card.view_up) * along + level_product * c;
  const f32 t2 = std::sin(middle) * (2.0f * card.reach * reach +
                                     level_product * std::cos(first) * std::cos(last));
  const f32 near_face = std::max(((k_sward_card_pi - middle) * t1 + t2) / card.area, 0.0f);
  const f32 far_face = std::max((t2 - middle * t1) / card.area, 0.0f);
  return far_side ? SwardCardCosines{far_face, near_face} : SwardCardCosines{near_face, far_face};
}

inline Vec3 sward_card_ambient(f32 facing, Vec3 along, Vec3 against) noexcept {
  return (along * (1.0f + facing) + against * (1.0f - facing)) * 0.5f;
}

}  // namespace engine::gfx
