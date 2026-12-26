#pragma once

// **A far tile at twice the cell** (roadmap W195; docs/experiments/water-nested-tiles.md): the part
// of `TiledArea` (tiles.h) that a tile of cells twice as wide has and no other tile does. The
// functions over it are TiledArea's, in src/tile_levels.cpp.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/water_state.h>

#include <memory>

namespace engine::water_live {

/// A coarse tile's own water and the grid that steps it. While a tile is coarse this is its state;
/// its pages (the fine cells the rest of the area reads) are laid from it at the end of every
/// `advance` by `water_state::refine`. Made the first time a tile is taken coarse and kept.
struct CoarseTile {
  u32 nx = 0;  // the tile's own coarse cells, half its fine ones each way
  u32 ny = 0;
  Vector<f64> h, hu, hv;                      // the state, row-major over the own cells
  Vector<f64> bed;                            // the mean of the four fine beds
  std::unique_ptr<water_state::Solver> grid;  // the own cells and a halo beside a coarse tile
  Vector<f64> grid_bed, manning, source;      // the grid's inputs, halo included
  u32 hw = 0;                                 // halo columns west, 0 or 1
  u32 hs = 0;                                 // and rows south
  Vector<water_state::EdgeFace> given[4];     // per side, what the fine tile beside it sent
};

}  // namespace engine::water_live
