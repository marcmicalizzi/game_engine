#pragma once

// The measure of a sward's hand-offs (roadmap G236; docs/experiments/grass-sward.md, "The steps
// between the sward's levels (G236)"): what a patch of ground looks like one frame before and one
// frame after it changes level, as numbers, so that "jarring" can be compared, tabled and held.
// A small tool of the test's own, no GPU: the colour arithmetic, the step between two captures of
// the same view, and the rate at which a walker sees patches cross a distance.
//
// **The colour difference is CIE 1976 ΔE*ab** (the Euclidean distance in CIELAB), with sRGB's
// primaries and D65 white (IEC 61966-2-1's matrix, the CIE's ε = 216/24389 and κ = 24389/27). A
// mean colour is the mean of linear light over the pixels, converted once: an area is seen as the
// light it sends, not as the mean of its pixels' Lab. ΔE*ab of about 2.3 is the just-noticeable
// difference usually quoted for it (Sharma 2003); it is a measure of colour, not of contrast, so
// coverage and the silhouette are kept as numbers of their own.

#include <core/base/types.h>
#include <systems/renderer/capture.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer::sward_steps {

struct Lab {
  f64 l = 0.0, a = 0.0, b = 0.0;
};

inline f64 srgb_decode(u8 c) noexcept {
  const f64 v = static_cast<f64>(c) / 255.0;
  return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
}

inline f64 lab_f(f64 t) noexcept {
  constexpr f64 e = 216.0 / 24389.0;
  constexpr f64 k = 24389.0 / 27.0;
  return t > e ? std::cbrt(t) : (k * t + 16.0) / 116.0;
}

