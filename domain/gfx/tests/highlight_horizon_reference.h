#pragma once

// A highlight across the world's horizon, on the CPU in double (roadmap R539, stage 1a;
// docs/experiments/highlight-horizon.md): what the engine's specular lobe returns from an
// environment that is one radiance above the world's horizon and another below it, summed, and the
// closed forms that could stand for that sum in the resolve. The overlap widened by two ramps
// (`horizon_two_ramps`) is the one stage 1b builds there, behind its setting and off by default,
// chosen from the tables highlight_horizon_tests.cpp prints (2026-12-27). The shader's form of it,
// shaders/highlight_horizon.slang, is another arrangement: these lines do not hold in 32 bits.
//
// The frame is highlight_occlusion_reference.h's: the normal N is +z and the view V leans towards
// +x, so with v = n.v and s = sqrt(1 - v^2) the view is (s, 0, v) and its mirror R is (-s, 0, v).
// The world's up U leans away from the normal by a tilt, towards an azimuth measured from the
// view's side: 0 leans up towards the eye, 180 degrees away from it.

#include "brdf_reference.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace engine::horizon_reference {

using brdf_ref::Dvec3;

inline constexpr u32 k_heights = 256;  // of the half vector, over
inline constexpr u32 k_turns = 128;    // a full turn of its azimuth

// The world's up in the normal's frame, angles in degrees. Facing up and facing down are exact, so
// a level surface's horizon is its own to the bit.
inline Dvec3 up_at(double tilt, double azimuth) {
  if (tilt <= 0.0) return {0.0, 0.0, 1.0};
  if (tilt >= 180.0) return {0.0, 0.0, -1.0};
  const double t = tilt * (brdf_ref::k_pi / 180.0);
  const double a = azimuth * (brdf_ref::k_pi / 180.0);
  return {std::sin(t) * std::cos(a), std::sin(t) * std::sin(a), std::cos(t)};
}

// ---- the lobe, summed --------------------------------------------------------------------------

// A sum over the lobe in Schlick's two parts. The Fresnel is a straight line in F0, so a surface's
// is F0 times the sum at F0 1 and 1 - F0 times the sum at F0 0. Written the resolve's way, F0 times
// a scale plus a bias: the scale is the lobe weighed by 1 - (1 - v.h)^5 and the bias by
// (1 - v.h)^5, which is `grazing` itself.
struct Parts {
  double white = 0.0;
  double grazing = 0.0;
  double at(double f0) const { return f0 * white + (1.0 - f0) * grazing; }
  double scale() const { return white - grazing; }
  double bias() const { return grazing; }
};

// The two reflectances a pass sums the lobe at, for `Parts::white` and `Parts::grazing`. Any but 1
// and 0 is a check on the line between those two, and then only the two fields mean anything.
struct Ends {
  double white = 1.0;
  double grazing = 0.0;
};

struct LobeSums {
  Parts whole;               // over the surface: the directional albedo
  std::vector<Parts> above;  // of that, over each up's horizon
  // What each `above` may be out by at the horizons, where the integrand has a step: a row of the
  // grid crosses a horizon between two samples, and the half step nearer the wrong one is counted
  // on the wrong side.
  std::vector<Parts> edge;
};

