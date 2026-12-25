#pragma once

// A generated winding channel and the tributary that joins it (roadmap W435;
// docs/experiments/water-step-on-the-card.md, "A river's worth of tiles"): the reach
// bench/water_live_reach_bench.cpp steps, and the one tests/winding_reach_tests.cpp holds without a
// device. Two rows of tiles along world x, one whole meander every four tiles, so a longer reach is
// more of the same water and not another shape.
//
// The wet cells are the nearest ones to the two centrelines, counted out to the share asked for, so
// the share is exact and not a width's rounding. Every dry cell is a bank a metre over the water,
// which nothing here can top: the share can fall at the open ends and nowhere rise.

#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/tiles.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace engine::water_live_test {

inline constexpr u32 k_winding_tiles_y = 2;
inline constexpr u32 k_winding_meander_tiles = 4;  // tiles a wavelength
inline constexpr f64 k_winding_cell_m = 0.25;
inline constexpr f64 k_winding_manning = 0.04;
inline constexpr f64 k_winding_fall_x = 0.002;  // the surface's fall to the east, and to the south
inline constexpr f64 k_winding_fall_y = 0.001;
inline constexpr f64 k_winding_deepest_m = 0.6;  // on a centreline; a quarter of it at the bank
inline constexpr f64 k_winding_bank_m = 1.0;

struct WindingReach {
  u32 tiles = 0;
  water_state::Config config;
  std::vector<f64> bed, manning, h, hu, hv;
  usize wet_cells = 0;
  usize inlet = 0;  // the main channel's cell on the west side
  usize head = 0;   // the tributary's on the north side
};

/// `tiles` is a multiple of 8 (whole meanders); `percent` of the cells hold water, 1 to 100.
inline WindingReach winding_reach(u32 tiles, u32 percent) {
  WindingReach r;
  r.tiles = tiles;
  const u32 nx = tiles / k_winding_tiles_y * water_live::k_tile_cells;
  const u32 ny = k_winding_tiles_y * water_live::k_tile_cells;
  const usize cells = usize{nx} * ny;
  r.config.nx = nx;
  r.config.ny = ny;
  r.config.cell_m = k_winding_cell_m;
  // The channel runs out of three sides; the south one is a wall.
  r.config.edges.west = water_state::Edge::open;
  r.config.edges.east = water_state::Edge::open;
  r.config.edges.north = water_state::Edge::open;

  constexpr f64 turn = 6.283185307179586;  // 2 pi
  const u32 wave_cells = k_winding_meander_tiles * water_live::k_tile_cells;
  const f64 wave = static_cast<f64>(wave_cells);
  const f64 swing = 0.22 * static_cast<f64>(ny);
  const f64 axis = 0.5 * static_cast<f64>(ny - 1);
  // The tributary meets the main channel where that stands farthest south, three quarters along the
  // meander at the reach's middle, and comes down from the north side.
  const f64 join_x = static_cast<f64>(nx / (2 * wave_cells) * wave_cells) + 0.75 * wave;
  const f64 join_y = axis - swing;
  const f64 side_swing = 12.0;
  const f64 side_wave = static_cast<f64>(ny);
  const auto main_y = [&](f64 x) { return axis + swing * std::sin(turn * x / wave); };
  const auto side_x = [&](f64 y) {
    return join_x + side_swing * std::sin(turn * (y - join_y) / side_wave);
  };

  // Each cell's distance to its nearer centreline, to first order (the offset along one axis over
  // the line's own stretch), and that line's direction downstream.
  std::vector<f64> away(cells), along_x(cells), along_y(cells), slope(cells);
  for (u32 y = 0; y < ny; ++y) {
    for (u32 x = 0; x < nx; ++x) {
      const usize i = usize{y} * nx + x;
      const f64 fx = static_cast<f64>(x);
      const f64 fy = static_cast<f64>(y);
      const f64 rise = swing * turn / wave * std::cos(turn * fx / wave);
      const f64 stretch = std::sqrt(1.0 + rise * rise);
      away[i] = std::fabs(fy - main_y(fx)) / stretch;
      along_x[i] = 1.0 / stretch;
      along_y[i] = rise / stretch;
      slope[i] = k_winding_fall_x;
      if (fy < join_y) continue;
      const f64 run = side_swing * turn / side_wave * std::cos(turn * (fy - join_y) / side_wave);
      const f64 side_stretch = std::sqrt(1.0 + run * run);
      const f64 side = std::fabs(fx - side_x(fy)) / side_stretch;
      if (side >= away[i]) continue;
      away[i] = side;
      along_x[i] = -run / side_stretch;
      along_y[i] = -1.0 / side_stretch;
      slope[i] = k_winding_fall_y;
    }
  }

  // The nearest cells, counted out; a tie goes to the lower index.
  r.wet_cells = std::max(cells * percent / 100, usize{1});
  std::vector<u32> order(cells);
  for (usize i = 0; i < cells; ++i)
    order[i] = static_cast<u32>(i);
  if (r.wet_cells < cells)
    std::nth_element(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(r.wet_cells),
                     order.end(), [&](u32 a, u32 b) {
                       return away[a] != away[b] ? away[a] < away[b] : a < b;
                     });
  f64 half_width = 0.0;
  for (usize k = 0; k < r.wet_cells; ++k)
    half_width = std::max(half_width, away[order[k]]);
  if (!(half_width > 0.0)) half_width = 1.0;

  r.bed.resize(cells);
  r.manning.assign(cells, k_winding_manning);
  r.h.assign(cells, 0.0);
  r.hu.assign(cells, 0.0);
  r.hv.assign(cells, 0.0);
  const auto surface = [&](usize i) {
    const f64 from_east = static_cast<f64>(nx - 1 - static_cast<u32>(i % nx));
    const f64 from_south = static_cast<f64>(i / nx);
    return (k_winding_fall_x * from_east + k_winding_fall_y * from_south) * k_winding_cell_m;
  };
  for (usize i = 0; i < cells; ++i)
    r.bed[i] = surface(i) + k_winding_bank_m;
  for (usize k = 0; k < r.wet_cells; ++k) {
    const usize i = order[k];
    const f64 t = away[i] / half_width;
    const f64 h = k_winding_deepest_m * (1.0 - 0.75 * t * t);
    // Manning's speed at that depth and the line's own fall, a wide channel's.
    const f64 speed = std::cbrt(h * h) * std::sqrt(slope[i]) / k_winding_manning;
    r.bed[i] = surface(i) - h;
    r.h[i] = h;
    r.hu[i] = h * speed * along_x[i];
    r.hv[i] = h * speed * along_y[i];
  }
  r.inlet = usize{static_cast<u32>(std::lround(main_y(0.0)))} * nx;
  r.head = usize{ny - 1} * nx +
           static_cast<u32>(std::lround(side_x(static_cast<f64>(ny - 1))));
  return r;
}

/// The same reach as a tiled area's, its corner on the world's grid of tiles.
inline water_live::DomainDesc winding_domain(const WindingReach& r) {
  water_live::DomainDesc d;
  d.name = "winding reach";
  d.live = true;
  d.grid.nx = r.config.nx;
  d.grid.ny = r.config.ny;
  d.grid.cell_m = static_cast<f32>(r.config.cell_m);
  d.manning = k_winding_manning;
  d.edges = r.config.edges;
  d.bed_m.assign(r.bed.begin(), r.bed.end());
  d.depth_m.assign(r.h.begin(), r.h.end());
  d.hu_m2s.assign(r.hu.begin(), r.hu.end());
  d.hv_m2s.assign(r.hv.begin(), r.hv.end());
  return d;
}

}  // namespace engine::water_live_test
