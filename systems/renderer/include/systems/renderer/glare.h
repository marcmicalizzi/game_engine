#pragma once

// **How far a lens spreads a point of light** (roadmap R473; docs/subsystems/renderer.md, "Glare";
// docs/experiments/glare-grounding.md, which has the sources, the figures and the arithmetic). The
// surfaces of a camera's lens scatter a small share of the light that crosses them, and the share
// falls off with the angle by a law with three measured constants. Here are that law, the share of
// a picture's light it moves, and how the share is dealt to a chain of half-size images; no device,
// so a case checks it as arithmetic. The pass that draws it is src/glare_pass.h.
//
// Distances in the picture are **tangents**: a distance on the picture's plane over the plane's
// distance from the eye, which on a sensor is the distance from the source's image over the focal
// length, the coordinate the law was measured in.

#include <core/base/types.h>
#include <core/math/math.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer {

// One surface's scatter for each unit of light that meets it, by the sine of the angle from the
// unscattered ray: `bsdf * 100^slope * (roll^2 + sin^2)^(slope / 2)` a steradian. The three are the
// source's generic set for camera lenses at 550 nm (glare-grounding.md, "The lens").
struct GlareCurve {
  f64 slope = -1.86;   // the fall-off's exponent far from the source
  f64 bsdf = 0.36;     // a steradian: the far slope extended in to 0.01 rad
  f64 roll = 2.04e-3;  // the angle, in radians, inside which the scatter levels off
};

// `integral of 2 t (roll^2 + t^2)^(slope / 2) dt` from 0 to `reach`: the light within `reach` but
// for its constant.
inline f64 glare_span(const GlareCurve& curve, f64 reach) noexcept {
  const f64 q = 0.5 * curve.slope + 1.0;
  const f64 inner = curve.roll * curve.roll;
  const f64 outer = inner + reach * reach;
  if (std::fabs(q) < 1e-9) return std::log(outer / inner);
  return (std::pow(outer, q) - std::pow(inner, q)) / q;
}

// The share of the light meeting one surface that it scatters, over the half space ahead.
inline f64 glare_surface_share(const GlareCurve& curve) noexcept {
  return 3.14159265358979323846 * curve.bsdf * std::pow(100.0, curve.slope) *
         glare_span(curve, 1.0);
}

// The share of a picture's light that a lens of `surfaces` surfaces scatters: what is left after
// each has taken its own.
inline f64 glare_lens_share(const GlareCurve& curve, u32 surfaces) noexcept {
  return 1.0 - std::pow(1.0 - glare_surface_share(curve), static_cast<f64>(surfaces));
}

// Of the scattered light, the share that lands within `reach` of the source.
inline f64 glare_within(const GlareCurve& curve, f64 reach) noexcept {
  return glare_span(curve, std::clamp(reach, 0.0, 1.0)) / glare_span(curve, 1.0);
}

// Of the scattered light, the share a unit of the picture's plane holds at `reach`: the integral of
// this over the plane out to `r` is `glare_within(r)`.
inline f64 glare_density(const GlareCurve& curve, f64 reach) noexcept {
  return std::pow(curve.roll * curve.roll + reach * reach, 0.5 * curve.slope) /
         (3.14159265358979323846 * glare_span(curve, 1.0));
}

// --- the chain ---------------------------------------------------------------------------------

// The most half-size images a view's chain holds. Nine take a 2160-row view down to five rows.
inline constexpr u32 k_glare_max_levels = 9;

// The images a view of this size gets: halved while the short side keeps four texels.
inline u32 glare_levels(u32 width, u32 height) noexcept {
  const u32 side = std::min(width, height);
  u32 levels = 0;
  while (levels < k_glare_max_levels && (side >> (levels + 1)) >= 4)
    ++levels;
  return levels;
}

// How wide a point of the picture comes back from image `level` (1 the first half-size one), in the
// picture's pixels, along one axis: each halving and each doubling takes the four nearest by 1, 3,
// 3, 1 eighths, whose variance is three quarters of the finer image's texel, so the sum over the
// way down and the way up is half of (4^level - 1).
inline f64 glare_sigma(u32 level) noexcept {
  return std::sqrt(0.5 * (std::pow(4.0, static_cast<f64>(level)) - 1.0));
}

