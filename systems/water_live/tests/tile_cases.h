#pragma once

// What the cases of the tiles' table share, with a card (device_tiles_tests.cpp) and without one
// (tile_table_tests.cpp): roadmap W253; docs/experiments/water-tiles.md, "The card's table".

#include <core/base/types.h>
#include <systems/water_live/tile_table.h>
#include <systems/water_live/tiles.h>

#include <span>
#include <vector>

namespace engine::water_live_test {

/// A flat floor of `nx` x `ny` cells of 0.25 m with its corner at world cell (cx, cz), walls all
/// round, Manning's n 0.03, `depth` of water at rest.
inline water_live::DomainDesc tile_floor(u32 nx, u32 ny, i32 cx, i32 cz, f64 depth) {
  water_live::DomainDesc d;
  d.name = "tiles";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{cx * 0.25, 0.0, cz * 0.25};
  d.manning = 0.03;
  d.bed_m.assign(nx * ny, 0.0);
  d.depth_m.assign(nx * ny, depth);
  return d;
}

/// The reference's three planes of a tile in single precision, a row `k_tile_cells` long.
inline void lay_live(const water_live::TiledArea& reference, u32 tile, std::span<f32> planes) {
  const water_live::TileRect r = reference.rect(tile);
  for (u32 y = 0; y < r.ny; ++y) {
    for (u32 x = 0; x < r.nx; ++x) {
      const u32 k = y * water_live::k_tile_cells + x;
      planes[k] = static_cast<f32>(reference.depth(r.x0 + x, r.y0 + y));
      planes[water_live::k_page_plane + k] =
          static_cast<f32>(reference.momentum_x(r.x0 + x, r.y0 + y));
      planes[2 * water_live::k_page_plane + k] =
          static_cast<f32>(reference.momentum_y(r.x0 + x, r.y0 + y));
    }
  }
}

/// A page as the card would hold it: the domain's inputs and the reference's state now.
inline std::vector<f32> reference_page(const water_live::DomainDesc& d,
                                       const water_live::TiledArea& reference, u32 tile) {
  std::vector<f32> page(water_live::k_tile_page_bytes / sizeof(f32), 0.0f);
  const std::span<f32> all(page);
  water_live::lay_tile_inputs(
      d, reference.rect(tile),
      all.subspan(water_live::k_page_bed, 3 * usize{water_live::k_page_plane}),
      all.subspan(water_live::k_page_baked, 3 * usize{water_live::k_page_plane}));
  lay_live(reference, tile, all.first(3 * usize{water_live::k_page_plane}));
  return page;
}

}  // namespace engine::water_live_test
