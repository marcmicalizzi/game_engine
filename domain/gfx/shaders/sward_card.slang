// **A sward's card shaded as the blades it stands for** (G305, G247;
// docs/experiments/grass-sward.md, "The card's law (G305)"). No bindings and no entry points, like
// canopy.slang: the resolve includes it, and `domain/gfx/include/domain/gfx/sward_card.h` is the
// same geometry on the CPU, operation for operation, held against the double-precision mirror
// `domain/gfx/tests/sward_card_reference.h`.
//
// A card is one plane, and the blades baked onto it are turned every way. So a pixel of it takes
// the mean of brdf.slang's own BSDF over the leaves it stands for, each two-sided, seen on the face
// toward the eye and weighted by its area toward the eye: leaves of one inclination and every
// azimuth about the patch's up axis. The diffuse means are closed forms worked on that page (its
// "The means, worked here") and checked by summing leaves; Verhoef 1984, believed to hold them, was
// not opened. The specular lobe's is taken at six azimuths. Every leaf the eye sees is taken as
// lit: blade shading blade is the shadow term's. Nothing here reads the card's plane or its baked
// normal, so a patch's tone does not move as it turns about its up axis.

#pragma once

#include "brdf.slang"

// gfx::k_sward_card_up, k_sward_card_across: the leaves' normals' part along the up axis and across
// it. The first is the canopy law's own projection straight up, k(90 degrees) at `k_canopy_chi`
// (canopy.slang), so the two laws stand for one canopy: leaves inclined 73 degrees, the one
// inclination with the whole spread's projection straight up and not its mean, which is 70. A kind
// that declares how its leaves lean has its own pair (G316): `k_canopy_lean`'s row, whose row 0 is
// this one, handed to `sward_card_of` by the resolve.

// What the eye sees of the leaves, once a pixel.
struct SwardCard {
  float leaf_up;      // the leaves' normals' part along `up`, and across it
  float leaf_across;
  float3 up;          // unit, the patch's own
  float3 toward;      // unit, across `up`, the eye's side
  float view_up;      // the view's part along `up`, and across it
  float view_across;
  float turn;         // the azimuth from the eye's where a leaf turns its other face
  float reach;        // the larger of the two parts of the leaves' projection toward the eye
  float area;         // the integral of |n.v| over the azimuth: 2 pi times the leaves' projection G
  float3 normal;      // unit: the direction of the mean of the normals the eye sees
  float facing;       // that mean's length
  float n_dot_v;      // the mean of n.v over what the eye sees
};

SwardCard sward_card_of(float3 up, float3 view, float leaf_up, float leaf_across) {
  SwardCard card;
  card.leaf_up = leaf_up;
  card.leaf_across = leaf_across;
  card.up = up;
  card.view_up = dot(up, view);
  const float3 level = view - up * card.view_up;
  card.view_across = sqrt(dot(level, level));
  // Straight along the axis no azimuth is the eye's: any one will do, taken from the axis alone.
  card.toward = card.view_across > 1e-4
                    ? level / card.view_across
                    : normalize(cross(up, abs(up.x) < 0.9 ? float3(1.0, 0.0, 0.0)
                                                          : float3(0.0, 0.0, 1.0)));
  const float along = leaf_up * abs(card.view_up);
  const float across = leaf_across * card.view_across;
  float root = 0.0;
  card.turn = k_brdf_pi;
  card.reach = along;
  if (along < across) {  // some leaves show the eye their other face
    card.turn = acos(-along / across);
    card.reach = across;
    root = sqrt(across * across - along * along);
  }
  card.area = 4.0 * (along * card.turn + root) - 2.0 * k_brdf_pi * along;
  const float3 mean = (k_brdf_pi * leaf_across * leaf_across / card.area) * level +
                      (2.0 * k_brdf_pi * leaf_up * leaf_up * card.view_up / card.area) * up;
  card.facing = sqrt(dot(mean, mean));
  card.normal = mean / card.facing;
  card.n_dot_v = dot(mean, view);
  return card;
}