// The sum, for every up of `ups` at once. The half vectors are energy_fit.h's `integrate_albedo`'s,
// with the whole turn in place of half: a height z = w^2 for w at the middles of `heights` even
// steps, GGX's slope alpha sqrt(1 - z^2) / z for it, and the measure 4 w^3. D n.h is the density
// they are drawn from and so is in no weight; what is left is 4 F V n.l v.h / n.h, with F and V the
// mirror's own. The weight grows as the half vector leans away and the measure holds it down.
//
// A row is one azimuth, walked from the mirror (w = 1) outwards. With t the slope along it, n.l has
// the sign of v + 2 s cos(turn) t - v t^2, which is v at the mirror and falls through zero once: a
// row ends where its light goes under the surface, and everything before that is over it, v.h with
// it. U.L times 1 + t^2 is a quadratic in t too, so a row crosses a world horizon at most twice.
inline LobeSums sum_lobe(double roughness, double n_dot_v, const std::vector<Dvec3>& ups,
                         u32 heights = k_heights, u32 turns = k_turns, const Ends& ends = {}) {
  const double alpha = brdf_ref::alpha_of(roughness);
  const Dvec3 white_f0 = brdf_ref::splat(ends.white);
  const Dvec3 grazing_f0 = brdf_ref::splat(ends.grazing);
  const double across = std::sqrt(std::max(1.0 - n_dot_v * n_dot_v, 0.0));
  const double cell = 1.0 / (static_cast<double>(heights) * static_cast<double>(turns));
  LobeSums sums;
  sums.above.resize(ups.size());
  sums.edge.resize(ups.size());
  std::vector<u8> over(ups.size());
  const Dvec3* const up = ups.data();
  Parts* const above = sums.above.data();
  Parts* const edge = sums.edge.data();
  u8* const side = over.data();
  const std::size_t count = ups.size();
  // What a sample is worth, by the mirror's own visibility and Fresnel.
  const auto worth = [&](double w, double n_dot_h, double v_dot_h, double n_dot_l) {
    const double weight = 4.0 * w * w * w * cell * 4.0 *
                          brdf_ref::v_smith(n_dot_v, n_dot_l, alpha) * n_dot_l * v_dot_h / n_dot_h;
    return Parts{weight * brdf_ref::f_schlick(white_f0, v_dot_h).x,
                 weight * brdf_ref::f_schlick(grazing_f0, v_dot_h).x};
  };
  const Parts mirror = worth(1.0, 1.0, n_dot_v, n_dot_v);
  for (u32 j = 0; j < turns; ++j) {
    const double turn =
        2.0 * brdf_ref::k_pi * (static_cast<double>(j) + 0.5) / static_cast<double>(turns);
    const double cos_turn = std::cos(turn);
    const double sin_turn = std::sin(turn);
    // The row starts on the side the mirror itself is on.
    for (std::size_t k = 0; k < count; ++k)
      side[k] = static_cast<u8>(n_dot_v * up[k].z - across * up[k].x >= 0.0);
    Parts before = mirror;
    for (u32 i = 0; i < heights; ++i) {
      const double w = 1.0 - (static_cast<double>(i) + 0.5) / static_cast<double>(heights);
      const double z = w * w;
      const double lean = alpha * std::sqrt(1.0 - z * z);
      const double span = std::sqrt(lean * lean + z * z);
      const double n_dot_h = z / span;
      const double h_across = lean / span;
      const double v_dot_h = across * h_across * cos_turn + n_dot_v * n_dot_h;
      const double n_dot_l = 2.0 * v_dot_h * n_dot_h - n_dot_v;
      if (v_dot_h <= 0.0 || n_dot_l <= 0.0) break;
      const Dvec3 light{2.0 * v_dot_h * h_across * cos_turn - across,
                        2.0 * v_dot_h * h_across * sin_turn, n_dot_l};
      const Parts now = worth(w, n_dot_h, v_dot_h, n_dot_l);
      sums.whole.white += now.white;
      sums.whole.grazing += now.grazing;
      const Parts step{0.5 * std::max(now.white, before.white),
                       0.5 * std::max(now.grazing, before.grazing)};
      for (std::size_t k = 0; k < count; ++k) {
        const bool here = up[k].x * light.x + up[k].y * light.y + up[k].z * light.z >= 0.0;
        if (here) {
          above[k].white += now.white;
          above[k].grazing += now.grazing;
        }
        if (here != (side[k] != 0)) {
          edge[k].white += step.white;
          edge[k].grazing += step.grazing;
          side[k] = static_cast<u8>(here);
        }
      }
      before = now;
    }
    // The surface's own horizon ends the row between two samples as well.
    for (std::size_t k = 0; k < count; ++k) {
      edge[k].white += 0.5 * before.white;
      edge[k].grazing += 0.5 * before.grazing;
    }
  }
  return sums;
}

// What the surface returns of a radiance `sky` above the world's horizon and `ground` below it, and
// the share of what it reflects that came from above. Nothing comes from under its own tangent
// plane, whichever side of the world's horizon that is.
struct HorizonLight {
  double total = 0.0;
  double sky_share = 0.0;
};
inline HorizonLight horizon_light(double roughness, double n_dot_v, double tilt, double azimuth,
                                  double f0, double sky, double ground, u32 heights = k_heights,
                                  u32 turns = k_turns) {
  const LobeSums sums = sum_lobe(roughness, n_dot_v, {up_at(tilt, azimuth)}, heights, turns);
  const double whole = sums.whole.at(f0);
  const double above = sums.above[0].at(f0);
  return {sky * above + ground * (whole - above), above / whole};
}

