#pragma once

// domain/gfx/shaders/detail_map.slang's arithmetic in double (R468; normal-filtering.md, "A second
// set over the first"): the share a footprint draws, the slope of a texel, the mean square of a
// level, and what one mapping draws and hands to the roughness. Change one and the other in the
// same commit. One mapping only: a projection's planes are this three times by their weights.

#include "brdf_reference.h"

#include <cmath>
#include <vector>

namespace engine::detail_ref {

inline double share(double repeats_a_pixel, double start, double end) {
  const double t = brdf_ref::clamp01((repeats_a_pixel - start) / (end - start));
  return 1.0 - t * t * (3.0 - 2.0 * t);
}

inline double level(double repeats_a_pixel, double texels) {
  const double covered = repeats_a_pixel * texels;
  return covered > 1.0 ? std::log2(covered) : 0.0;
}

struct Slope {
  double x = 0;
  double y = 0;
  double square() const { return x * x + y * y; }
};
inline Slope slope(double texel_x, double texel_y, double scale) {
  const double x = texel_x * 2.0 - 1.0;
  const double y = texel_y * 2.0 - 1.0;
  const double z_square = 1.0 - (x * x + y * y);
  const double z = std::sqrt(z_square > 1.0 / 256.0 ? z_square : 1.0 / 256.0);
  return {x * scale / z, y * scale / z};
}

// The mean square at a level, `means[k]` level k's: the shader's `detail_map_level_square`.
inline double level_square(const std::vector<double>& means, double at) {
  const double last = static_cast<double>(means.size() - 1);
  const double held = at < last ? at : last;
  size_t k = static_cast<size_t>(held);
  if (k + 1 >= means.size()) k = means.size() - 2;
  const double rest = 1.0 - (held - static_cast<double>(k));
  return means[k] + (1.0 - rest * rest) * (means[k + 1] - means[k]);
}

struct Laid {
  Slope drawn;      // f s
  double lost = 0;  // f (|s|^2 + M - m) + (1 - f) M - |f s|^2
};
inline Laid lay(double f, Slope s, double finest_square, double read_square) {
  Laid out;
  out.drawn = {f * s.x, f * s.y};
  const double lost = finest_square + f * (s.square() - read_square) - out.drawn.square();
  out.lost = lost > 0 ? lost : 0;
  return out;
}

inline double roughness(double base, double factor, double lost) {
  return brdf_ref::filter_roughness(brdf_ref::clamp01(base * factor), 0.5 * lost);
}

}  // namespace engine::detail_ref