// The means of the lit cosine over what the eye sees: `reflected`, of the leaves lit on the face
// the eye sees, and `through`, of those lit on the other. (n.v)(n.l) integrated over the azimuth,
// its positive part and its negative one; the three azimuths are the light's own and the two where
// a leaf turns a face to one of the two and not the other, in order. For upright leaves they are
// Lambert's phase law, (pi/4) |l_h| phi(d) and phi(pi - d).
void sward_card_cosines(SwardCard card, float3 light_dir, out float reflected, out float through) {
  const float light_up = dot(card.up, light_dir);
  const float3 level = light_dir - card.up * light_up;
  const float light_across = sqrt(dot(level, level));
  const float both = card.view_across * light_across;
  float c = both > 1e-8 ? clamp(dot(level, card.toward) * card.view_across / both, -1.0, 1.0) : 1.0;
  // On the axis' two sides the light is taken from the other: the leaves' faces change places.
  const bool far_side = card.view_up * light_up < 0.0;
  if (far_side) c = -c;
  const float along = card.leaf_up * abs(light_up);
  const float across = card.leaf_across * light_across;
  float turn = k_brdf_pi;
  float reach = along;
  if (along < across) {
    turn = acos(-along / across);
    reach = across;
  }
  const float azimuth = acos(c);
  const float low = abs(card.turn - turn);
  const float high = k_brdf_pi - abs(card.turn + turn - k_brdf_pi);
  const float first = min(azimuth, low);
  const float middle = max(low, min(azimuth, high));
  const float last = max(azimuth, high);
  const float level_product = card.leaf_across * card.leaf_across * both;
  const float t1 = 2.0 * card.leaf_up * abs(card.view_up) * along + level_product * c;
  const float t2 = sin(middle) *
                   (2.0 * card.reach * reach + level_product * cos(first) * cos(last));
  const float near_face = max(((k_brdf_pi - middle) * t1 + t2) / card.area, 0.0);
  const float far_face = max((t2 - middle * t1) / card.area, 0.0);
  reflected = far_side ? far_face : near_face;
  through = far_side ? near_face : far_face;
}

// The mean of the GGX lobe's D V times the cosine, the Fresnel apart (it reads the light and the
// eye alone): six leaves a sixth of a turn apart from the eye's azimuth, which turn with the eye
// and never with the patch. `h` is the half vector.
float sward_card_lobe(SwardCard card, float3 view, float3 light_dir, float3 h, float alpha) {
  const float2 turns[6] = {float2(1.0, 0.0),           float2(0.5, 0.866025404),
                           float2(-0.5, 0.866025404),  float2(-1.0, 0.0),
                           float2(-0.5, -0.866025404), float2(0.5, -0.866025404)};
  const float3 aside = cross(card.up, card.toward);
  float sum = 0.0;
  float weight = 0.0;
  [unroll] for (uint i = 0; i < 6; ++i) {
    float3 n = card.up * card.leaf_up +
               (card.toward * turns[i].x + aside * turns[i].y) * card.leaf_across;
    float n_dot_v = dot(n, view);
    if (n_dot_v < 0.0) {
      n = -n;
      n_dot_v = -n_dot_v;
    }
    weight += n_dot_v;
    const float n_dot_l = dot(n, light_dir);
    if (n_dot_l > 0.0) {
      sum += n_dot_v * n_dot_l * brdf_d_ggx(clamp(dot(n, h), 0.0, 1.0), alpha) *
             brdf_v_smith(max(n_dot_v, k_min_n_dot_v), n_dot_l, alpha);
    }
  }
  return sum / max(weight, 1e-6);
}

// Radiance leaving the card towards the eye for one light: `brdf_direct`'s mean over the leaves,
// and their diffuse transmission by `share` (`brdf_foliage_share`; zero for a material that
// declares no foliage optics). The diffuse Fresnel reads the light and the eye alone, so it comes
// out of the mean as it is. The material's `spread`, a guess at the same normals, is not read.
float3 sward_card_direct(SwardCard card, BrdfSurface s, float3 light_dir, float3 radiance,
                         float3 share) {
  float reflected;
  float through;
  sward_card_cosines(card, light_dir, reflected, through);
  const float3 half_sum = light_dir + s.view;
  const float3 h = dot(half_sum, half_sum) > 1e-12 ? normalize(half_sum) : s.normal;
  const float v_dot_h = clamp(dot(s.view, h), 0.0, 1.0);
  const float3 f = brdf_fresnel(s, v_dot_h);
  const float lobe = sward_card_lobe(card, s.view, light_dir, h, brdf_alpha(s.roughness));
  const float over_pi = (1.0 - s.metallic) / k_brdf_pi;
  const float3 front = (float3(1.0) - brdf_diffuse_fresnel(s, f, v_dot_h)) *
                       (s.albedo * s.diffuse_keep) * (over_pi * reflected);
  const float3 back = (float3(1.0) - brdf_diffuse_f0(s)) * s.albedo * share * (over_pi * through);
  return (front + back + f * lobe) * radiance;
}

// The hemisphere's ambient over the faces the eye sees, from its value along `card.normal` and
// against it: exact for an ambient linear in the normal (the stand-in, the sky's first two orders).
// `facing` is the card's, or less it for the faces the eye does not see.
float3 sward_card_ambient(float facing, float3 along, float3 against) {
  return 0.5 * ((1.0 + facing) * along + (1.0 - facing) * against);
}