// ---- the closed forms --------------------------------------------------------------------------
//
// All take the lobe's alpha and three cosines: v = n.v, a = N.U and y = R.U. A shader has all four.
//
// **The lobe near its mirror.** Lean the half vector from the normal by small slopes, dx in the
// view's plane and dy across it. The light it sends is L = 2 (V.H) H - V, whose change to first
// order is 2 dx along X = (v, 0, s), the direction at a right angle to R in the view's plane, and
// 2 v dy along Y = (0, 1, 0). So
//     U.L = y + 2 (U.X dx + v U.Y dy).
// Taken as a lobe, that is a cosine lobe about R stretched by 2 alpha along X and 2 alpha v along
// Y: GGX's slopes are a cosine lobe's, stretched by alpha, and the map above scales them.

// S. The world's horizon is a straight line in the slopes, y / (2 g') from the middle, with
//     g'^2 = (U.X)^2 + v^2 (U.Y)^2 = a^2 + v^2 - 2 a v y.
// (N = s X + v R, so a = s U.X + v y; put (U.X)^2 + (U.Y)^2 + y^2 = 1 beside it.) The share of
// GGX's slopes on one side of a line at distance t is 1/2 (1 + t / sqrt(t^2 + alpha^2)), whichever
// way the line runs. Exact for the stretched cosine lobe with no surface under it, and as alpha
// goes to 0; a half where the mirror meets the horizon.
inline double horizon_split(double alpha, double v, double a, double y) {
  const double g2 = 4.0 * std::max(a * a + v * v - 2.0 * a * v * y, 0.0);
  const double p = std::sqrt(y * y + alpha * alpha * g2);
  return p > 0.0 ? 0.5 * (1.0 + y / p) : 0.5;
}

// The share of the same lobe that is over the surface: S with the normal in the place of up.
inline double surface_share(double alpha, double v) { return horizon_split(alpha, v, 1.0, v); }

// S with the surface's own horizon, cheaply. What S counts and the surface cannot send is over the
// world's horizon and under the surface. Of all that lies under the surface, 1 - Sn, that part is
// guessed to be what a cosine lobe about -N has over the world's horizon, (1 - a) / 2; the rest is
// divided by Sn, since the lobe that is left is less than one. Exact for a surface facing up
// (1, nothing under it is sky) and one facing down (0, all of it is), at every alpha, and as alpha
// goes to 0 with the mirror over the surface. Between them it is a guess that can leave 0..1.
//
// **Refused, and kept so that the table says why.** The clamp hides a wrong formula: at roughness
// 0.6, n.v 0.1, a wall and up 120 degrees round from the eye it is 1.37 before the clamp, where the
// lobe summed is 0.750. The part under the surface lies near grazing on the side away from the eye,
// and a lobe about -N has lost that side. So its mean, which looks good, is not to be chosen on.
inline double horizon_split_own(double alpha, double v, double a, double y) {
  const double sn = surface_share(alpha, v);
  return brdf_ref::clamp01((horizon_split(alpha, v, a, y) - (1.0 - sn) * 0.5 * (1.0 - a)) / sn);
}

