// Micro-benchmarks for the wind field's reference (docs/subsystems/wind_field.md, "What it costs";
// plan 11 §11.8). The design's budget is a 256 m city tile's sixteen directions in under a second
// of one worker (docs/experiments/wind-field-proposal.md, "Where it is built").
#include <domain/wind_field/wind_field.h>
#include <foundation/bench/bench.h>

#include <cmath>

using namespace engine;
using namespace engine::wind_field;

// One direction of a 256 m square at 4 m cells, 64 m high: a block of nine 30 m towers on a 60 m
// grid, 30 m streets between them. The argument is the cell size in centimetres across.
ENGINE_BENCH_ARGS(wind_field_block, "wind_field.block_direction", 800, 400) {
  const f64 cell = static_cast<f64>(state.arg()) / 100.0;
  Box towers[9];
  for (u32 n = 0; n < 9; ++n)
    towers[n] = Box{68.0 + 60.0 * static_cast<f64>(n % 3),
                    68.0 + 60.0 * static_cast<f64>(n / 3),
                    15.0,
                    15.0,
                    0.0,
                    30.0};
  BlockDesc desc;
  desc.boxes = towers;
  desc.box_count = 9;
  desc.cell_m = cell;
  desc.cell_y_m = cell;
  desc.nx = static_cast<u32>(256.0 / cell);
  desc.nz = desc.nx;
  desc.ny = static_cast<u32>(64.0 / cell);
  desc.to_rad = 0.3;
  BlockField field;
  while (state.keep_running()) {
    build_block_field(desc, field);
    bench::keep(field.divergence_after);
  }
  state.set_items(static_cast<u64>(desc.nx) * desc.ny * desc.nz);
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
