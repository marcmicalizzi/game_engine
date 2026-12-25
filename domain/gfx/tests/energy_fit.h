#pragma once

// What the engine's own specular lobe returns of the light that reaches it, by integration, and an
// analytic fit of it (roadmap R386's first stage; docs/experiments/brdf-energy-fit.md has the
// derivation, the sources, the bound and why each term is there).
//
// The lobe is the reference's: GGX (`d_ggx`), Smith height-correlated visibility (`v_smith`) and
// Schlick's Fresnel (brdf_reference.h). For a view at cosine x its directional albedo is
//
//   E(x) = F0 A + F90 B = F0 E1 + (F90 - F0) B,    E1 = A + B,
//
// so two numbers of roughness and x give it for every reflectance: E1, what a white metal's lobe
// returns, and B, the part that does not scale with F0. Both are fitted to stay over their
// integrals, and held to be under by no more than the integral's stated error and two display
// codes. Both weights are never negative, so E is under by no more than that error either, for any
// F0 <= F90.
//
// **Nothing here is engine code.** It is a header of the gfx tests, apart from brdf_reference.h
// because that file mirrors brdf.slang line for line. One reader draws the fit so far, the clear coat
// (R469): brdf.slang's `brdf_lobe_albedo` and its twin `lobe_albedo` in brdf_reference.h spell it out
// with `k_fit`'s digits and no zero terms, and clear_coat_tests.cpp holds the twin to `evaluate`. A
// fit made again changes all three in one commit. The integral and the fitter stay here.

#include "brdf_reference.h"

