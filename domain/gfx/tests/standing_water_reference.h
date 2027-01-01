#pragma once

// The double-precision mirror of shaders/standing_water.slang (roadmap W409; terrain.md, "Standing
// water") and a map of a test's own to read: a level whose every point is a function of its place,
// the depth between its points in exact arithmetic, the film's weight and the surface laid by it.
// Change one and the other in the same commit, and say by how much they still agree.

#include "wet_reference.h"

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/standing_water.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace engine::gfx::standing_water_reference {

// A map whose point (gx, gz) of the world's lattice holds `units(gx, gz)` tenths of a millimetre.
// The page `gap` holds no tile.
struct Level {
  i32 tile_x0 = 0;
  i32 tile_z0 = 0;
  u32 tiles_x = 0;
  u32 tiles_z = 0;
  u32 spacing_mm = 0;
  u32 cells = 0;
  u32 gap = k_standing_water_no_tile;
  i32 (*units)(i64 gx, i64 gz) = nullptr;
};

inline Vector<u32> build(const Level& level) {
  StandingWaterParams head;
  head.tile_x0 = level.tile_x0;
  head.tile_z0 = level.tile_z0;
  head.tiles_x = level.tiles_x;
  head.tiles_z = level.tiles_z;
  head.spacing_mm = level.spacing_mm;
  head.cells = level.cells;
  head.tile_words = standing_water_tile_words(level.cells);
  constexpr u32 head_words = sizeof(head) / sizeof(u32);
  const u32 pages = level.tiles_x * level.tiles_z;
  Vector<u32> out;
  out.assign(head_words + pages, k_standing_water_no_tile);
  std::memcpy(out.data(), &head, sizeof(head));
  u32 slot = 0;
  for (u32 t = 0; t < pages; ++t) {
    if (t == level.gap) continue;
    out[head_words + t] = slot++;
    const u32 base = out.size();
    for (u32 w = 0; w < head.tile_words; ++w)
      out.push_back(0u);
    const i64 gx = (static_cast<i64>(level.tile_x0) + t % level.tiles_x) * level.cells;
    const i64 gz = (static_cast<i64>(level.tile_z0) + t / level.tiles_x) * level.cells;
    for (u32 b = 0; b <= level.cells; ++b)
      for (u32 a = 0; a <= level.cells; ++a) {
        const u32 k = b * (level.cells + 1u) + a;
        const u32 bits = static_cast<u32>(level.units(gx + a, gz + b)) & 0xFFFFu;
        out[base + (k >> 1)] |= bits << ((k & 1u) * 16u);
      }
  }
  return out;
}

// The depth at a world place in millimetres; false where the level holds nothing there.
inline bool depth(const Level& level, f64 x_mm, f64 z_mm, f64& depth_m) {
  depth_m = 0.0;
  const f64 s = static_cast<f64>(level.spacing_mm);
  const i64 gx = static_cast<i64>(std::floor(x_mm / s)), gz = static_cast<i64>(std::floor(z_mm / s));
  const auto floor_div = [](i64 a, i64 b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
  const i64 tx = floor_div(gx, level.cells) - level.tile_x0;
  const i64 tz = floor_div(gz, level.cells) - level.tile_z0;
  if (tx < 0 || tz < 0 || tx >= static_cast<i64>(level.tiles_x) ||
      tz >= static_cast<i64>(level.tiles_z))
    return false;
  if (tz * level.tiles_x + tx == static_cast<i64>(level.gap)) return false;
  const f64 fx = (x_mm - static_cast<f64>(gx) * s) / s, fz = (z_mm - static_cast<f64>(gz) * s) / s;
  const auto at = [&](i64 a, i64 b) { return static_cast<f64>(level.units(a, b)) * 1e-4; };
  const f64 d0 = at(gx, gz) + (at(gx + 1, gz) - at(gx, gz)) * fx;
  const f64 d1 = at(gx, gz + 1) + (at(gx + 1, gz + 1) - at(gx, gz + 1)) * fx;
  depth_m = d0 + (d1 - d0) * fz;
  return true;
}

// The film's weight: none to a tenth of a millimetre, whole at two.
inline f64 cover(f64 depth_m) { return std::clamp((depth_m - 1e-4) / (2e-3 - 1e-4), 0.0, 1.0); }

// The surface under a film of weight `c`, with no rings: level in its share, the film's roughness,
// no metal, water's reflectance (`BrdfSurface::specular`: F0 less 0.04, and 1 - F90).
struct Laid {
  f64 normal[3] = {};
  f64 roughness = 0.0;
  f64 metallic = 0.0;
  f64 specular[4] = {};
};
inline Laid lay(const f64 (&normal)[3], f64 roughness, f64 metallic, const f64 (&specular)[4],
                f64 c) {
  Laid out;
  const f64 level[3] = {0.0, 1.0, 0.0};
  f64 sum = 0.0;
  for (u32 k = 0; k < 3; ++k) {
    out.normal[k] = normal[k] + (level[k] - normal[k]) * c;
    sum += out.normal[k] * out.normal[k];
  }
  for (f64& n : out.normal)
    n /= std::sqrt(sum);
  out.roughness = std::min(roughness, 1.0 + (wet_reference::k_film_roughness - 1.0) * c);
  out.metallic = metallic * (1.0 - c);
  for (u32 k = 0; k < 4; ++k) {
    const f64 water = k < 3 ? wet_reference::k_film_f0 - 0.04 : 0.0;
    out.specular[k] = specular[k] + (water - specular[k]) * c;
  }
  return out;
}

}  // namespace engine::gfx::standing_water_reference
