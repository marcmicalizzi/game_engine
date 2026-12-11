#include <systems/water_live/tile_bodies.h>

#include <algorithm>
#include <cmath>

namespace engine::water_live {
namespace {

// A world coordinate's index on the grid of `cell` cells (corners lie on it; W252's check).
i64 cell_index(f64 m, f64 cell) noexcept { return static_cast<i64>(std::llround(m / cell)); }

// The cell's place within its tile along one axis, the way `TiledArea` puts the area's corner in
// its first tile: the tiles are on the world's grid of cells.
i64 within_tile(i64 index) noexcept {
  const i64 t = static_cast<i64>(k_tile_cells);
  return ((index % t) + t) % t;
}

}  // namespace

bool TileBodies::create(const TiledArea& area, const DomainDesc& desc,
                        std::span<const TileBodyGrid> bodies, std::string* error) {
  const u32 count = area.tile_count();
  if (count == 0) {
    if (error != nullptr) *error = "a tile's body: the area has no tile";
    return false;
  }
  nx_ = desc.grid.nx;
  ny_ = desc.grid.ny;
  const f64 cell = static_cast<f64>(desc.grid.cell_m);
  const i64 cx = cell_index(desc.grid.origin.x, cell);
  const i64 cz = cell_index(desc.grid.origin.z, cell);
  const i64 off_x = within_tile(cx);
  const i64 off_y = within_tile(cz);
  squares_.clear();
  squares_.resize(count, TileSquare{});
  body_of_.clear();
  body_of_.resize(count, ~0u);
  drawn_.clear();
  drawn_.resize(count, u8{0});
  tile_of_.clear();
  tile_of_.resize(static_cast<u32>(bodies.size()), ~0u);
  bodied_ = 0;
  drawn_count_ = 0;
  most_drawn_ = 0;
  appeared_ = 0;
  left_ = 0;
  const f64 datum = desc.grid.origin.y;
  const u32 tiles_x = area.tiles_x();
  for (u32 t = 0; t < count; ++t) {
    TileSquare& s = squares_[t];
    s.x0 = static_cast<i64>(t % tiles_x) * k_tile_cells - off_x;
    s.y0 = static_cast<i64>(t / tiles_x) * k_tile_cells - off_y;
    // The levels the baked answer stands at over the tile's wet cells (its bounds' reach).
    const TileRect r = area.rect(t);
    s.level_min_m = datum;
    s.level_max_m = datum;
    for (u32 y = r.y0; y < r.y0 + r.ny; ++y) {
      for (u32 x = r.x0; x < r.x0 + r.nx; ++x) {
        const u32 i = y * nx_ + x;
        if (!(desc.depth_m[i] > 0.0)) continue;
        const f64 level = datum + desc.bed_m[i] + desc.depth_m[i];
        if (!s.wet) {
          s.level_min_m = level;
          s.level_max_m = level;
          s.wet = true;
        }
        s.level_min_m = std::min(s.level_min_m, level);
        s.level_max_m = std::max(s.level_max_m, level);
      }
    }
  }
  // A body is a tile's when its grid is the tile's square: the area's cell, a tile a side, its
  // corner on the square's corner and its height the datum.
  for (u32 b = 0; b < static_cast<u32>(bodies.size()); ++b) {
    const TileBodyGrid& g = bodies[b];
    if (g.nx != k_tile_cells || g.nz != k_tile_cells) continue;
    if (std::fabs(static_cast<f64>(g.cell_m) - cell) > 1e-9) continue;
    if (std::fabs(g.corner.y - datum) > 1e-6) continue;
    const f64 fx = g.corner.x / cell - static_cast<f64>(cx);
    const f64 fz = g.corner.z / cell - static_cast<f64>(cz);
    const i64 bx = static_cast<i64>(std::llround(fx));
    const i64 bz = static_cast<i64>(std::llround(fz));
    if (std::fabs(fx - static_cast<f64>(bx)) > 1e-6 || std::fabs(fz - static_cast<f64>(bz)) > 1e-6)
      continue;
    for (u32 t = 0; t < count; ++t) {
      if (squares_[t].x0 != bx || squares_[t].y0 != bz) continue;
      if (body_of_[t] != ~0u) {
        if (error != nullptr)
          *error = "a tile's body: two grid bodies (" + std::to_string(body_of_[t]) + " and " +
                   std::to_string(b) + ") stand on tile " + std::to_string(t) + "'s square";
        return false;
      }
      body_of_[t] = b;
      tile_of_[b] = t;
      ++bodied_;
      break;
    }
  }
  return true;
}

void TileBodies::place(const TiledArea& area) noexcept {
  u32 shown = 0;
  for (u32 t = 0; t < tiles(); ++t) {
    const bool want = body_of_[t] != ~0u && area.awake(t);
    if (want && drawn_[t] == 0) ++appeared_;
    if (!want && drawn_[t] != 0) ++left_;
    drawn_[t] = want ? u8{1} : u8{0};
    shown += want ? 1u : 0u;
  }
  drawn_count_ = shown;
  most_drawn_ = std::max(most_drawn_, shown);
}

void TileBodies::depths(const TiledArea& area, u32 tile, std::span<f32> out) const noexcept {
  const TileSquare& s = squares_[tile];
  for (u32 j = 0; j < k_tile_cells; ++j) {
    for (u32 i = 0; i < k_tile_cells; ++i) {
      const i64 x = s.x0 + i;
      const i64 y = s.y0 + j;
      const bool inside = x >= 0 && y >= 0 && x < i64{nx_} && y < i64{ny_};
      out[j * k_tile_cells + i] =
          inside ? static_cast<f32>(area.depth(static_cast<u32>(x), static_cast<u32>(y))) : 0.0f;
    }
  }
}

void TileBodies::beds(const DomainDesc& desc, u32 tile, std::span<f32> out) const noexcept {
  const TileSquare& s = squares_[tile];
  for (u32 j = 0; j < k_tile_cells; ++j) {
    for (u32 i = 0; i < k_tile_cells; ++i) {
      const i64 x = s.x0 + i;
      const i64 y = s.y0 + j;
      const bool inside = x >= 0 && y >= 0 && x < i64{nx_} && y < i64{ny_};
      out[j * k_tile_cells + i] =
          inside ? static_cast<f32>(desc.bed_m[static_cast<u32>(y) * nx_ + static_cast<u32>(x)])
                 : 0.0f;
    }
  }
}

}  // namespace engine::water_live