// The stretched cosine lobe over both horizons, exactly, as a share of what it has over the
// surface. Undo the stretch: the lobe is a plain cosine lobe about Z, and the two horizons are two
// planes through the middle with normals
//     p ~ (2 alpha U.X, 2 alpha v U.Y, y)   the world's,
//     q ~ (2 alpha s,   0,             v)   the surface's.
// What a cosine lobe has over both, and over its own horizon, is the projection of the solid angle
// they enclose, a triangle of great circles: for each side the angle it subtends times the height
// of its plane's normal, summed, over 2 pi (Lambert's rule for a polygon). The sides are on the
// planes z = 0, p and q, whose heights are 1, p.z and q.z, and a side's angle is that between the
// other two planes as seen along it. With D = |det(Z, p, q)| the three angles are
//     atan2(D, p.z q.z - p.q),  atan2(D, p.q p.z - q.z),  atan2(D, p.q q.z - p.z)
// for z = 0, p and q in turn. In the forms' cosines p.q is (y v + 4 alpha^2 (a - v y)) / (|p| |q|)
// and D is 4 alpha^2 s v |U.Y| / (|p| |q|), s |U.Y| being the volume N, R and U span.
//
// Where two of the three planes are one there is no triangle and the angles say nothing, so those
// are answered first: U along N or against it, U along R or against it, and the eye over the
// surface, where the surface cuts nothing off and S is the answer.
inline double horizon_split_overlap(double alpha, double v, double a, double y) {
  constexpr double k_one_plane = 1e-12;
  const double stretch2 = 4.0 * alpha * alpha;
  const double p = std::sqrt(y * y + stretch2 * std::max(a * a + v * v - 2.0 * a * v * y, 0.0));
  const double q = std::sqrt(v * v + stretch2 * std::max(1.0 - v * v, 0.0));
  if (!(p > 0.0) || !(q > 0.0)) return 0.5;
  const double pz = y / p;
  const double qz = v / q;
  const double pq = (y * v + stretch2 * (a - v * y)) / (p * q);
  if (1.0 - pq * pq < k_one_plane) return pq > 0.0 ? 1.0 : 0.0;
  if (1.0 - pz * pz < k_one_plane) return pz > 0.0 ? 1.0 : 0.0;
  if (1.0 - qz * qz < k_one_plane) return horizon_split(alpha, v, a, y);
  const double span2 = 1.0 - v * v - y * y - a * a + 2.0 * a * v * y;
  const double d = stretch2 * v * std::sqrt(std::max(span2, 0.0)) / (p * q);
  const double both = (std::atan2(d, pz * qz - pq) + pz * std::atan2(d, pq * pz - qz) +
                       qz * std::atan2(d, pq * qz - pz)) /
                      (2.0 * brdf_ref::k_pi);
  return brdf_ref::clamp01(both / (0.5 * (1.0 + qz)));
}

// R458's direction: from the mirror to the normal by alpha, unit. Its height over the surface and
// over the world's horizon.
struct Leaned {
  double normal = 0.0;
  double up = 0.0;
};
inline Leaned lean(double alpha, double v, double a, double y) {
  const double keep = 1.0 - alpha;
  const double size = std::sqrt(keep * keep + alpha * alpha + 2.0 * alpha * keep * v);
  return {(keep * v + alpha) / size, (keep * y + alpha * a) / size};
}

// What the resolve weighs the sky by today: the normal's cosine lobe, at every roughness.
inline double horizon_normal(double, double, double a, double) { return 0.5 * (1.0 + a); }

// What it weighs it by under R458: a whole cosine lobe about the leaned direction. Exact at
// roughness 1 for the cosine lobe about the normal; at a small alpha it is far wider than the lobe.
inline double horizon_along(double alpha, double v, double a, double y) {
  return 0.5 * (1.0 + lean(alpha, v, a, y).up);
}

// The rough end, first treatment: from the narrow form to R458's by alpha. Whatever the narrow form
// says, alpha 1 is 1/2 (1 + a). It buys that with R458's too wide lobe at every alpha between: at
// the horizon's edge the blend is out by alpha times what R458's is out by.
inline double blended(double narrow, double alpha, double v, double a, double y) {
  return narrow + (horizon_along(alpha, v, a, y) - narrow) * alpha;
}
inline double horizon_split_blended(double alpha, double v, double a, double y) {
  return blended(horizon_split(alpha, v, a, y), alpha, v, a, y);
}
inline double horizon_split_own_blended(double alpha, double v, double a, double y) {
  return blended(horizon_split_own(alpha, v, a, y), alpha, v, a, y);
}
inline double horizon_split_overlap_blended(double alpha, double v, double a, double y) {
  return blended(horizon_split_overlap(alpha, v, a, y), alpha, v, a, y);
}

