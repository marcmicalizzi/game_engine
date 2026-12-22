// The sward vertex's own shade in double precision (G245; docs/experiments/grass-kinds.md, "The
// vertex's own shade"): the mirror shaders/sward_shade.slang and gfx::sward_shade_at are held to,
// written from the sources' own numbers (the reflectances, not the constants the shader carries),
// so the two are a check on each other and not one table twice.
#pragma once

#include "canopy_reference.h"

#include <cmath>

namespace engine::gfx::sward_shade_reference {

// The default live blade's albedo (flora::k_sward_leaf_albedo), whose mean a dead leaf's is stated
// against, and a grass leaf's near-infrared reflectance.
inline constexpr double k_blade[3] = {0.055, 0.12, 0.035};
inline constexpr double k_nir = 0.35;
// Visible reflectances, senesced and live, and the standing dead canopy's colour.
inline constexpr double k_visible_senesced = 0.31;
inline constexpr double k_visible_live = 0.11;
inline constexpr double k_dead_colour[3] = {0.16, 0.135, 0.085};

// The green reflectance of a leaf of green `green` at `c` times its chlorophyll: 1/R less 1/R_nir
// linear in it. A green at or over the near-infrared's stays as it is.
inline double green_reflectance(double green, double c) {
  if (green >= k_nir) return green;
  return 1.0 / (1.0 / k_nir + (1.0 / green - 1.0 / k_nir) * c);
}
// A senesced leaf's albedo in channel `k`: the live blade's mean times the visible ratio, in the
// dead canopy's proportions.
inline double senesced(int k) {
  const double live = (k_blade[0] + k_blade[1] + k_blade[2]) / 3.0;
  const double dead = (k_dead_colour[0] + k_dead_colour[1] + k_dead_colour[2]) / 3.0;
  return live * (k_visible_senesced / k_visible_live) * (k_dead_colour[k] / dead);
}
// The albedo in channel `k` of a leaf whose material's is `base`.
inline double albedo(int k, const double (&base)[3], double chlorophyll, double age) {
  const double live = k == 1 ? green_reflectance(base[1], chlorophyll) : base[k];
  return (1.0 - age) * live + age * senesced(k);
}
// The same table's visible transmittances, senesced and live, and what a senesced leaf transmits
// for what it reflects over what a live one does (G312).
inline constexpr double k_transmit_senesced = 0.12;
inline constexpr double k_transmit_live = 0.05;
inline double dead_transmit() {
  return (k_transmit_senesced / k_visible_senesced) / (k_transmit_live / k_visible_live);
}
// The light in channel `k` that leaves of live albedo `base`, `dead` of their area senesced, send
// through themselves on the mean: each its reflectance times its own share, `share` for a live one.
inline double transmitted(int k, const double (&base)[3], double chlorophyll, double dead,
                          double share) {
  const double live = k == 1 ? green_reflectance(base[1], chlorophyll) : base[k];
  return share * ((1.0 - dead) * live + dead * dead_transmit() * senesced(k));
}
// The share of the sky's and the bounce's light left at `open` of the sky, `distance` from the eye,
// the occlusion whole to `from` and gone at `to`.
inline double sky(double open, double distance, double from, double to) {
  const double t = std::fmin(1.0, std::fmax(0.0, (distance - from) / (to - from)));
  return open + (1.0 - open) * t;
}

// What a real canopy leaves of a uniform sky at a point with `above` of its leaf area `lai` over
// it: the gap law's share of each direction, weighted by the cosine over the hemisphere (Campbell's
// ellipsoid at `chi`, canopy_reference.h). What the cooked byte is compared with.
inline double diffuse_share(double lai, double chi, double above) {
  constexpr int k_steps = 2000;
  constexpr double k_half_pi = 1.57079632679489661923;
  double sum = 0.0;
  for (int i = 0; i < k_steps; ++i) {
    const double beta = (i + 0.5) / k_steps * k_half_pi;
    sum += 2.0 * canopy_reference::gap(lai, 1.0, chi, beta, above) * std::sin(beta) *
           std::cos(beta) * (k_half_pi / k_steps);
  }
  return sum;
}

}  // namespace engine::gfx::sward_shade_reference
