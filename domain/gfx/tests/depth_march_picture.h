#pragma once

// A made-up frame for the depth march's cases (roadmap R462): the reversed depth of a level water
// plane and of upright rectangles standing across the view, each pixel's nearest found in closed
// form along its own line of sight, and the colour of what it holds. The eye is the origin, as a
// frame's is; metres; x to the right, y up, the view along -z and tilted by `down`.

#include <core/math/math.h>
#include <domain/gfx/depth_march.h>

#include <cmath>
#include <vector>

namespace engine::gfx::test_march {

inline constexpr f32 k_near_m = 0.1f;
inline constexpr f32 k_fov_y = 60.0f * 3.14159265f / 180.0f;
inline constexpr u32 k_picture_width = 640;
inline constexpr u32 k_picture_height = 360;

// An upright rectangle at z = -`far_m`, facing the eye.
struct Upright {
  f32 far_m = 0.0f;
  f32 x0 = 0.0f, x1 = 0.0f;
  f32 y0 = 0.0f, y1 = 0.0f;
  u32 colour = 0;
};

inline constexpr u32 k_nothing = 0u;
inline constexpr u32 k_water_colour = 1u;

struct Picture {
  DepthMarchView view;
  std::vector<f32> depth;
  std::vector<u32> colour;
  f32 at(u32 x, u32 y) const { return depth[usize{y} * view.width + x]; }
  u32 colour_at(u32 x, u32 y) const { return colour[usize{y} * view.width + x]; }
};

inline Picture draw_picture(const std::vector<Upright>& things, f32 water_y, f32 down) {
  Picture out;
  const f32 aspect = static_cast<f32>(k_picture_width) / static_cast<f32>(k_picture_height);
  const Vec3 origin{0.0f, 0.0f, 0.0f};
  const Vec3 up{0.0f, 1.0f, 0.0f};
  const Vec3 ahead = normalize(Vec3{0.0f, -down, -1.0f});
  const Vec3 right = normalize(cross(ahead, up));
  const Vec3 above = cross(right, ahead);
  out.view.view_proj =
      perspective_reversed_z(k_fov_y, aspect, k_near_m) * look_at(origin, ahead, up);
  out.view.eye = origin;
  out.view.width = k_picture_width;
  out.view.height = k_picture_height;
  out.depth.assign(usize{k_picture_width} * k_picture_height, 0.0f);
  out.colour.assign(out.depth.size(), k_nothing);
  const f32 half = std::tan(k_fov_y * 0.5f);
  for (u32 y = 0; y < k_picture_height; ++y) {
    for (u32 x = 0; x < k_picture_width; ++x) {
      const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(k_picture_width) * 2.0f - 1.0f;
      const f32 v = 1.0f - (static_cast<f32>(y) + 0.5f) / static_cast<f32>(k_picture_height) * 2.0f;
      // A line of sight whose length along the view is one, so its parameter is the view depth.
      const Vec3 sight = ahead + right * (u * half * aspect) + above * (v * half);
      f32 best = 0.0f;
      u32 colour = k_nothing;
      if (sight.y < 0.0f) {
        best = water_y / sight.y;
        colour = k_water_colour;
      }
      for (const Upright& thing : things) {
        if (!(sight.z < 0.0f)) continue;
        const f32 w = -thing.far_m / sight.z;
        const Vec3 p = sight * w;
        if (p.x < thing.x0 || p.x > thing.x1 || p.y < thing.y0 || p.y > thing.y1) continue;
        if (best > 0.0f && w >= best) continue;
        best = w;
        colour = thing.colour;
      }
      if (!(best > k_near_m)) continue;
      out.depth[usize{y} * k_picture_width + x] = k_near_m / best;
      out.colour[usize{y} * k_picture_width + x] = colour;
    }
  }
  return out;
}

// The view from the eye to the water at (`x`, water, -`away`), mirrored in the level water.
inline Vec3 mirrored(f32 x, f32 water_y, f32 away) {
  const Vec3 seen = normalize(Vec3{x, water_y, -away});
  return Vec3{seen.x, -seen.y, seen.z};
}

}  // namespace engine::gfx::test_march