// The share of the picture's light each image puts back, image `k` in `share[k - 1]`; what no image
// carries stays where it was.
struct GlarePlan {
  u32 levels = 0;
  f64 share[k_glare_max_levels] = {};
  f64 kept = 1.0;
};

// The law's light dealt to the images by distance: each takes what the law puts between the
// geometric means of its own width and its neighbours'. A run of round spots whose widths double,
// each weighed so, adds up to the law (glare-grounding.md, "The chain against the law"). The light
// the law puts nearer than the first image can say, or farther than the last, is kept at the source
// and never given to an image that would put it at the wrong distance. `pixel` is a pixel's
// tangent.
inline GlarePlan glare_plan(const GlareCurve& curve, u32 surfaces, u32 width, u32 height,
                            f64 pixel) noexcept {
  GlarePlan plan;
  if (!(pixel > 0.0)) return plan;
  plan.levels = glare_levels(width, height);
  const f64 all = glare_lens_share(curve, surfaces);
  const f64 half_step = std::sqrt(2.0);
  for (u32 k = 1; k <= plan.levels; ++k) {
    const f64 own = glare_sigma(k);
    const f64 from = k == 1 ? own / half_step : std::sqrt(glare_sigma(k - 1) * own);
    const f64 to = k == plan.levels ? own * half_step : std::sqrt(own * glare_sigma(k + 1));
    plan.share[k - 1] =
        all * (glare_within(curve, to * pixel) - glare_within(curve, from * pixel));
    plan.kept -= plan.share[k - 1];
  }
  return plan;
}

// A pixel's tangent in a view, from the matrix its rays are made with (`FramePassView::
// clip_to_ray`): the picture's plane at one unit from the eye, whatever way the view is turned and
// however far off its axis its rectangle lies. 0 where the matrix makes no such plane.
inline f64 glare_pixel(const Mat4& clip_to_ray, u32 height) noexcept {
  if (height == 0) return 0.0;
  const auto column = [&](u32 c) {
    return Vec3{clip_to_ray.at(0, c), clip_to_ray.at(1, c), clip_to_ray.at(2, c)};
  };
  const Vec3 up = column(1);  // the ray's change over a unit of clip y
  const Vec3 normal = cross(column(0), up);
  const f32 area = length(normal);
  if (!(area > 0.0f)) return 0.0;
  const f32 plane = std::fabs(dot(column(3), normal)) / area;
  if (!(plane > 0.0f)) return 0.0;
  return 2.0 * static_cast<f64>(length(up)) / static_cast<f64>(plane) / static_cast<f64>(height);
}

// --- what the shader reads -----------------------------------------------------------------------

// One image of a view's chain (glare.slang mirrors it).
struct GlareLevel {
  u32 offset = 0;  // its first texel, in texels from the view's `chain`
  u32 width = 0;
  u32 height = 0;
  f32 share = 0.0f;  // `GlarePlan::share`
};

// One view of a frame as the pass's dispatches read it (glare.slang mirrors it; 192 bytes).
struct GlareView {
  u64 chain = 0;  // the view's texels: a uint2 of three halves each
  u32 x = 0;      // the view's rectangle of the picture
  u32 y = 0;
  u32 width = 0;
  u32 height = 0;
  u32 source = 0;    // the picture's bindless slot: a storage image's with `in_place`, else sampled
  u32 output = 0;    // the image written, a storage slot
  u32 in_place = 1;  // the picture and the output are one image
  u32 levels = 0;
  f32 kept = 1.0f;
  u32 pad = 0;
  GlareLevel level[k_glare_max_levels];
};
static_assert(sizeof(GlareView) == 192, "glare.slang's GlareView");

// Lays a view's images out one after another and says how many texels they take. Sizes round up, so
// an image covers its finer one whatever its size; the last texel of a row then stands for part of
// one, and the shader's weights say so.
inline u32 glare_lay_out(u32 width, u32 height, u32 levels,
                         GlareLevel (&out)[k_glare_max_levels]) noexcept {
  u32 texels = 0;
  for (u32 k = 1; k <= levels; ++k) {
    GlareLevel& level = out[k - 1];
    level.offset = texels;
    level.width = (width + (1u << k) - 1) >> k;
    level.height = (height + (1u << k) - 1) >> k;
    texels += level.width * level.height;
  }
  return texels;
}

}  // namespace engine::renderer
