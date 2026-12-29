// **The world's horizon in an indirect highlight** (R539; docs/experiments/highlight-horizon.md,
// "The form in single precision"): the share of what a surface's specular lobe reflects that comes
// from above the horizon, in closed form. No bindings and no entry points, like
// highlight_occlusion.slang: the resolve includes it, and
// `domain/gfx/include/domain/gfx/highlight_horizon.h` is the same arithmetic on the CPU, operation
// for operation.
//
// Near its mirror direction the lobe is a cosine lobe stretched by twice its alpha in the view's
// plane, and by n.v times that across it. Undo the stretch and it is a plain cosine lobe over what
// two planes leave of a sphere: the world's horizon and the surface's own plane. That is a triangle
// of great circles, and what a cosine lobe has over one is an arc a side, each weighed by the
// height of that side's plane. The lobe's axis leans from the mirror towards the normal, and its
// width is held down with it, by two ramps, one in the surface's F0 and one in alpha.
//
// **Not the reference's own lines** (domain/gfx/tests/highlight_horizon_reference.h). Those take
// the planes' angles from cosines and a volume from the root of a difference, which in 32 bits is
// out by a tenth of the light beside a level floor. Here the planes are kept as vectors, and the
// one difference that goes to nothing as the two meet is made once and used by both arcs that
// need it.

#pragma once

#include "brdf.slang"

// The ramp in F0: nothing at the engine's dielectric, 0.04, and whole at 0.2; 1 / 0.16 between.
static const float k_highlight_horizon_f0 = 0.04;
static const float k_highlight_horizon_f0_rise = 6.25;
// The ramp in alpha: whole at 0.25, which is roughness 0.5.
static const float k_highlight_horizon_alpha_rise = 4.0;
// Where two directions are one, as the square of the sine between them.
static const float k_highlight_horizon_one = 1e-14;

// The view and the world's up as the surface sees them. The tangent is the direction along the
// surface towards the eye.
struct HighlightHorizonFrame {
  float n_dot_v;   // at least 0
  float across;    // how long the view is along the surface
  float up_normal; // up's height over the surface
  float up_along;  // up along the tangent
  float up_aside;  // up across the view's plane; the side does not matter, so at least 0
};

// The tangent is taken off the normal twice: beside a view that nearly is the normal the first pass
// leaves rounding as large as what it is after. Its length is measured and is not the root of
// 1 - n.v^2, for the same reason.
HighlightHorizonFrame highlight_horizon_frame(float3 normal, float3 view, float3 up) {
  HighlightHorizonFrame f;
  const float n_dot_v = dot(normal, view);
  const float3 once = view - n_dot_v * normal;
  const float3 along = once - dot(once, normal) * normal;
  f.across = length(along);
  f.up_normal = dot(normal, up);
  if (f.across > 0.0) {
    const float3 tangent = along / f.across;
    f.up_along = dot(up, tangent);
    f.up_aside = abs(dot(up, cross(normal, tangent)));
  } else {
    // The eye is on the normal and every direction along the surface serves: the one under up.
    f.up_along = length(up - f.up_normal * normal);
    f.up_aside = 0.0;
  }
  f.n_dot_v = max(n_dot_v, 0.0);
  return f;
}

// How far the lobe leans and its width is held down, as an alpha: 0 leaves the lobe about its
// mirror, and alpha itself is a cosine lobe about the normal at roughness 1. A coloured surface has
// one answer, by its largest channel.
float highlight_horizon_widening(float3 f0, float alpha) {
  const float largest = max(f0.x, max(f0.y, f0.z));
  const float by_f0 = saturate((largest - k_highlight_horizon_f0) * k_highlight_horizon_f0_rise);
  return alpha * (by_f0 * min(1.0, k_highlight_horizon_alpha_rise * alpha));
}

// The share, 0 to 1. A surface facing up has 1 and one facing down 0, at every roughness and view.
float highlight_horizon_share(HighlightHorizonFrame f, float3 f0, float alpha) {
  const float lean = highlight_horizon_widening(f0, alpha);
  const float keep = 1.0 - lean;
  const float wide = 2.0 * alpha / (1.0 + lean);
  // The leaned axis: its height over the surface, and how far it stands from the normal.
  const float unit = 1.0 / sqrt(keep * keep + lean * lean + 2.0 * lean * keep * f.n_dot_v);
  const float high = (keep * f.n_dot_v + lean) * unit;
  const float off = keep * f.across * unit;
  // The two planes' normals once the stretch is undone, the lobe's axis their z: the world's, and
  // the surface's, which has no y.
  const float px = wide * (high * f.up_along + off * f.up_normal);
  const float py = wide * high * f.up_aside;
  const float pz = high * f.up_normal - off * f.up_along;
  const float qx = wide * off;
  const float qz = high;
  const float pp = px * px + py * py + pz * pz;
  const float qq = qx * qx + qz * qz;
  // What tells the planes apart in the view's plane. It goes to nothing as they meet: made once.
  const float apart = pz * qx - qz * px;
  // Two answers that need no arc, and would ask one of two zeros: up along the lobe's axis, and the
  // two planes one. Each is weighed against the lengths of the vectors in it.
  if (px * px + py * py <= k_highlight_horizon_one * pp) return pz > 0.0 ? 1.0 : 0.0;
  if (apart * apart + py * py * qq <= k_highlight_horizon_one * pp * qq)
    return px * qx + pz * qz > 0.0 ? 1.0 : 0.0;
  const float p = sqrt(pp);
  const float q = sqrt(qq);
  const float p_high = pz / p;
  const float q_high = qz / q;
  // The triangle's three sides. `py` is never under 0, so every arc is from 0 to pi.
  const float on_rim = atan2(py, -px);
  const float on_world = atan2(p * py * qx, px * apart - qz * py * py);
  const float on_surface = atan2(q * py, -apart);
  return saturate((on_rim + p_high * on_world + q_high * on_surface) /
                  (k_brdf_pi * (1.0 + q_high)));
}

// The direction to read the sky in for a lobe that looks along `lobe`: itself, or the horizon under
// it where it looks into the ground. Straight down has no horizon under it and takes any: next to
// none of such a lobe is sky.
float3 highlight_horizon_sky_direction(float3 lobe) {
  if (lobe.y >= 0.0) return lobe;
  const float level = lobe.x * lobe.x + lobe.z * lobe.z;
  if (level <= k_highlight_horizon_one) return float3(1.0, 0.0, 0.0);
  return float3(lobe.x, 0.0, lobe.z) / sqrt(level);
}