// The rough end, second treatment: S about the leaned direction with its half width going from
// 2 alpha to 1, as 2 alpha / (1 + alpha). At alpha 1 the lobe stands about the normal, stretched by
// 1, which is the cosine lobe: the root's inside is a^2 + (1 - a^2) and the form 1/2 (1 + a).
// **All three cosines must be the leaned direction's**: with y alone replaced the lobe would still
// be squeezed by n.v across the plane, and the end would be the cosine lobe's only at n.v 1. It has
// no horizon of the surface's: facing up it is under 1 between the two ends.
inline double horizon_wide(double alpha, double v, double a, double y) {
  const Leaned d = lean(alpha, v, a, y);
  return horizon_split(alpha / (1.0 + alpha), d.normal, a, d.up);
}

// The overlap, widened the same way: the same lobe about D, cut by the surface's plane as well,
// with N.D and D.U in the places of v and y. That gives it the ends `horizon_wide` has and the one
// it lacks. At alpha 1, D is N, so the surface's plane is the lobe's own and cuts nothing off (`qz`
// is 1), and what is left is S about N, 1/2 (1 + a) as above. Facing up, D.U is N.D, the two
// horizons are one plane and the share is 1 at every alpha; facing down they are opposite and it is
// 0. Everywhere else it is no more derived than `horizon_wide` is.
//
// **Neither widened form is exact at the smooth end.** As alpha goes to 0, D goes to R, but no
// faster than the lobe narrows: it leans by about alpha s where the half width is 2 alpha, so the
// horizon's edge stays displaced by a fixed share of the lobe. With the mirror on the horizon
// (y = 0) both go to 1/2 (1 + a / sqrt(5 a^2 + 4 v^2)) and the lobe summed to a half: 0.699 against
// 0.502 at roughness 0.05, n.v 0.5, tilt 30, azimuth 0. Only a horizon many widths away is right.
//
// `overlap_widened_by` takes the alpha that widens apart from the lobe's own: all of it is this
// form, and none of it is the overlap, whose axis is the mirror and whose half width 2 alpha.
inline double overlap_widened_by(double much, double alpha, double v, double a, double y) {
  const Leaned d = lean(much, v, a, y);
  return horizon_split_overlap(alpha / (1.0 + much), d.normal, a, d.up);
}
inline double horizon_wide_overlap(double alpha, double v, double a, double y) {
  return overlap_widened_by(alpha, alpha, v, a, y);
}

// ---- the forms that know the surface's F0 ------------------------------------------------------
//
// Of the forms with a level floor's 1, the overlap widened is the nearest for a metal and the plain
// overlap for a dielectric (the page's table). The candidates below go from the one to the other.

// The F0 of the engine's dielectric (brdf.slang, `brdf_f0`), where the first candidate starts.
inline constexpr double k_dielectric_f0 = 0.04;

// The first candidate. The overlap with its widening scaled by F0: none at 0.04 and under, whole at
// 1, a straight line between. What is scaled is the alpha the widening uses, both for how far the
// axis leans from the mirror to the normal and for what the width 2 alpha / (1 + alpha) is held
// down by, so the two ends are `horizon_split_overlap` and `horizon_wide_overlap` themselves. One
// evaluation, for one F0: a coloured metal has three.
inline double horizon_width_by_f0(double alpha, double v, double a, double y, double f0) {
  const double much = alpha * brdf_ref::clamp01((f0 - k_dielectric_f0) / (1.0 - k_dielectric_f0));
  return overlap_widened_by(much, alpha, v, a, y);
}

// The overlap, widened by two ramps: `horizon_width_by_f0` with its straight line whole already at
// F0 0.2, where the overlap widened is the nearer form in the mean, and that times a second ramp in
// the roughness. The second is for the horizon's edge: the widened form's fault there, at the
// smooth end, comes of an axis that leans in proportion to the width, and with a ramp that is
// itself in proportion to alpha the lean falls as alpha squared, so the edge goes to its half. Four
// alpha is whole at roughness 0.5.
//
// With either ramp at 0 it is `horizon_split_overlap` and with both at 1 `horizon_wide_overlap`.
//
// **The form stage 1b builds** (R539, 2026-12-27), behind its setting and off by default. It passes
// the page's criterion in 22 of its 24 cells and in its mirror part. In the other two, F0 0.08 and
// 0.12 over roughness 0.8 and 1, it is behind the overlap widened by more than the criterion
// allows; the page has both, and no ramp is moved for them. At all six F0s printed it is as near as
// the plain overlap in the mean, or nearer.
inline constexpr double k_whole_f0 = 0.2;
inline constexpr double k_whole_alpha = 0.25;
inline double ramp_by_f0(double f0) {
  return brdf_ref::clamp01((f0 - k_dielectric_f0) / (k_whole_f0 - k_dielectric_f0));
}
inline double ramp_by_alpha(double alpha) { return std::min(1.0, alpha / k_whole_alpha); }
inline double horizon_two_ramps(double alpha, double v, double a, double y, double f0) {
  const double much = alpha * (ramp_by_f0(f0) * ramp_by_alpha(alpha));
  return overlap_widened_by(much, alpha, v, a, y);
}

