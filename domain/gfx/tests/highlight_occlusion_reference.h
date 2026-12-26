#pragma once

// The specular lobe of brdf_reference.h summed over its half vectors, for what the closed forms of
// highlight_occlusion.slang are held to (R458; docs/experiments/highlight-occlusion.md): where the
// lobe looks, the share of it that reaches the open part of the hemisphere — an opening of
// cosine-weighted area `open` being the cone about the normal of cosine sqrt(1 - open) — and what
// it brings back from the resolve's stand-in environment through that opening.
//
// The half vectors are drawn from the density D n.h on an even grid of k x k strata's middles, over
// the half turn the lobe is symmetric about, so nothing is random and a sample weighs
// 4 F V n.l v.h / n.h. The normal is +z and the view leans towards +x; the other half turn mirrors
// this one across y, so a caller drops y, or keeps what it asks symmetric in it.

#include "brdf_reference.h"

#include <cmath>

namespace engine::highlight_reference {

// Calls `visit(l, weight)` for every sample over the surface; `l` unit, its z the cosine.
template <typename Visit>
void each_direction(double roughness, double n_dot_v, double f0, u32 k, Visit&& visit) {
  const double alpha = brdf_ref::alpha_of(roughness);
  const double a2 = alpha * alpha;
  const double view_across = std::sqrt(1.0 - n_dot_v * n_dot_v);
  const double step = 1.0 / static_cast<double>(k);
  for (u32 i = 0; i < k; ++i) {
    const double u = (static_cast<double>(i) + 0.5) * step;
    const double cos2 = (1.0 - u) / (1.0 + (a2 - 1.0) * u);
    const double n_dot_h = std::sqrt(cos2);
    const double across = std::sqrt(1.0 - cos2);
    for (u32 j = 0; j < k; ++j) {
      const double turn = brdf_ref::k_pi * (static_cast<double>(j) + 0.5) * step;
      const double hx = across * std::cos(turn);
      const double hy = across * std::sin(turn);
      const double v_dot_h = view_across * hx + n_dot_v * n_dot_h;
      const double n_dot_l = 2.0 * v_dot_h * n_dot_h - n_dot_v;
      if (v_dot_h <= 0.0 || n_dot_l <= 0.0) continue;
      const double fresnel = brdf_ref::f_schlick(brdf_ref::splat(f0), v_dot_h).x;
      const double visible = brdf_ref::v_smith(n_dot_v, n_dot_l, alpha);
      visit(brdf_ref::Dvec3{2.0 * v_dot_h * hx - view_across, 2.0 * v_dot_h * hy, n_dot_l},
            4.0 * fresnel * visible * n_dot_l * v_dot_h / n_dot_h);
    }
  }
}

// The cosine of the cone an opening is.
inline double opening_edge(double open) { return std::sqrt(1.0 - open); }

// The lobe's mean direction, unit.
inline brdf_ref::Dvec3 mean_direction(double roughness, double n_dot_v, double f0, u32 k) {
  brdf_ref::Dvec3 sum;
  each_direction(roughness, n_dot_v, f0, k, [&](brdf_ref::Dvec3 l, double weight) {
    sum = sum + brdf_ref::Dvec3{l.x, 0.0, l.z} * weight;
  });
  return brdf_ref::normalize(sum);
}

// The share of the lobe over the surface that reaches the opening.
inline double open_share(double roughness, double n_dot_v, double f0, double open, u32 k) {
  const double edge = opening_edge(open);
  double inside = 0.0;
  double total = 0.0;
  each_direction(roughness, n_dot_v, f0, k, [&](brdf_ref::Dvec3 l, double weight) {
    total += weight;
    if (l.z >= edge) inside += weight;
  });
  return inside / total;
}

// The mean radiance the lobe brings back, per unit of what it reflects, from an environment of 1
// above the horizon and `ground` below it, through the opening. `up` is the world's up in the
// normal's frame, in the plane of the view (its y zero).
inline double radiance(double roughness, double n_dot_v, brdf_ref::Dvec3 up, double ground,
                       double open, u32 k) {
  const double edge = opening_edge(open);
  double sum = 0.0;
  double total = 0.0;
  each_direction(roughness, n_dot_v, 1.0, k, [&](brdf_ref::Dvec3 l, double weight) {
    total += weight;
    if (l.z >= edge) sum += weight * (brdf_ref::dot(up, l) >= 0.0 ? 1.0 : ground);
  });
  return sum / total;
}

}  // namespace engine::highlight_reference
