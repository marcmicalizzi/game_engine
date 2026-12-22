#pragma once

// **The mass-consistent step by multigrid** (roadmap W298; wind_field.md, "The solve by multigrid";
// the sources are docs/experiments/wind-field-multigrid.md): the same system the line relaxation
// solves, one equation a fluid cell, sum of c_n (lambda_n - lambda) = -2 div0 over its open faces,
// solved by V-cycles that coarsen across the wind's plane only and relax whole columns. Internal to
// the module: `build_block_field` is what calls it, when `BlockDesc::multigrid` asks.

#include <core/base/types.h>

namespace engine::wind_field::multigrid {

/// Column sweeps before and after each coarse correction, on every level: the two and two of
/// Dedner, Mueller and Scheichl's tensor-product multigrid and of Afivo.
inline constexpr u32 k_sweeps = 2;

/// Where a level's cell (i, j, k) is: `origin + k * plane + j * row + i`. Every array of a level
/// has one empty cell before and after each row, one empty row above the top layer and one empty
/// plane before and after, so a cell's six neighbours are always in the array and what stands
/// outside the grid reads as zero, with no test in a loop. Face (i, j, k) is the cell's west, lower
/// or south one, so the last cell's east, upper and north faces are in the empty cells past it.
struct Layout {
  u32 nx = 0;
  u32 ny = 0;
  u32 nz = 0;
  u32 row = 0;
  u32 plane = 0;
  u32 origin = 0;
  u32 entries = 0;
};
/// False where the padded arrays pass the index type; `layout_of` is asked only after it.
bool layout_fits(u32 nx, u32 ny, u32 nz) noexcept;
Layout layout_of(u32 nx, u32 ny, u32 nz) noexcept;

/// The system on the build's own grid. `faces` holds each fluid cell's open faces (bit 0 west,
/// 1 east, 2 below, 3 above, 4 south, 5 north; 0 in a solid cell), `div0` the zones' divergence
/// (0 in a solid cell), `lambda` the unknown, all zero on entry; each in `at`'s layout. A fluid
/// cell's closed side (west, east, south, north) has a solid cell behind it.
struct System {
  Layout at;
  f64 cx = 0.0;  // the horizontal faces' coupling, alpha_h^2 / cell_m^2
  f64 cy = 0.0;  // the vertical faces'
  f64 cell_m = 0.0;
  const u8* faces = nullptr;
  const f64* div0 = nullptr;
  f64* lambda = nullptr;
};

struct Limits {
  f64 tolerance = 0.0;  // the largest |div| cell / U_ref left (`BlockDesc::tolerance`)
  u32 max_sweeps = 0;   // sweeps of the build's own grid
  /// Asked before the smoothing (`k_sweeps` sweeps) of every level.
  bool (*stop)(const void* context) = nullptr;
  const void* stop_context = nullptr;
};

/// `diverged`: a residual was not a finite number, or the largest one at the ceiling was over the
/// first one read (after two sweeps), so `lambda` is no answer and none is to be read. `ceiling`:
/// out of sweeps, the residual no larger than that first one.
enum class End : u8 { converged, ceiling, stopped, diverged };

struct Outcome {
  End end = End::ceiling;
  u32 sweeps = 0;       // of the build's own grid
  u32 cycles = 0;       // whole V-cycles
  u64 cell_sweeps = 0;  // cells relaxed, over every level; the two transfer passes are not in it
  f64 last_factor = 0.0;  // the last cycle's: the largest residual after it over the one before it
  u64 bytes = 0;        // what the solve allocated (the coarser levels and the columns' scratch)
};

/// Solves the system to the tolerance, one fixed order on the calling thread. Allocates the coarser
/// levels; touches nothing but `lambda`.
Outcome solve(const System& system, const Limits& limits);

/// The bytes of a solve's arrays on this grid: `faces`, `div0` and `lambda` in the padded layout
/// and what `solve` allocates. The tables a level keeps for each axis (under 40 bytes a cell of the
/// axis) are not counted.
u64 solve_bytes(u32 nx, u32 ny, u32 nz) noexcept;

}  // namespace engine::wind_field::multigrid