#include <core/base/types.h>

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace engine::energy_fit {

// ---- the integral -------------------------------------------------------------------------------

struct Albedo {
  double e1 = 0.0;  // F0 = F90 = 1: all the lobe returns
  double b = 0.0;   // F0 = 0, F90 = 1: the share of it that comes by Schlick's fifth power
};

// The grid every table here is made on, and how far it may be from the integral. The error is held
// by a case that doubles both counts, and by a closed form; a grid that misses it is made finer,
// the bound is not widened.
inline constexpr u32 k_heights = 128;
inline constexpr u32 k_turns = 64;  // over half a turn: the view's plane is one of symmetry
inline constexpr double k_integral_error = 5e-4;

// GGX's D at a half vector given by its place on the stretched hemisphere: `length` is the length
// of (alpha sin, cos), and D = length^4 / (pi alpha^2). Written without the subtraction and without
// the floor `d_ggx` puts under its denominator, which is not idle: below roughness 0.065 it cuts
// the peak off the drawn lobe (`as_drawn`, and the page, "The floor under D").
inline double d_whole(double length, double alpha) {
  const double l2 = length * length;
  return l2 * l2 / (brdf_ref::k_pi * alpha * alpha);
}

// The two albedos at a view, by the midpoint rule over half vectors.
//
// D(h) cos(h) is a density over half vectors, and stretching the hemisphere by alpha turns it into
// the cosine density: h = normalize(alpha sin t cos p, alpha sin t sin p, cos t) with z = cos t of
// density 2z. Against it the lobe is worth 4 (v.h) (n.l) V / (n.h), which grows as 1 / (n.h) and
// makes a uniform grid in the density's own variable converge slowly at grazing (the grounding page
// of 2026-12-11 is 0.005 out at roughness 1, n.v 0.01, against the closed form below). The 2z of
// the density cancels that growth, and z = w^2 puts the samples where a smooth lobe seen at grazing
// changes, at heights of the order of alpha: the measure is 4 w^3 dw.
//
// `as_drawn` weighs each half vector by what `d_ggx` returns there over the whole D.
inline Albedo integrate_albedo(double roughness, double n_dot_v, u32 heights = k_heights,
                               u32 turns = k_turns, bool as_drawn = false) {
  const double alpha = brdf_ref::alpha_of(roughness);
  const double vz = n_dot_v > brdf_ref::k_min_n_dot_v ? n_dot_v : brdf_ref::k_min_n_dot_v;
  const double vx = std::sqrt(vz < 1.0 ? 1.0 - vz * vz : 0.0);
  std::vector<double> cos_turn(turns);
  for (u32 j = 0; j < turns; ++j) {
    cos_turn[j] =
        std::cos(brdf_ref::k_pi * (static_cast<double>(j) + 0.5) / static_cast<double>(turns));
  }
  Albedo total;
  for (u32 i = 0; i < heights; ++i) {
    const double w = (static_cast<double>(i) + 0.5) / static_cast<double>(heights);
    const double z = w * w;
    const double side = alpha * std::sqrt(1.0 - z * z);
    const double length = std::sqrt(side * side + z * z);
    const double hz = z / length;
    const double hs = side / length;
    double ring_e1 = 0.0;
    double ring_b = 0.0;
    for (u32 j = 0; j < turns; ++j) {
      const double v_dot_h = vx * hs * cos_turn[j] + vz * hz;
      if (v_dot_h <= 0.0) continue;
      const double n_dot_l = 2.0 * v_dot_h * hz - vz;
      if (n_dot_l <= 0.0) continue;  // sent under the horizon: what single scattering loses
      const double worth = 4.0 * v_dot_h * n_dot_l * brdf_ref::v_smith(vz, n_dot_l, alpha) / hz;
      const double m = brdf_ref::clamp01(1.0 - v_dot_h);
      const double m2 = m * m;
      ring_e1 += worth;
      ring_b += worth * (m2 * m2 * m);
    }
    double measure = 4.0 * w * w * w;
    if (as_drawn) measure *= brdf_ref::d_ggx(hz, alpha) / d_whole(length, alpha);
    total.e1 += ring_e1 * measure;
    total.b += ring_b * measure;
  }
  const double count = static_cast<double>(heights) * static_cast<double>(turns);
  return {total.e1 / count, total.b / count};
}

// The same E1 by a second road that shares no change of variable with the first: over the visible
// normals, against which a white lobe is worth G2 / G1 (sampling_tests.cpp, "what a specular sample
// is worth is what the model says"). A check, not a table: its grid has a square root at its edge.
inline double integrate_e1_by_visible_normals(double roughness, double n_dot_v, u32 steps = 192) {
  const double alpha = brdf_ref::alpha_of(roughness);
  const brdf_ref::Dvec3 v{std::sqrt(n_dot_v < 1.0 ? 1.0 - n_dot_v * n_dot_v : 0.0), 0.0, n_dot_v};
  const double g1 = brdf_ref::ggx_g1(v.z, alpha);
  double total = 0.0;
  for (u32 i = 0; i < steps; ++i) {
    for (u32 j = 0; j < steps; ++j) {
      const double u1 = (static_cast<double>(i) + 0.5) / static_cast<double>(steps);
      const double u2 = (static_cast<double>(j) + 0.5) / static_cast<double>(steps);
      const brdf_ref::Dvec3 h = brdf_ref::sample_ggx_vndf(v, alpha, u1, u2);
      const double n_dot_l = 2.0 * brdf_ref::dot(v, h) * h.z - v.z;
      if (n_dot_l <= 0.0) continue;
      total += 4.0 * v.z * n_dot_l * brdf_ref::v_smith(v.z, n_dot_l, alpha) / g1;
    }
  }
  return total / (static_cast<double>(steps) * static_cast<double>(steps));
}

// At roughness 1 D is the constant 1 / pi and the visibility is 0.5 / (n.l + n.v), so
// E1(x) = integral of l / (l + x) over l in [0, 1], and its hemisphere average is an integral of
// logarithms: the two closed forms the quadratures are held to.
inline double e1_at_roughness_one(double n_dot_v) {
  return 1.0 - n_dot_v * std::log((1.0 + n_dot_v) / n_dot_v);
}
inline double average_at_roughness_one() { return 4.0 / 3.0 * (1.0 - std::log(2.0)); }

// The hemisphere average, 2 * integral of E1(x) x dx, as one less the average of what is lost, by
// the midpoint rule in sqrt(x) (the measure 4 w^3 dw again).
inline constexpr u32 k_average_views = 48;
inline double integrate_average(double roughness, u32 views = k_average_views) {
  double lost = 0.0;
  for (u32 i = 0; i < views; ++i) {
    const double w = (static_cast<double>(i) + 0.5) / static_cast<double>(views);
    lost += 4.0 * w * w * w * (1.0 - integrate_albedo(roughness, w * w).e1);
  }
  return 1.0 - lost / static_cast<double>(views);
}

// ---- the form -----------------------------------------------------------------------------------
//
// With x = n.v, y = alpha = roughness^2, r = roughness and a = sqrt(x):
//
//   1 - E1 = x y^2 P / (x^3 + y^2 Q)
//   B      = E1 W^5,   W = ((1 - x) V + y^2 N) / (V + y^2 D),   V = y + v x + u a r
//   1 - Eavg = y^2 (c0 + c1 r + c2 y) / (1 + g0 r + g1 y)
//
// The shape is the lobe's own at its edges, so no coefficient has to find it: nothing is lost at
// y = 0, where B is a mirror's (1 - x)^5, whatever the coefficients (v not zero); what is lost goes
// as y^2 / x^2 where the view is well above the lobe's width and as x at grazing; and near the
// corner, where both are small, it depends on x / y alone.
//
// W stands for 1 - v.h over the whole lobe. A rough lobe's half vectors are tilted, so it is not
// 1 - x and does not reach zero face on: a B made of (1 - x)^5 and a ratio has to grow a pole there
// to follow the integral (the page, "Why B is a fifth power of a ratio"). Near the corner 1 - W is
// y times a function of x / y, as the loss is, and V is where that function is bent: with `a r`,
// which is y sqrt(x / y), it has a second number to be bent by (the page, "What the second
// lacked").
//
// P, Q, N and D are sums of terms out of the lists below, and a form says which it takes. **The
// fourth is the one kept**; the first three stay so that the fitter prints what each reaches. A
// term not taken has the coefficient zero, so one function evaluates them all.

inline constexpr std::size_t k_p_terms = 8;
inline constexpr std::size_t k_q_terms = 7;
inline constexpr std::size_t k_w_terms = 8;  // N's list and D's alike

template <typename T>
struct Terms {
  T p[k_p_terms];
  T q[k_q_terms];
  T w[k_w_terms];
};

template <typename T>
Terms<T> terms_of(T r, T x) {
  const T y = r * r;
  const T a = std::sqrt(x);
  return {{T(1), x, y, a * y, y * y, a * y * y, x * y, x * y * y},
          {y, y * y, a * r, a * r * y, x * y, x, x * a * r},
          {T(1), x, y, x * y, r, a, a * y, a * r}};
}

// Which terms a form takes, in the order of `terms_of`, and whether V has its `u a r`.
struct Form {
  bool p[k_p_terms];
  bool q[k_q_terms];
  bool n[k_w_terms];
  bool d[k_w_terms];
  bool u;
};
inline constexpr Form k_first_form{{1, 1, 1, 1, 1, 1, 0, 0},
                                   {1, 1, 1, 1, 1, 0, 0},
                                   {1, 1, 1, 1, 0, 0, 0, 0},
                                   {1, 1, 1, 1, 0, 0, 0, 0},
                                   false};
inline constexpr Form k_second_form{{1, 1, 1, 1, 1, 1, 1, 1},
                                    {1, 1, 1, 1, 1, 1, 1},
                                    {1, 1, 1, 1, 1, 0, 0, 0},
                                    {1, 1, 1, 1, 1, 0, 0, 0},
                                    false};
inline constexpr Form k_third_form{{1, 1, 1, 1, 1, 1, 1, 1},
                                   {1, 1, 1, 1, 1, 1, 1},
                                   {1, 1, 1, 0, 0, 1, 1, 0},
                                   {1, 1, 1, 0, 0, 1, 1, 0},
                                   true};
inline constexpr Form k_fourth_form{{1, 0, 1, 1, 1, 1, 1, 0},
                                    {1, 0, 0, 1, 0, 1, 0},
                                    {1, 0, 1, 0, 1, 0, 0, 1},
                                    {1, 1, 1, 0, 0, 0, 0, 1},
                                    true};

struct Coefficients {
  double p[k_p_terms];
  double q[k_q_terms];
  double v;
  double u;
  double n[k_w_terms];
  double d[k_w_terms];
  double c[3];
  double g[2];
};

// The fourth form's, as the fitter prints them ("brdf energy: the fitter prints its coefficients",
// a skipped case of energy_fit_tests.cpp): made 2026-12-23 on Linux, and Clang 18, GCC 13 and MSVC
// print the same digits.
inline constexpr Coefficients k_fit = {
    {0.610515727, 0, 0.978133235, -6.73635083, 11.7455668, -9.1794042, 8.18550096, 0},
    {2.97612213, 0, 0, 2.36782216, 0, 1.73801213, 0},
    1.09331281,
    -0.377439946,
    {15.2421712, 0, 25.8469763, 0, 7.46308342, 0, 0, -38.6963527},
    {19.3196725, 16.527085, 70.1868359, 0, 0, 0, 0, -58.2202225},
    {5.64225536, -7.92236348, 2.90338783},
    {1.05000399, -0.994967655}};

inline bool is_filled(const Coefficients& c) {
  bool finite = std::isfinite(c.v) && std::isfinite(c.u);
  for (const double k : c.p)
    finite = finite && std::isfinite(k);
  for (const double k : c.q)
    finite = finite && std::isfinite(k);
  for (const double k : c.n)
    finite = finite && std::isfinite(k);
  for (const double k : c.d)
    finite = finite && std::isfinite(k);
  for (const double k : c.c)
    finite = finite && std::isfinite(k);
  for (const double k : c.g)
    finite = finite && std::isfinite(k);
  return finite;
}

template <typename T>
struct Fitted {
  T e1;
  T b;
  // The two denominators, which must not reach zero anywhere in the domain: a ratio has a pole
  // where one does, and a pole can stand between two points of a grid.
  T loss_denominator;
  T bias_denominator;
};

// The form as it is written above, with no clamp: r in [0, 1], x in (0, 1].
template <typename T>
Fitted<T> evaluate_unclamped(const Coefficients& c, T r, T x) {
  const Terms<T> t = terms_of(r, x);
  T p = T(0);
  T q = T(0);
  T n = T(0);
  T d = T(0);
  for (std::size_t i = 0; i < k_p_terms; ++i)
    p += static_cast<T>(c.p[i]) * t.p[i];
  for (std::size_t i = 0; i < k_q_terms; ++i)
    q += static_cast<T>(c.q[i]) * t.q[i];
  for (std::size_t i = 0; i < k_w_terms; ++i)
    n += static_cast<T>(c.n[i]) * t.w[i];
  for (std::size_t i = 0; i < k_w_terms; ++i)
    d += static_cast<T>(c.d[i]) * t.w[i];
  const T y = r * r;
  const T y2 = y * y;
  Fitted<T> out;
  out.loss_denominator = x * x * x + y2 * q;
  out.e1 = T(1) - x * y2 * p / out.loss_denominator;
  const T v = y + static_cast<T>(c.v) * x + static_cast<T>(c.u) * (std::sqrt(x) * r);
  out.bias_denominator = v + y2 * d;
  const T w = ((T(1) - x) * v + y2 * n) / out.bias_denominator;
  const T w2 = w * w;
  out.b = out.e1 * (w2 * w2 * w);
  return out;
}

// What a shader would evaluate: roughness and n.v clamped as `brdf_alpha` and `brdf_eval` clamp
// them, E1 at most 1 and B between 0 and E1. In `f32` where a case asks what the shader would get.
// A coefficient that is not a number comes out as one that is not, through every comparison here.
template <typename T>
Fitted<T> evaluate(const Coefficients& c, T roughness, T n_dot_v) {
  const T low_r = static_cast<T>(brdf_ref::k_min_roughness);
  const T low_x = static_cast<T>(brdf_ref::k_min_n_dot_v);
  const T r = roughness < low_r ? low_r : (roughness > T(1) ? T(1) : roughness);
  const T x = n_dot_v < low_x ? low_x : (n_dot_v > T(1) ? T(1) : n_dot_v);
  Fitted<T> out = evaluate_unclamped(c, r, x);
  if (out.e1 > T(1)) out.e1 = T(1);
  if (out.b < T(0)) out.b = T(0);
  if (out.b > out.e1) out.b = out.e1;
  return out;
}

// How many points of a grid far denser than the tables' have a denominator that is not positive, in
// `f32`. Not a number counts as one.
inline constexpr u32 k_dense = 256;
inline u32 poles_of(const Coefficients& c) {
  u32 poles = 0;
  for (u32 i = 0; i <= k_dense; ++i) {
    for (u32 j = 0; j <= k_dense; ++j) {
      const f32 a = static_cast<f32>(j) / static_cast<f32>(k_dense);
      const Fitted<f32> fit =
          evaluate<f32>(c, static_cast<f32>(i) / static_cast<f32>(k_dense), a * a);
      if (!(fit.loss_denominator > 0.0f) || !(fit.bias_denominator > 0.0f)) ++poles;
    }
  }
  return poles;
}

inline double evaluate_average(const Coefficients& c, double roughness) {
  const double r = roughness < brdf_ref::k_min_roughness ? brdf_ref::k_min_roughness
                                                         : (roughness > 1.0 ? 1.0 : roughness);
  const double y = r * r;
  return 1.0 - y * y * (c.c[0] + c.c[1] * r + c.c[2] * y) / (1.0 + c.g[0] * r + c.g[1] * y);
}

// ---- what an error of the fit is worth on screen ------------------------------------------------

// A linear value as display codes, not rounded: brdf_reference.h's `display` before its rounding.
inline double display_codes(double linear) {
  return 255.0 * std::pow(brdf_ref::clamp01(linear), 1.0 / 2.2);
}

// The bound, in the shading tests' own unit, everywhere on the grid and on both sides of the
// integral (the under side ruled 2026-12-23, beside its limit in albedo, `k_integral_error`). Ruled
// 2026-12-22 and never widened to pass: a form that misses it is reported (the page, "How near the
// fit has to be").
inline constexpr double k_bound_codes = 2.0;

// How dark the compensated lobe comes out under a lamp for a fit over its integral, where it shows
// most: a white metal, which returns E1 / fit of white. Negative where the fit is under.
inline double codes_lost_by_lights(double e1, double fitted_e1) {
  return 255.0 - 255.0 * std::pow(e1 / fitted_e1, 1.0 / 2.2);
}

// How bright the sky's reflection comes out on a black dielectric of reflectance F0 and F90 1,
// where the reflection is all there is to see. A lower F0 reflects less, where the display's curve
// is steeper, so the bound is read at four, from an index of refraction of 1 (0, where the
// reflection is B alone) by water's (0.02) to the stand-in's (0.04), and the worst of them is the
// reading. Ruled 2026-12-23: a file may declare any of them (R234; the page, "How near the fit has
// to be").
inline constexpr std::size_t k_judged_f0_count = 4;
inline constexpr double k_judged_f0[k_judged_f0_count] = {0.0, 0.01, 0.02, 0.04};
inline double dielectric_albedo(double f0, double e1, double b) { return f0 * e1 + (1.0 - f0) * b; }
inline double codes_gained_from_sky(double f0, const Albedo& truth, double fitted_e1,
                                    double fitted_b) {
  return display_codes(dielectric_albedo(f0, fitted_e1, fitted_b)) -
         display_codes(dielectric_albedo(f0, truth.e1, truth.b));
}

// ---- the grids ----------------------------------------------------------------------------------

struct Cell {
  double roughness = 0.0;
  double n_dot_v = 0.0;
  Albedo truth;
};

// `intervals + 1` roughnesses from the floor to 1 by as many views from the n.v clamp to 1, even in
// roughness and in sqrt(n.v), so every edge of the domain is on it.
inline std::vector<Cell> integrate_grid(u32 intervals) {
  std::vector<Cell> cells;
  cells.reserve(static_cast<std::size_t>(intervals + 1) * (intervals + 1));
  const double low_a = std::sqrt(brdf_ref::k_min_n_dot_v);
  for (u32 i = 0; i <= intervals; ++i) {
    const double s = static_cast<double>(i) / static_cast<double>(intervals);
    const double roughness = brdf_ref::k_min_roughness + (1.0 - brdf_ref::k_min_roughness) * s;
    for (u32 j = 0; j <= intervals; ++j) {
      const double t = static_cast<double>(j) / static_cast<double>(intervals);
      const double a = low_a + (1.0 - low_a) * t;
      Cell cell;
      cell.roughness = roughness < 1.0 ? roughness : 1.0;
      cell.n_dot_v = a * a < 1.0 ? a * a : 1.0;
      cell.truth = integrate_albedo(cell.roughness, cell.n_dot_v);
      cells.push_back(cell);
    }
  }
  return cells;
}

// The fit is made on one grid and judged on another: 32 and 39 share no factor, so the two have
// only the domain's corners in common.
inline constexpr u32 k_check_intervals = 32;
inline constexpr u32 k_fit_intervals = 39;

// What a set of coefficients does over a grid, evaluated in `f32` as the shader will. A fit that is
// not a number anywhere reads as infinitely bad, never as good.
struct Reading {
  double under_e1 = 0.0;  // the most the fit is below the integral
  double under_b = 0.0;
  double lights = 0.0;  // codes_lost_by_lights at its largest
  double sky = 0.0;     // the worst of `sky_at`
  Cell worst_lights;
  Cell worst_sky;
  double worst_sky_f0 = 0.0;
  // codes_gained_from_sky at its largest for each of `k_judged_f0`, and the most the reflection is
  // below its integral there.
  double sky_at[k_judged_f0_count] = {};
  Cell worst_sky_at[k_judged_f0_count];
  double under_sky_at[k_judged_f0_count] = {};
  // And each on the other side, as codes under, held to the same bound.
  double lights_under = 0.0;
  double sky_under = 0.0;  // the worst of `sky_under_at`
  Cell worst_lights_under;
  Cell worst_sky_under;
  double worst_sky_under_f0 = 0.0;
  double sky_under_at[k_judged_f0_count] = {};
  Cell worst_sky_under_at[k_judged_f0_count];
};

inline Reading read_fit(const Coefficients& c, const std::vector<Cell>& cells) {
  Reading out;
  for (const Cell& cell : cells) {
    const Fitted<f32> fit =
        evaluate<f32>(c, static_cast<f32>(cell.roughness), static_cast<f32>(cell.n_dot_v));
    const double e1 = static_cast<double>(fit.e1);
    const double b = static_cast<double>(fit.b);
    if (!std::isfinite(e1) || !std::isfinite(b) || e1 <= 0.0) {
      constexpr double k_bad = std::numeric_limits<double>::infinity();
      out.under_e1 = out.under_b = out.lights = out.sky = k_bad;
      out.lights_under = out.sky_under = k_bad;
      for (double& at : out.sky_under_at)
        at = k_bad;
      for (double& at : out.sky_at)
        at = k_bad;
      for (double& at : out.under_sky_at)
        at = k_bad;
      out.worst_lights = out.worst_sky = cell;
      return out;
    }
    // The quadrature may pass 1 by its own error at grazing. The integral never does.
    const double truth_e1 = std::fmin(cell.truth.e1, 1.0);
    if (truth_e1 - e1 > out.under_e1) out.under_e1 = truth_e1 - e1;
    if (cell.truth.b - b > out.under_b) out.under_b = cell.truth.b - b;
    const double lights = codes_lost_by_lights(cell.truth.e1, e1);
    if (lights > out.lights) {
      out.lights = lights;
      out.worst_lights = cell;
    }
    for (std::size_t i = 0; i < k_judged_f0_count; ++i) {
      const double f0 = k_judged_f0[i];
      const double sky = codes_gained_from_sky(f0, cell.truth, e1, b);
      if (sky > out.sky_at[i]) {
        out.sky_at[i] = sky;
        out.worst_sky_at[i] = cell;
      }
      if (sky > out.sky) {
        out.sky = sky;
        out.worst_sky = cell;
        out.worst_sky_f0 = f0;
      }
      if (-sky > out.sky_under_at[i]) {
        out.sky_under_at[i] = -sky;
        out.worst_sky_under_at[i] = cell;
      }
      if (-sky > out.sky_under) {
        out.sky_under = -sky;
        out.worst_sky_under = cell;
        out.worst_sky_under_f0 = f0;
      }
      const double under =
          dielectric_albedo(f0, truth_e1, cell.truth.b) - dielectric_albedo(f0, e1, b);
      if (under > out.under_sky_at[i]) out.under_sky_at[i] = under;
    }
    if (-codes_lost_by_lights(truth_e1, e1) > out.lights_under) {
      out.lights_under = -codes_lost_by_lights(truth_e1, e1);
      out.worst_lights_under = cell;
    }
  }
  return out;
}

// ---- the fitter ---------------------------------------------------------------------------------
//
// Run once by hand through the skipped case; nothing else calls it. Each ratio is multiplied out,
// which makes it linear in its coefficients, and solved by least squares again and again with the
// last round's denominator dividing the residual back to an error of the albedo. From the sixth
// round on a point the last fit left on the wrong side of the integral weighs more and more, and so
// does, more slowly, one near the bound above it (`press`): that makes the fit one-sided and evens
// its largest errors out, without lifting it everywhere by the largest of them.

// min |A k - rhs| by modified Gram-Schmidt on (A | rhs), `columns` holding the columns of A and
// then rhs. False when a column is spent, that is when two terms cannot be told apart on the grid.
inline bool least_squares(std::vector<std::vector<double>>& columns, std::vector<double>& out) {
  const std::size_t n = columns.size() - 1;
  const std::size_t rows = columns[0].size();
  std::vector<double> upper(n * (n + 1), 0.0);
  const auto dot = [rows](const std::vector<double>& s, const std::vector<double>& t) {
    double total = 0.0;
    for (std::size_t i = 0; i < rows; ++i)
      total += s[i] * t[i];
    return total;
  };
  std::vector<double> first_norm(n);
  for (std::size_t j = 0; j < n; ++j)
    first_norm[j] = std::sqrt(dot(columns[j], columns[j]));
  for (std::size_t j = 0; j < n; ++j) {
    const double norm = std::sqrt(dot(columns[j], columns[j]));
    if (!(norm > 1e-12 * first_norm[j])) return false;
    upper[j * (n + 1) + j] = norm;
    for (double& value : columns[j])
      value /= norm;
    for (std::size_t k = j + 1; k <= n; ++k) {
      const double along = dot(columns[j], columns[k]);
      upper[j * (n + 1) + k] = along;
      for (std::size_t i = 0; i < rows; ++i)
        columns[k][i] -= along * columns[j][i];
    }
  }
  out.assign(n, 0.0);
  for (std::size_t j = n; j-- > 0;) {
    double value = upper[j * (n + 1) + n];
    for (std::size_t k = j + 1; k < n; ++k)
      value -= upper[j * (n + 1) + k] * out[k];
    out[j] = value / upper[j * (n + 1) + j];
  }
  return true;
}

inline constexpr u32 k_fit_rounds = 40;

template <std::size_t N>
constexpr std::size_t taken(const bool (&terms)[N]) {
  std::size_t count = 0;
  for (const bool term : terms)
    count += term ? 1 : 0;
  return count;
}

// What a point's weight becomes after a round that left it `short_by` under the integral and
// `codes_over` display codes above it. A point under by less than a quarter of the integral's error
// is left alone: to press one the form cannot lift would only shrink its denominator round after
// round, down to a pole. The factors decide how fast it settles and nothing else.
inline void press(u32 round, double short_by, double codes_over, double& weight) {
  if (round < 5) return;
  if (short_by > 0.25 * k_integral_error) {
    weight *= 1.4;
  } else if (codes_over > 0.6 * k_bound_codes) {
    weight *= 1.2;
  } else {
    weight = std::fmax(1.0, 0.93 * weight);
  }
}

// One round for 1 - E1: residual (1 - E1) (x^3 + y^2 Q) - x y^2 P, an error of E1 once divided by
// the denominator, then weighed by 1 / E1 since that is what a lamp's light sees of it. `pressed`
// holds a weight a point, kept from round to round.
inline bool fit_loss_round(const std::vector<Cell>& cells, const Form& form, u32 round,
                           std::vector<double>& pressed, Coefficients& c) {
  const std::size_t p_count = taken(form.p);
  const std::size_t q_count = taken(form.q);
  std::vector<std::vector<double>> columns(p_count + q_count + 1,
                                           std::vector<double>(cells.size()));
  for (std::size_t i = 0; i < cells.size(); ++i) {
    const Cell& cell = cells[i];
    const double x = cell.n_dot_v;
    const double y = cell.roughness * cell.roughness;
    const Terms<double> t = terms_of(cell.roughness, x);
    const double truth_e1 = std::fmin(cell.truth.e1, 1.0);
    const double lost = 1.0 - truth_e1;
    double denominator = x * x * x + y * y * (y + std::sqrt(x) * cell.roughness);
    if (round > 0) {
      const Fitted<double> last = evaluate_unclamped(c, cell.roughness, x);
      if (last.loss_denominator > 0.0) denominator = last.loss_denominator;
      const double codes = last.e1 > 0.0 ? codes_lost_by_lights(truth_e1, last.e1) : 0.0;
      press(round, truth_e1 - last.e1, codes, pressed[i]);
    }
    const double weight = pressed[i] / (denominator * truth_e1);
    std::size_t column = 0;
    for (std::size_t k = 0; k < k_p_terms; ++k) {
      if (form.p[k]) columns[column++][i] = weight * x * y * y * t.p[k];
    }
    for (std::size_t k = 0; k < k_q_terms; ++k) {
      if (form.q[k]) columns[column++][i] = -weight * lost * y * y * t.q[k];
    }
    columns[column][i] = weight * lost * x * x * x;
  }
  std::vector<double> solved;
  if (!least_squares(columns, solved)) return false;
  std::size_t next = 0;
  for (std::size_t k = 0; k < k_p_terms; ++k)
    c.p[k] = form.p[k] ? solved[next++] : 0.0;
  for (std::size_t k = 0; k < k_q_terms; ++k)
    c.q[k] = form.q[k] ? solved[next++] : 0.0;
  return true;
}

// One round for B, over the E1 already fitted. What is fitted is W, the fifth root of B / E1:
// residual W (V + y^2 D) - (1 - x) V - y^2 N, linear in v, u, N and D. An error of W is worth 5 E1
// W^4 of B, and that is weighed by the slope of the display's curve, the mean of its slopes at the
// four reflectances the fit is judged at. `press` reads the worst of the four.
inline bool fit_bias_round(const std::vector<Cell>& cells, const Form& form, u32 round,
                           std::vector<double>& pressed, Coefficients& c) {
  const std::size_t count = taken(form.n) + taken(form.d) + (form.u ? 2 : 1);
  std::vector<std::vector<double>> columns(count + 1, std::vector<double>(cells.size()));
  for (std::size_t i = 0; i < cells.size(); ++i) {
    const Cell& cell = cells[i];
    const double x = cell.n_dot_v;
    const double y = cell.roughness * cell.roughness;
    const Terms<double> t = terms_of(cell.roughness, x);
    const Fitted<double> last = evaluate_unclamped(c, cell.roughness, x);
    const double m = 1.0 - x;
    const double fitted_e1 = std::fmax(last.e1, 1e-3);
    const double w = std::pow(std::fmax(cell.truth.b, 0.0) / fitted_e1, 0.2);
    double denominator = y + x + y * y;
    if (round > 0) {
      if (last.bias_denominator > 0.0) denominator = last.bias_denominator;
      double codes = 0.0;
      for (const double f0 : k_judged_f0) {
        codes = std::fmax(codes, codes_gained_from_sky(f0, cell.truth, last.e1, last.b));
      }
      press(round, cell.truth.b - last.b, codes, pressed[i]);
    }
    double slope = 0.0;
    for (const double f0 : k_judged_f0) {
      const double seen = dielectric_albedo(f0, cell.truth.e1, cell.truth.b);
      // The floor, a hundredth of a code, only keeps the slope a number where B is nothing.
      slope += std::pow(std::fmax(seen, 2e-10), 1.0 / 2.2 - 1.0);
    }
    slope /= static_cast<double>(k_judged_f0_count);
    const double worth = 5.0 * fitted_e1 * w * w * w * w * slope;
    const double weight = pressed[i] * worth / denominator;
    std::size_t column = 0;
    for (std::size_t k = 0; k < k_w_terms; ++k) {
      if (form.n[k]) columns[column++][i] = -weight * y * y * t.w[k];
    }
    for (std::size_t k = 0; k < k_w_terms; ++k) {
      if (form.d[k]) columns[column++][i] = weight * w * y * y * t.w[k];
    }
    columns[column++][i] = weight * x * (w - m);
    if (form.u) columns[column++][i] = weight * std::sqrt(x) * cell.roughness * (w - m);
    columns[column][i] = weight * y * (m - w);
  }
  std::vector<double> solved;
  if (!least_squares(columns, solved)) return false;
  std::size_t next = 0;
  for (std::size_t k = 0; k < k_w_terms; ++k)
    c.n[k] = form.n[k] ? solved[next++] : 0.0;
  for (std::size_t k = 0; k < k_w_terms; ++k)
    c.d[k] = form.d[k] ? solved[next++] : 0.0;
  c.v = solved[next++];
  c.u = form.u ? solved[next] : 0.0;
  return true;
}

// The hemisphere average has no side to keep: no shading reads it (the page, "The average").
inline bool fit_average(Coefficients& c) {
  constexpr u32 k_intervals = 21;
  std::vector<double> roughness(k_intervals + 1);
  std::vector<double> lost(k_intervals + 1);
  for (u32 i = 0; i <= k_intervals; ++i) {
    const double s = static_cast<double>(i) / static_cast<double>(k_intervals);
    roughness[i] = brdf_ref::k_min_roughness + (1.0 - brdf_ref::k_min_roughness) * s;
    lost[i] = 1.0 - integrate_average(roughness[i]);
  }
  c.g[0] = c.g[1] = 0.0;
  for (u32 round = 0; round < k_fit_rounds; ++round) {
    std::vector<std::vector<double>> columns(6, std::vector<double>(k_intervals + 1));
    for (u32 i = 0; i <= k_intervals; ++i) {
      const double r = roughness[i];
      const double y = r * r;
      const double denominator = 1.0 + c.g[0] * r + c.g[1] * y;
      const double weight = 1.0 / ((denominator > 0.0 ? denominator : 1.0) * (1.0 - lost[i]));
      columns[0][i] = weight * y * y;
      columns[1][i] = weight * y * y * r;
      columns[2][i] = weight * y * y * y;
      columns[3][i] = -weight * lost[i] * r;
      columns[4][i] = -weight * lost[i] * y;
      columns[5][i] = weight * lost[i];
    }
    std::vector<double> solved;
    if (!least_squares(columns, solved)) return false;
    for (std::size_t k = 0; k < 3; ++k)
      c.c[k] = solved[k];
    for (std::size_t k = 0; k < 2; ++k)
      c.g[k] = solved[3 + k];
  }
  return true;
}

// The whole fit on `cells`, keeping of all rounds the one that reads best there: the smallest
// larger-of-the-two codes among those under the integral by no more than four fifths of its stated
// error, which leaves a fifth for a grid it was not fitted on, and with no pole. False if no round
// got there; the coefficients are then the last round's, to be read and not used.
inline bool fit_all(const std::vector<Cell>& cells, const Form& form, Coefficients& best) {
  constexpr double k_side = 0.8 * k_integral_error;
  Coefficients c{};
  c.v = 1.0;
  Coefficients best_loss = c;
  std::vector<double> pressed(cells.size(), 1.0);
  double best_codes = std::numeric_limits<double>::infinity();
  bool found = false;
  for (u32 round = 0; round < k_fit_rounds; ++round) {
    if (!fit_loss_round(cells, form, round, pressed, c)) return false;
    const Reading reading = read_fit(c, cells);
    if (reading.under_e1 <= k_side && reading.lights < best_codes && poles_of(c) == 0) {
      best_codes = reading.lights;
      best_loss = c;
      found = true;
    }
  }
  if (found) c = best_loss;
  best = c;
  pressed.assign(cells.size(), 1.0);
  double best_sky = std::numeric_limits<double>::infinity();
  bool found_bias = false;
  for (u32 round = 0; round < k_fit_rounds; ++round) {
    if (!fit_bias_round(cells, form, round, pressed, c)) return false;
    const Reading reading = read_fit(c, cells);
    if (reading.under_b <= k_side && reading.sky < best_sky && poles_of(c) == 0) {
      best_sky = reading.sky;
      best = c;
      found_bias = true;
    }
  }
  if (!found_bias) best = c;
  return fit_average(best) && found && found_bias;
}

}  // namespace engine::energy_fit
