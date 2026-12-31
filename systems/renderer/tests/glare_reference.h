#pragma once

// shaders/glare.slang in double precision on the CPU, one channel of one view (roadmap R473). What
// the shader keeps in halves is kept here in full, so the two differ by the halves' rounding alone.
// Change one and the other in the same commit.

#include <core/base/types.h>
#include <systems/renderer/glare.h>

#include <algorithm>
#include <cstddef>
#include <vector>

namespace engine::glare_reference {

struct Image {
  i32 width = 0;
  i32 height = 0;
  std::vector<f64> texel;
  f64& at(i32 x, i32 y) {
    return texel[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)];
  }
  f64 at(i32 x, i32 y) const {
    return texel[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x)];
  }
};

inline Image image_of(u32 width, u32 height, f64 value) {
  Image out;
  out.width = static_cast<i32>(width);
  out.height = static_cast<i32>(height);
  out.texel.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), value);
  return out;
}

// `area`.
inline f64 area(f64 extent, i32 i) {
  return i < 0 ? 0.0 : std::clamp(extent - static_cast<f64>(i), 0.0, 1.0);
}

// `halve_weights`.
struct Weights {
  f64 w[4];
};
inline Weights halve_weights(f64 extent, i32 j) {
  const f64 a0 = area(extent, 2 * j - 1);
  const f64 a1 = area(extent, 2 * j);
  const f64 a2 = area(extent, 2 * j + 1);
  const f64 a3 = area(extent, 2 * j + 2);
  const f64 all = a1 + a2;
  return Weights{{0.25 * a1 * a0 / all, (1.0 - 0.25 * a0) * a1 / all, (1.0 - 0.25 * a3) * a2 / all,
                  0.25 * a2 * a3 / all}};
}

// `glare_halve_main`: `fine`'s extent in its own texels is `ex` by `ey`.
inline Image halve(const Image& fine, f64 ex, f64 ey, u32 width, u32 height) {
  Image out = image_of(width, height, 0.0);
  for (i32 y = 0; y < out.height; ++y) {
    const Weights wy = halve_weights(ey, y);
    for (i32 x = 0; x < out.width; ++x) {
      const Weights wx = halve_weights(ex, x);
      f64 sum = 0.0;
      for (i32 j = 0; j < 4; ++j)
        for (i32 i = 0; i < 4; ++i)
          sum += wx.w[i] * wy.w[j] *
                 fine.at(std::clamp(2 * x + i - 1, 0, fine.width - 1),
                         std::clamp(2 * y + j - 1, 0, fine.height - 1));
      out.at(x, y) = sum;
    }
  }
  return out;
}

// `doubled`.
inline f64 doubled(const Image& coarse, f64 ex, f64 ey, i32 x, i32 y) {
  const i32 sx = (x & 1) != 0 ? 1 : -1;
  const i32 sy = (y & 1) != 0 ? 1 : -1;
  const f64 cx = 0.25 * area(ex, x + sx);
  const f64 cy = 0.25 * area(ey, y + sy);
  const i32 ox = x >> 1;
  const i32 oy = y >> 1;
  const i32 nx = std::clamp(ox + sx, 0, coarse.width - 1);
  const i32 ny = std::clamp(oy + sy, 0, coarse.height - 1);
  const f64 row = coarse.at(ox, oy) * (1.0 - cx) + coarse.at(nx, oy) * cx;
  const f64 beside = coarse.at(ox, ny) * (1.0 - cx) + coarse.at(nx, ny) * cx;
  return row * (1.0 - cy) + beside * cy;
}

// The whole pass over one channel.
inline Image spread(const Image& picture, const renderer::GlarePlan& plan) {
  const u32 width = static_cast<u32>(picture.width);
  const u32 height = static_cast<u32>(picture.height);
  const auto extent = [](u32 side, u32 level) {
    return static_cast<f64>(side) / static_cast<f64>(1u << level);
  };
  renderer::GlareLevel layout[renderer::k_glare_max_levels];
  (void)renderer::glare_lay_out(width, height, plan.levels, layout);
  std::vector<Image> level(plan.levels);
  for (u32 k = 1; k <= plan.levels; ++k)
    level[k - 1] = halve(k == 1 ? picture : level[k - 2], extent(width, k - 1),
                         extent(height, k - 1), layout[k - 1].width, layout[k - 1].height);
  for (u32 k = plan.levels; k >= 1; --k) {
    Image& own = level[k - 1];
    for (i32 y = 0; y < own.height; ++y)
      for (i32 x = 0; x < own.width; ++x) {
        own.at(x, y) *= plan.share[k - 1];
        if (k < plan.levels)
          own.at(x, y) += doubled(level[k], extent(width, k), extent(height, k), x, y);
      }
  }
  Image out = picture;
  for (i32 y = 0; y < out.height; ++y)
    for (i32 x = 0; x < out.width; ++x) {
      out.at(x, y) *= plan.kept;
      if (plan.levels != 0)
        out.at(x, y) += doubled(level[0], extent(width, 0), extent(height, 0), x, y);
    }
  return out;
}

inline f64 total(const Image& image) {
  f64 sum = 0.0;
  for (const f64 v : image.texel)
    sum += v;
  return sum;
}

}  // namespace engine::glare_reference