// Linear sRGB (D65) to CIELAB against D65's white.
inline Lab lab_of_linear(f64 r, f64 g, f64 b) noexcept {
  const f64 x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b;
  const f64 y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
  const f64 z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
  const f64 fx = lab_f(x / 0.95047), fy = lab_f(y), fz = lab_f(z / 1.08883);
  return {116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

inline Lab lab_of_srgb8(const u8* rgb) noexcept {
  return lab_of_linear(srgb_decode(rgb[0]), srgb_decode(rgb[1]), srgb_decode(rgb[2]));
}

inline f64 delta_e76(const Lab& p, const Lab& q) noexcept {
  const f64 dl = p.l - q.l, da = p.a - q.a, db = p.b - q.b;
  return std::sqrt(dl * dl + da * da + db * db);
}

// The step between two captures `a` and `b` of one view, over the pixels whose instance word lies
// in [first, end) in either of them (the **window**: the strip of patches being handed over, as
// either side draws it).
struct Step {
  u32 pixels_a = 0, pixels_b = 0;  // the strip's own pixels on each side
  u32 window = 0;                  // pixels the strip covers on either side
  f64 coverage_ratio = 0.0;        // pixels_b / pixels_a
  f64 de_covered = 0.0;            // ΔE*ab between the means of the strip's own pixels
  f64 de_window = 0.0;  // ΔE*ab between the means of the window (strip or what is behind)
  f64 l_covered_a = 0.0, l_covered_b = 0.0;  // the strip's mean L* on each side
  f64 silhouette_px = 0.0;  // mean over the columns both draw of b's top edge above a's, pixels
  u32 silhouette_columns = 0;
  f64 changed_share = 0.0;  // the window's share whose pixel moves by more than `threshold` ΔE*ab
};

inline Step measure_step(const CapturedFrame& a, const CapturedFrame& b, u32 width, u32 height,
                         u32 first, u32 end, f64 threshold) {
  Step s;
  f64 cov_a[3] = {}, cov_b[3] = {}, win_a[3] = {}, win_b[3] = {};
  u32 changed = 0;
  f64 rise = 0.0;
  for (u32 x = 0; x < width; ++x) {
    i64 top_a = -1, top_b = -1;
    for (u32 y = 0; y < height; ++y) {
      const u32 px = y * width + x;
      const u32 ia = a.ids[px * k_id_words], ib = b.ids[px * k_id_words];
      const bool in_a = ia >= first && ia < end, in_b = ib >= first && ib < end;
      if (in_a && top_a < 0) top_a = y;
      if (in_b && top_b < 0) top_b = y;
      if (!in_a && !in_b) continue;
      ++s.window;
      const u8* ca = &a.color[px * 4];
      const u8* cb = &b.color[px * 4];
      for (u32 c = 0; c < 3; ++c) {
        const f64 la = srgb_decode(ca[c]), lb = srgb_decode(cb[c]);
        win_a[c] += la;
        win_b[c] += lb;
        if (in_a) cov_a[c] += la;
        if (in_b) cov_b[c] += lb;
      }
      s.pixels_a += in_a ? 1u : 0u;
      s.pixels_b += in_b ? 1u : 0u;
      if (delta_e76(lab_of_srgb8(ca), lab_of_srgb8(cb)) > threshold) ++changed;
    }
    if (top_a >= 0 && top_b >= 0) {
      rise += static_cast<f64>(top_a - top_b);
      ++s.silhouette_columns;
    }
  }
  auto mean = [](const f64* sum, u32 n) {
    const f64 k = n > 0 ? 1.0 / static_cast<f64>(n) : 0.0;
    return lab_of_linear(sum[0] * k, sum[1] * k, sum[2] * k);
  };
  const Lab ma = mean(cov_a, s.pixels_a), mb = mean(cov_b, s.pixels_b);
  s.l_covered_a = ma.l;
  s.l_covered_b = mb.l;
  s.de_covered = s.pixels_a > 0 && s.pixels_b > 0 ? delta_e76(ma, mb) : 0.0;
  s.de_window = delta_e76(mean(win_a, s.window), mean(win_b, s.window));
  s.coverage_ratio =
      s.pixels_a > 0 ? static_cast<f64>(s.pixels_b) / static_cast<f64>(s.pixels_a) : 0.0;
  s.silhouette_px = s.silhouette_columns > 0 ? rise / s.silhouette_columns : 0.0;
  s.changed_share = s.window > 0 ? static_cast<f64>(changed) / s.window : 0.0;
  return s;
}

// **How many patches a second change level inside the frame** for a walker going straight ahead
// at `speed` m/s over a lattice of `cell` m patches: the patches whose centre crosses `d` metres
// from the eye, inside `half_fov` radians of the walking direction, counted frame by frame at
// `fps` over `seconds`. The flux it estimates is speed * 2 d sin(half_fov) / cell² (the arc's
// width across the motion), which the tool's own case holds it to.
inline f64 crossings_per_second(f64 d, f64 speed, f64 half_fov, f64 cell, f64 fps, f64 seconds) {
  const i64 reach = static_cast<i64>(std::ceil((d + speed * seconds + 2.0) / cell));
  const u32 frames = static_cast<u32>(fps * seconds);
  const f64 step = speed / fps;
  const f64 cos_half = std::cos(half_fov);
  u64 crossings = 0;
  for (i64 j = -reach; j <= 1; ++j) {
    for (i64 i = -reach; i <= reach; ++i) {
      const f64 x = (static_cast<f64>(i) + 0.5) * cell;
      const f64 z = (static_cast<f64>(j) + 0.5) * cell;
      for (u32 f = 0; f < frames; ++f) {
        const f64 e0 = -step * f, e1 = -step * (f + 1);
        const f64 d0 = std::sqrt(x * x + (z - e0) * (z - e0));
        const f64 d1 = std::sqrt(x * x + (z - e1) * (z - e1));
        if ((d0 > d) == (d1 > d)) continue;
        // In the frame: within half_fov of the walking direction (-z) as seen from the eye.
        if ((e1 - z) / d1 >= cos_half) ++crossings;
      }
    }
  }
  return static_cast<f64>(crossings) / seconds;
}

}  // namespace engine::renderer::sward_steps
