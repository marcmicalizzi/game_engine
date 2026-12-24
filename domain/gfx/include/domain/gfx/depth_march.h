#pragma once

// **A ray marched through the frame's own depth, on the CPU** (roadmap R462; docs/experiments/
// depth-march-grounding.md; docs/subsystems/water.md, "Reflections without rays"):
// shaders/depth_march.slang operation for operation in f32, over any depth a caller can read, and
// the word of the resolve's constant that turns the water's march on. What is met, what is refused
// and why stand in the shader; change the two in one commit. `gfx: the depth march on a card is its
// mirror's` holds one to the other on a device.

#include <core/base/types.h>
#include <core/math/math.h>

#include <algorithm>
#include <cmath>

namespace engine::gfx {

// The specialization constant water_march.slang's `k_water_march` is, declared by the water modules
// of the resolve that trace no rays: 0, the module's default, reflects the sky alone and compiles
// no march; else the steps in the low byte and the thickness in centimetres above it
// (`pack_water_march`). Set only with `renderer.water.march_steps` above 0, on the pipelines of a
// scene with water whose resolve traces nothing, so a pipeline made without it is the one made
// before R462.
inline constexpr u32 k_spec_water_march = 462u;
inline constexpr u32 k_water_march_max_steps = 255u;
inline constexpr u32 k_water_march_max_thickness_cm = 65535u;

// The constant's word: 0 for no steps, whatever the thickness.
inline constexpr u32 pack_water_march(u32 steps, f32 thickness_m) noexcept {
  if (steps == 0u) return 0u;
  const u32 count = steps > k_water_march_max_steps ? k_water_march_max_steps : steps;
  const f32 cm = thickness_m * 100.0f + 0.5f;
  const u32 whole = !(cm >= 1.0f) ? 0u
                    : cm >= static_cast<f32>(k_water_march_max_thickness_cm)
                        ? k_water_march_max_thickness_cm
                        : static_cast<u32>(cm);
  return count | (whole << 8u);
}

inline constexpr u32 k_depth_march_halvings = 14u;
inline constexpr f32 k_depth_march_border = 0.1f;

// The view the depth was drawn with: `eye` is the point its translation was made from, zero for the
// renderer's own views.
struct DepthMarchView {
  Mat4 view_proj;
  Vec3 eye;
  u32 width = 0;
  u32 height = 0;
};

struct DepthMarchHit {
  u32 x = 0;
  u32 y = 0;
  f32 t = 0.0f;
  f32 walk_m = 0.0f;
  f32 reach_m = 0.0f;
  f32 belief = 0.0f;
};

namespace depth_march_detail {

inline f32 mix(f32 a, f32 b, f32 at) noexcept { return a + (b - a) * at; }
inline f32 unit(f32 v) noexcept { return std::min(std::max(v, 0.0f), 1.0f); }
inline u32 texel(f32 at, u32 extent) noexcept {
  return std::min(static_cast<u32>(std::max(at, 0.0f)), extent - 1u);
}

}  // namespace depth_march_detail

inline f32 depth_march_border_belief(u32 x, u32 y, u32 width, u32 height) noexcept {
  const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(width);
  const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(height);
  const f32 side = std::min(std::min(u, 1.0f - u), std::min(v, 1.0f - v));
  return depth_march_detail::unit(side / k_depth_march_border);
}

inline f32 depth_march_facing(Vec3 normal, Vec3 direction, f32 reach_m, f32 pixel_m) noexcept {
  return depth_march_detail::unit(-dot(normal, direction) * reach_m / std::max(pixel_m, 1e-12f));
}

// `depth_at(x, y)` is the pixel's reversed depth, larger nearer and 0 nothing.
template <typename DepthAt>
bool depth_march(const DepthMarchView& view, Vec3 origin, Vec3 direction, f32 reach, u32 steps,
                 f32 thickness, const DepthAt& depth_at, DepthMarchHit& hit) noexcept {
  using depth_march_detail::mix;
  using depth_march_detail::texel;
  hit = DepthMarchHit{};
  if (steps == 0u || view.width == 0u || view.height == 0u) return false;
  const Mat4& m = view.view_proj;
  const Vec4 h0 = m * Vec4{origin.x, origin.y, origin.z, 1.0f};
  const Vec4 hd = m * Vec4{direction.x, direction.y, direction.z, 0.0f};
  f32 t_end = reach;
  const f32 from[5] = {h0.w - h0.x, h0.w + h0.x, h0.w - h0.y, h0.w + h0.y, h0.w - h0.z};
  const f32 by[5] = {hd.w - hd.x, hd.w + hd.x, hd.w - hd.y, hd.w + hd.y, hd.w - hd.z};
  for (u32 i = 0; i < 5; ++i) {
    if (!(from[i] > 0.0f)) return false;
    if (by[i] < 0.0f) t_end = std::min(t_end, from[i] / -by[i]);
  }
  const Vec3 row0{m.at(0, 0), m.at(0, 1), m.at(0, 2)};
  const Vec3 row1{m.at(1, 0), m.at(1, 1), m.at(1, 2)};
  const f32 half_pixel = std::fabs(row0.y) / (dot(row0, row0) * static_cast<f32>(view.width)) +
                         std::fabs(row1.y) / (dot(row1, row1) * static_cast<f32>(view.height));
  const f32 climb = direction.y - half_pixel * hd.w;
  if (!(climb > 0.0f)) return false;
  const f32 t_start = half_pixel * h0.w / climb;
  if (!(t_start < t_end)) return false;
  const Vec4 h1 = h0 + hd * t_end;
  if (!(h0.w > 0.0f) || !(h1.w > 0.0f)) return false;
  const f32 k0 = 1.0f / h0.w;
  const f32 k1 = 1.0f / h1.w;
  const f32 half_w = 0.5f * static_cast<f32>(view.width);
  const f32 half_h = 0.5f * static_cast<f32>(view.height);
  const f32 x0 = (1.0f + h0.x * k0) * half_w;
  const f32 y0 = (1.0f - h0.y * k0) * half_h;
  const f32 x1 = (1.0f + h1.x * k1) * half_w;
  const f32 y1 = (1.0f - h1.y * k1) * half_h;
  const f32 z0 = h0.z * k0;
  const f32 z1 = h1.z * k1;
  const f32 pixels = std::max(std::fabs(x1 - x0), std::fabs(y1 - y0));
  if (!(pixels >= 1.0f)) return false;
  const f32 clear = t_start * k0 / ((t_end - t_start) * k1 + t_start * k0);
  const u32 count = std::min(steps, std::max(static_cast<u32>((1.0f - clear) * pixels), 1u));
  const Vec3 forward{m.at(3, 0), m.at(3, 1), m.at(3, 2)};
  const Vec3 depth_row{m.at(2, 0), m.at(2, 1), m.at(2, 2)};
  const f32 a = dot(depth_row, forward) / std::max(dot(forward, forward), 1e-12f);
  const f32 b = (dot(depth_row, view.eye) + m.at(2, 3)) - a * (dot(forward, view.eye) + m.at(3, 3));
  const auto scene_at = [&](f32 at) {
    return depth_at(texel(mix(x0, x1, at), view.width), texel(mix(y0, y1, at), view.height));
  };

  bool in_front = true;
  f32 before = clear;
  for (u32 step = 1; step <= count; ++step) {
    const f32 at = mix(clear, 1.0f, static_cast<f32>(step) / static_cast<f32>(count));
    const bool behind = scene_at(at) > mix(z0, z1, at);
    if (behind && in_front) {
      f32 lo = before;
      f32 hi = at;
      for (u32 halving = 0; halving < k_depth_march_halvings; ++halving) {
        if (!((hi - lo) * pixels > 1.0f)) break;
        const f32 middle = 0.5f * (lo + hi);
        if (scene_at(middle) > mix(z0, z1, middle)) {
          hi = middle;
        } else {
          lo = middle;
        }
      }
      const f32 w_ray = 1.0f / mix(k0, k1, hi);
      const f32 w_before = 1.0f / mix(k0, k1, std::max(hi - 1.0f / pixels, 0.0f));
      const f32 w_scene = b / std::max(scene_at(hi) - a, 1e-30f);
      const f32 walk = std::fabs(w_ray - w_before);
      const f32 reach_m = 2.0f * walk + thickness;
      const f32 gap = w_ray - w_scene;
      if (gap < reach_m) {
        hit.x = texel(mix(x0, x1, hi), view.width);
        hit.y = texel(mix(y0, y1, hi), view.height);
        hit.t = t_end * hi * k1 / ((1.0f - hi) * k0 + hi * k1);
        hit.walk_m = walk;
        hit.reach_m = reach_m;
        hit.belief =
            depth_march_detail::unit((reach_m - gap) / std::max(reach_m - walk, 1e-12f)) *
            depth_march_border_belief(hit.x, hit.y, view.width, view.height);
        return hit.belief > 0.0f;
      }
    }
    in_front = !behind;
    before = at;
  }
  return false;
}

}  // namespace engine::gfx
