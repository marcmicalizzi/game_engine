#pragma once

// **What a mixed frame is** (roadmap R226; docs/subsystems/renderer.md, "Drawn-only instances by
// the rasterizer in a traced frame"): a pixel, the maximum of the trace without the drawn-only
// entries and the rasterizer's words for them. The visibility buffer's word is depth, then the
// pair, then the triangle, so over two captures it is the larger of (depth, instance, cluster,
// triangle) in that order: a pair's index rises with its instance and then its cluster.
//
// Shared by the opaque case (raster_drawn_only_tests.cpp) and the alpha-tested one
// (alpha_mask_tests.cpp). Every capture handed in carries ids and depth, at one size.

#include <systems/renderer/capture.h>

#include <doctest/doctest.h>

namespace engine::renderer::drawn_only {

// Whether `a`'s word at a pixel is above `b`'s. A pixel neither covers is equal, so not above.
inline bool word_above(const CapturedFrame& a, const CapturedFrame& b, u32 pixel) {
  if (a.depth[pixel] != b.depth[pixel]) return a.depth[pixel] > b.depth[pixel];
  for (u32 w = 0; w < k_id_words; ++w) {
    const u32 x = a.ids[pixel * k_id_words + w];
    const u32 y = b.ids[pixel * k_id_words + w];
    if (x != y) return x > y;
  }
  return false;
}

// Whether two captures hold the same word at a pixel, depth bits and all.
inline bool same_word(const CapturedFrame& a, const CapturedFrame& b, u32 pixel) {
  return a.depth[pixel] == b.depth[pixel] && !word_above(a, b, pixel) && !word_above(b, a, pixel);
}

struct Composition {
  u32 pixels = 0;
  u32 rasterized = 0;  // the rasterizer's word is the larger
  u32 traced = 0;      // the trace's is
  u32 behind = 0;      // of them, pixels the rasterizer covers behind a traced surface
  u32 wrong = 0;       // pixels of the mixed frame that are not the larger word
};

inline Composition compose(const CapturedFrame& mixed, const CapturedFrame& traced_without,
                           const CapturedFrame& rasterized_alone) {
  Composition out;
  out.pixels = mixed.width * mixed.height;
  REQUIRE(mixed.depth.size() == out.pixels);
  REQUIRE(traced_without.depth.size() == out.pixels);
  REQUIRE(rasterized_alone.depth.size() == out.pixels);
  for (u32 px = 0; px < out.pixels; ++px) {
    const bool raster = word_above(rasterized_alone, traced_without, px);
    const CapturedFrame& expected = raster ? rasterized_alone : traced_without;
    if (raster) {
      ++out.rasterized;
    } else if (traced_without.depth[px] != 0.0f) {
      ++out.traced;
      out.behind += rasterized_alone.depth[px] != 0.0f ? 1u : 0u;
    }
    out.wrong += same_word(mixed, expected, px) ? 0u : 1u;
  }
  return out;
}

}  // namespace engine::renderer::drawn_only
