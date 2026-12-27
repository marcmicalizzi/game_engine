#pragma once

// **A tile nobody observes, at a longer interval** (roadmap W436; docs/experiments/water-tiles.md,
// "A tile nobody observes"): the part of `TiledArea` (tiles.h) that a slow tile has and no other
// tile does. The functions over it are TiledArea's, in src/tile_rates.cpp.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/water_state/levels.h>

namespace engine::water_live {

/// Per side that faces an awake tile stepping every sub-step, a face a cell, from the side's low
/// end: what that tile's own steps sent through it over the open run. Empty on every other side.
struct SlowSeams {
  /// The faces' fluxes times their sub-steps' lengths, summed.
  Vector<water_state::EdgeFace> sent[4];
  /// The faces the run's step is given: `sent` over the run's length, or for a run of one sub-step
  /// that sub-step's own numbers, so that such a run is the tiles stepped together, to the bit.
  Vector<water_state::EdgeFace> given[4];
};

}  // namespace engine::water_live
