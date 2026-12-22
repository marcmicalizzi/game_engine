// Micro-benchmarks for the wind field's reference (docs/subsystems/wind_field.md, "What it costs";
// plan 11 §11.8). The design's budget is a 256 m city tile's sixteen directions in under a second
// of one worker (docs/experiments/wind-field-proposal.md, "Where it is built").
#include <domain/wind_field/wind_field.h>
#include <foundation/bench/bench.h>

#include <cmath>

using namespace engine;
using namespace engine::wind_field;

// One direction of what a 256 m city tile's build solves (the design page, "Where it is built"):
// the tile turned into a wind blowing to 0.3 rad, plus its apron, five heights of the tallest
// building upwind (150 m) and three across each side (90 m), 30 m downwind, to twice the roofs'
// height (60 m); 30 m towers 30 m square on a 60 m grid over the tile and the apron alike (the
// city goes on). The grid covers the turned tile (320 m each way) and the apron: 500 m square.
// The argument is the cell size in centimetres.
static void tile_direction(bench::State& state, bool multigrid) {
  const f64 cell = static_cast<f64>(state.arg()) / 100.0;
  const SectorTo to = sector_to(1);  // 22.5 degrees: a sector's own turn (it was 0.3 rad)
  const f64 ex_x = to.x, ex_z = to.z, ez_x = -ex_z, ez_z = ex_x;
  const f64 turned = 256.0 * (ex_x + ex_z);  // the tile's extent along either of the wind's axes
  const f64 up = 0.5 * turned + 150.0, down = 0.5 * turned + 30.0, side = 0.5 * turned + 90.0;
  const f64 origin_x = 128.0 - up * ex_x - side * ez_x;
  const f64 origin_z = 128.0 - up * ex_z - side * ez_z;
  Box towers[256];
  u32 count = 0;
  for (i32 a = -6; a < 10; ++a)
    for (i32 b = -6; b < 10; ++b) {
      const f64 x = 68.0 + 60.0 * static_cast<f64>(a), z = 68.0 + 60.0 * static_cast<f64>(b);
      const f64 px = (x - origin_x) * ex_x + (z - origin_z) * ex_z;
      const f64 pz = (x - origin_x) * ez_x + (z - origin_z) * ez_z;
      if (px < 0.0 || pz < 0.0 || px > up + down || pz > 2.0 * side) continue;
      towers[count++] = Box{x, z, 15.0, 15.0, 30.0};
    }
  BlockDesc desc;
  desc.boxes = towers;
  desc.box_count = count;
  desc.cell_m = cell;
  desc.cell_y_m = cell;
  desc.nx = static_cast<u32>(std::ceil((up + down) / cell));
  desc.nz = static_cast<u32>(std::ceil(2.0 * side / cell));
  desc.ny = static_cast<u32>(std::ceil(60.0 / cell));
  desc.origin_x = origin_x;
  desc.origin_z = origin_z;
  desc.sector = 1;
  desc.multigrid = multigrid;
  BlockField field;
  while (state.keep_running()) {
    build_block_field(desc, field);
    bench::keep(field.divergence_after + static_cast<f64>(field.iterations));
  }
  state.set_items(static_cast<u64>(desc.nx) * desc.ny * desc.nz);
}
ENGINE_BENCH_ARGS(wind_field_tile, "wind_field.tile_direction", 800, 400) {
  tile_direction(state, false);
}
ENGINE_BENCH_ARGS(wind_field_tile_multigrid, "wind_field.tile_direction_multigrid", 800, 400) {
  tile_direction(state, true);
}

// **A tall grid by each solve** (W298; wind_field.md, "The solve by multigrid"): a tower 134 m high
// among nine of 20 to 44 m, under 2.5 of its height at a city tile's cells, 4 m across and 2 m up:
// 170 layers, the shape a core tile's sector grids have (up to 340 layers, some 140 cells across)
// at a size a bench can repeat (20 layers in the smoke run). The argument is the cells across, each
// way.
static void tower_direction(bench::State& state, bool multigrid) {
  const u32 n = static_cast<u32>(state.arg());
  const f64 middle = 2.0 * static_cast<f64>(n);
  Box boxes[9];
  for (u32 b = 0; b < 9; ++b)
    boxes[b] = Box{middle + 44.0 * (static_cast<f64>(b % 3) - 1.0),
                   middle + 44.0 * (static_cast<f64>(b / 3) - 1.0),
                   10.0,
                   12.0,
                   b == 4 ? 134.0 : 20.0 + 3.0 * static_cast<f64>(b)};
  BlockDesc desc;
  desc.boxes = boxes;
  desc.box_count = 9;
  desc.cell_m = 4.0;
  desc.cell_y_m = 2.0;
  desc.nx = desc.nz = n;
  desc.ny = bench::smoke_mode() ? 20u : 170u;
  desc.z0_m = 1.0;
  desc.multigrid = multigrid;
  BlockField field;
  while (state.keep_running()) {
    build_block_field(desc, field);
    bench::keep(field.divergence_after + static_cast<f64>(field.iterations));
  }
  state.set_items(static_cast<u64>(desc.nx) * desc.ny * desc.nz);
}
ENGINE_BENCH_ARGS(wind_field_tower, "wind_field.tower_direction", 48, 96) {
  tower_direction(state, false);
}
ENGINE_BENCH_ARGS(wind_field_tower_multigrid, "wind_field.tower_direction_multigrid", 48, 96) {
  tower_direction(state, true);
}

// The terrain's shelter index over a square kilometre at 8 m cells, sixteen directions, a 300 m
// search: rolling ground of 40 m hills on a 250 m wavelength.
ENGINE_BENCH_ARGS(wind_field_shelter, "wind_field.terrain_shelter_km2", 125) {
  const u32 n = static_cast<u32>(state.arg());
  Vector<f64> h;
  h.resize(n * n, 0.0);
  for (u32 k = 0; k < n; ++k)
    for (u32 i = 0; i < n; ++i)
      h[k * n + i] = 20.0 * (std::sin(static_cast<f64>(i) * 8.0 * 6.283185307179586 / 250.0) *
                                 std::cos(static_cast<f64>(k) * 8.0 * 6.283185307179586 / 250.0) +
                             1.0);
  const Heights g{h.data(), n, n, 8.0};
  while (state.keep_running()) {
    f64 sum = 0.0;
    for (u32 s = 0; s < k_sectors; ++s) {
      const f64 a = static_cast<f64>(s) * 6.283185307179586 / static_cast<f64>(k_sectors);
      for (u32 k = 0; k < n; ++k)
        for (u32 i = 0; i < n; ++i)
          sum += max_upwind_slope(g, i, k, std::cos(a), std::sin(a), 300.0);
    }
    bench::keep(sum);
  }
  state.set_items(static_cast<u64>(n) * n * k_sectors);
}
