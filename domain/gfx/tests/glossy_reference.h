#pragma once

// pixel_sequence.slang and glossy_lobe.slang in double precision (roadmap R456;
// docs/experiments/glossy-reflections.md): the two numbers a pixel and a phase draw, the band's
// weights, and the lobe's sample with what it is worth. The microfacet lobe itself is
// brdf_reference.h's. Change a shader and this file in one commit.

#include "brdf_reference.h"

#include <domain/gfx/glossy_reflect.h>

#include <cmath>

namespace engine::glossy_ref {

namespace ref = engine::brdf_ref;

inline constexpr double k_steps[4] = {0.8566748838545029, 0.7338918566271260, 0.6287067210378087,
                                      0.5385972572236101};
inline constexpr u32 k_pair_free = 0u;
inline constexpr u32 k_pair_lobe = 1u;
inline constexpr double k_graze = 0.01;  // surface_reflect.slang's k_reflect_graze
// The band's edges, the engine's own floats.
inline constexpr double k_mirror_end = static_cast<double>(gfx::k_glossy_mirror_end);
inline constexpr double k_lobe_whole = static_cast<double>(gfx::k_glossy_lobe_whole);
inline constexpr double k_fade_from = static_cast<double>(gfx::k_glossy_fade_from);
inline constexpr double k_end = static_cast<double>(gfx::k_glossy_end);

struct Pair {
  double u1 = 0.0;
  double u2 = 0.0;
};

inline double frac(double v) { return v - std::floor(v); }

inline double sequence_offset(u32 x, u32 y, u32 dimension) {
  const u32 mixed = ref::pcg_hash(x * 73856093u ^ y * 19349663u);
  return static_cast<double>(ref::pcg_hash(mixed + dimension * 2654435761u) >> 8u) / 16777216.0;
}

inline Pair pixel_sequence(u32 x, u32 y, u32 phase, u32 pair) {
  const u32 first = 2u * (pair & 1u);
  const double k = static_cast<double>(phase & 63u);
  return Pair{frac(sequence_offset(x, y, first) + k * k_steps[first]),
              frac(sequence_offset(x, y, first + 1u) + k * k_steps[first + 1u])};
}

inline double spread(double roughness) {
  return ref::clamp01((roughness - k_mirror_end) / (k_lobe_whole - k_mirror_end));
}

inline double traced_weight(double roughness) {
  return ref::clamp01((k_end - roughness) / (k_end - k_fade_from));
}

inline double lobe_width(double alpha) {
  const double rest = 1.0 - alpha * alpha;
  return 4.0 * alpha / (rest > 1e-3 ? rest : 1e-3);
}

inline double middle_weight(double roughness, double width_m, double cell_m) {
  const double by_lobe = ref::clamp01((k_end - roughness) / (k_end - k_mirror_end));
  const double by_cell =
      cell_m > 0.0 ? ref::clamp01(cell_m / (width_m > 1e-6 ? width_m : 1e-6)) : 0.0;
  return by_lobe > by_cell ? by_lobe : by_cell;
}

inline double masking(double n_dot_v, double n_dot_l, double alpha) {
  if (!(n_dot_l > 0.0)) return 0.0;
  const double g1 = ref::ggx_g1(n_dot_v, alpha);
  return ref::clamp01(ref::v_smith(n_dot_v, n_dot_l, alpha) * 4.0 * n_dot_v * n_dot_l /
                      (g1 > 1e-9 ? g1 : 1e-9));
}

struct Sample {
  ref::Dvec3 l;
  double masking = 0.0;
  double v_dot_h = 0.0;
};

inline Sample sample(ref::Dvec3 v, double alpha, Pair u) {
  Sample out;
  const ref::Dvec3 h = ref::sample_ggx_vndf(v, alpha, u.u1, u.u2);
  out.v_dot_h = ref::clamp01(ref::dot(v, h));
  out.l = h * (2.0 * out.v_dot_h) - v;
  out.masking = masking(v.z, out.l.z, alpha);
  return out;
}

inline ref::Dvec3 over_plane(ref::Dvec3 l, ref::Dvec3 geometric, double graze) {
  const double under = ref::dot(l, geometric);
  return under < graze ? ref::normalize(l + geometric * (graze - under)) : l;
}

}  // namespace engine::glossy_ref