// A coloured surface takes its largest channel's F0, once, and the one share serves all three: a
// metal's channels are mostly over 0.2, where the ramp is whole for each of them.
inline double horizon_two_ramps(double alpha, double v, double a, double y, Dvec3 f0) {
  return horizon_two_ramps(alpha, v, a, y, std::max({f0.x, f0.y, f0.z}));
}

// What the lobe returns of a white surrounding in Schlick's two parts, F0 * scale + bias.
struct Weights {
  double scale = 0.0;
  double bias = 0.0;
};

// The two the resolve has already for its ambient highlight (brdf.slang, `brdf_env_fit`). The fit's
// bias falls to -0.0024 at the rough end, and a weight under zero would send a share out of 0 to 1,
// so it is held at 0: there the split is its first part alone.
inline Weights fitted_weights(double roughness, double n_dot_v) {
  Weights fitted;
  brdf_ref::env_fit(roughness, n_dot_v, fitted.scale, fitted.bias);
  fitted.bias = std::max(fitted.bias, 0.0);
  return fitted;
}

// The overlap by the Fresnel split: the sky share of a sum of two lobes is their shares weighed by
// what each returns. The scale's lobe takes the overlap widened and the bias's, which leans to
// grazing, the plain overlap; the case prints how far each is from its part. Two evaluations, for
// any number of F0s. A weight of zero leaves the other part's form, and two level floors' 1 are 1.
// **At F0 1 it is not the overlap widened**: the bias is in a white metal's sum as well.
inline double horizon_by_fresnel(double alpha, double v, double a, double y, double f0,
                                 const Weights& weights) {
  const double scaled = f0 * weights.scale;
  const double wide = horizon_wide_overlap(alpha, v, a, y);
  const double plain = horizon_split_overlap(alpha, v, a, y);
  return (scaled * wide + weights.bias * plain) / (scaled + weights.bias);
}

// ---- the stretched cosine lobe, summed ---------------------------------------------------------

// The lobe S and the overlap are derived for, over its own middle grid: the share over the world's
// horizon, and over it and the surface's. Even in area on the disc a cosine lobe projects to, so
// every sample weighs the same.
struct CosineShares {
  double above = 0.0;
  double both = 0.0;
};
inline CosineShares sum_stretched_cosine(double alpha, double v, Dvec3 up, u32 rings, u32 turns) {
  const double s = std::sqrt(std::max(1.0 - v * v, 0.0));
  const Dvec3 world{2.0 * alpha * (v * up.x + s * up.z), 2.0 * alpha * v * up.y,
                    v * up.z - s * up.x};
  const Dvec3 surface{2.0 * alpha * s, 0.0, v};
  const double cell = 1.0 / (static_cast<double>(rings) * static_cast<double>(turns));
  CosineShares shares;
  for (u32 j = 0; j < turns; ++j) {
    const double turn =
        2.0 * brdf_ref::k_pi * (static_cast<double>(j) + 0.5) / static_cast<double>(turns);
    for (u32 i = 0; i < rings; ++i) {
      const double r2 = (static_cast<double>(i) + 0.5) / static_cast<double>(rings);
      const double r = std::sqrt(r2);
      const Dvec3 at{r * std::cos(turn), r * std::sin(turn), std::sqrt(1.0 - r2)};
      if (brdf_ref::dot(world, at) < 0.0) continue;
      shares.above += cell;
      if (brdf_ref::dot(surface, at) >= 0.0) shares.both += cell;
    }
  }
  return shares;
}

}  // namespace engine::horizon_reference
