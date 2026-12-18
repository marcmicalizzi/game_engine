#pragma once

// The double-precision mirror of shaders/wet_ground.slang (roadmap S99; docs/experiments/shore.md,
// "Wet ground"): Lekner and Dorf's darkening by porosity, the roughness under saturation and a
// film, the film's weight, and the capillary fringe's curve. Change one and the other in the same
// commit, and say by how much they still agree.

#include <algorithm>

namespace engine::gfx::wet_reference {

// Lekner and Dorf (1988): r_e = 0.066, n = 1.333, r_i = 1 - (1 - r_e) / n^2.
inline constexpr double k_external = 0.066;
inline constexpr double k_index = 1.333;
inline double internal() { return 1.0 - (1.0 - k_external) / (k_index * k_index); }
inline double through() { return (1.0 - k_external) * (1.0 - internal()); }

inline constexpr double k_porosity_full = 0.3;
inline constexpr double k_damp_roughness = 0.7;
inline constexpr double k_film_roughness = 0.05;
inline constexpr double k_film_from = 0.85;

inline double saturate(double x) { return std::clamp(x, 0.0, 1.0); }
inline double lerp(double a, double b, double t) { return a + (b - a) * t; }
inline double smoothstep(double e0, double e1, double x) {
  const double t = saturate((x - e0) / (e1 - e0));
  return t * t * (3.0 - 2.0 * t);
}

// The wet albedo of a dry one: a (1 - r_e)(1 - r_i) / (1 - r_i a), never above a.
inline double darkening(double a) {
  return std::min(through() / (1.0 - internal() * saturate(a)), 1.0);
}
inline double film(double s, double f) {
  if (f < 0.0) return 0.0;  // no film at all: the resolve's k_shadow_wet_film_off
  const double standing = saturate((s - k_film_from) / (1.0 - k_film_from));
  return saturate(std::max(f, standing * standing));
}
// The factor's weight (W164): the damp grains' by porosity, the standing water's whole.
inline double weight(double s, double porosity, double f) {
  const double sat = saturate(s);
  const double grains = sat * saturate(porosity / k_porosity_full);
  const double standing = film(sat, f);
  return standing > 0.0 ? 1.0 - (1.0 - grains) * (1.0 - standing) : grains;
}
inline double albedo(double a, double s, double porosity, double f) {
  if (!(s > 0.0)) return a;
  return a * lerp(1.0, darkening(a), weight(s, porosity, f));
}

// ---- the top, counted once (W164; wet_ground.slang's second half) ----
// 1 / (1 - r_e)^2, the shader's k_wet_untop rounded to 7 figures (1.1463210...).
inline double untop() { return 1.0 / ((1.0 - k_external) * (1.0 - k_external)); }
inline constexpr double k_untop_shader = 1.146321;
// Lekner and Dorf's bed under a top the water draws: a / (n^2 (1 - r_i a)).
inline double bed_factor(double a) {
  return 1.0 / (k_index * k_index * (1.0 - internal() * saturate(a)));
}
inline constexpr double k_film_f0 = 0.020059312;  // wet_ground.slang's k_wet_film_f0
inline double schlick(double c) {
  const double m = 1.0 - saturate(c);
  return k_film_f0 + (1.0 - k_film_f0) * (m * m * m * m * m);
}
// The diffuse way in, 1 - r_e: wet_ground.slang's k_wet_diffuse_in (W164).
inline constexpr double k_diffuse_in = 0.934;
// What the film's share of an albedo carries of its top (`wet_ground_top`): the way out at the
// view's cosine with the top's own normal and the diffuse way in, times the bed's 1 / (1 - r_e)^2.
inline double top(double cos_view) {
  return k_untop_shader * k_diffuse_in * (1.0 - schlick(std::max(cos_view, 1e-4)));
}
// The shader's forms, on an albedo already wet (`wet`), with the shader's rounded constants.
inline double film_top(double wet, double film_weight, double cos_view) {
  return wet * lerp(1.0, top(cos_view), saturate(film_weight));
}
// A light's own way in over the diffuse one (`wet_ground_film_light`), on its diffuse lobe.
inline double film_light(double film_weight, double cos_light, double cos_view) {
  const double w = saturate(film_weight);
  if (!(w > 0.0)) return 1.0;
  const double out = k_untop_shader * (1.0 - schlick(std::max(cos_view, 1e-4)));
  const double own = lerp(1.0, out * (1.0 - schlick(std::max(cos_light, 0.0))), w);
  const double held = lerp(1.0, out * k_diffuse_in, w);
  return own / std::max(held, 1e-6);
}
inline double untop_of(double wet, double film_weight) {
  return wet * lerp(1.0, k_untop_shader, saturate(film_weight));
}
// The bed under a top the tier draws in the share `top_share` (`wet_ground_bed`): the film's top
// over the tier's sky way in and view way out at that share, so the three make the film's top.
inline double bed(double wet_full, double top_share, double cos_view) {
  const double t = saturate(top_share);
  const double f_view = schlick(std::max(cos_view, 1e-4));
  return wet_full * (top(cos_view) / ((1.0 - (1.0 - k_diffuse_in) * t) * (1.0 - f_view * t)));
}
// A dry albedo's bed under a body's water, whole weight: the resolve's `wet_ground_bed` over
// `wet_ground_albedo` at saturation 1 and a whole film.
inline double bed_of_dry(double a, double top_share, double cos_view) {
  return bed(albedo(a, 1.0, 0.5, 1.0), top_share, cos_view);
}
inline double roughness(double r, double s, double f) {
  const double sat = saturate(s);
  const double damp = r * lerp(1.0, k_damp_roughness, sat);
  return lerp(damp, std::min(damp, k_film_roughness), film(sat, f));
}
inline double fringe(double h, double fringe_m) {
  if (!(fringe_m > 0.0)) return h < 0.0 ? 1.0 : 0.0;
  if (h <= 0.0) return 1.0;
  return 1.0 - smoothstep(0.0, fringe_m, h);
}

}  // namespace engine::gfx::wet_reference
