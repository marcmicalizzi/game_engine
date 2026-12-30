#pragma once

// **Water at two resolutions, two to one** (roadmap W195; docs/experiments/water-nested-tiles.md):
// what a grid of cells twice as wide beside a fine one needs of the reference, and nothing else.
// The two grids meet at faces of the fine cell's width. The fine grid's step computes the flux
// through each such face, with the coarse cell as the neighbour, and the coarse cell takes the sum
// of its two (`join_faces`), the numbers the fine side used and never a second reckoning, so what
// leaves one grid enters the other. Four fine cells become one coarse cell (`coarsen`) and one
// becomes four (`refine`), each keeping the water and the momentum.
//
// Nothing here is a second scheme: every flux is `Solver`'s own.

#include <core/base/types.h>

#include <array>
#include <span>

namespace engine::water_state {

/// A face's fluxes as a step computed them, along +x for an x face and +y for a y face: the mass,
/// m^2/s; the normal momentum's less the reconstructed pressure on the face's low side (`nl`, what
/// the cell west or south of it reads) and on its high side (`nr`); the transverse momentum's,
/// m^3/s^2; and the energy's over the density, m^4/s^3.
struct FaceFlux {
  f64 h = 0.0;
  f64 nl = 0.0;
  f64 nr = 0.0;
  f64 t = 0.0;
  f64 g = 0.0;
};

/// The same for a face on a grid's edge that a finer grid computed: `n` is the normal momentum's
/// term on the side of the grid it is given to.
struct EdgeFace {
  f64 h = 0.0;
  f64 n = 0.0;
  f64 t = 0.0;
  f64 g = 0.0;
};

/// A side's given faces: a run of its cells from `first` (counted from the side's low end). Empty:
/// none.
struct EdgeFaces {
  std::span<const EdgeFace> faces;
  u32 first = 0;
};

/// One coarse face from the two fine faces it is made of, as a flux a metre: half their sum, so the
/// coarse face's length times it is the fine faces' lengths times theirs. `coarse_is_low`: the
/// coarse cell stands on the face's low side (west or south of it).
EdgeFace join_faces(const FaceFlux& a, const FaceFlux& b, bool coarse_is_low) noexcept;

/// Four fine cells of one coarse cell, in the order (0,0), (1,0), (0,1), (1,1) of x and y.
struct FineCells {
  std::array<f64, 4> bed{};
  std::array<f64, 4> h{};
  std::array<f64, 4> hu{};
  std::array<f64, 4> hv{};
};

struct CoarseCell {
  f64 bed = 0.0;
  f64 h = 0.0;
  f64 hu = 0.0;
  f64 hv = 0.0;
};

/// The mean of four, always summed as (0 + 1) + (2 + 3): the bed, the sources and the state of a
/// coarse cell are this of its four fine ones.
inline f64 coarse_mean(const std::array<f64, 4>& v) noexcept {
  return 0.25 * ((v[0] + v[1]) + (v[2] + v[3]));
}

/// How far a coarse cell's bed stands over the lowest of its four fine ones, m: its **rise**, 0 on
/// a level bed, and all that a coarse cell gets wrong about where water stands and where it passes
/// (W405; docs/experiments/water-nested-tiles.md, "What the ground must be"). Water in the cell
/// stands at most this over the level its fine cells would hold it at; and over cells none of which
/// rises more than R, the level at which water passes from one place to another is at most 3 R
/// under the fine cells' own and at most R over it.
f64 coarse_rise(const std::array<f64, 4>& bed) noexcept;

/// Four cells as one: means of the bed, the depth and the momenta, so the water and the momentum
/// are kept, and the velocity is the depth's weighted mean of the four, inside their range. Under
/// `dry_depth_m` the momenta are zero, as a step leaves them.
CoarseCell coarsen(const FineCells& fine, f64 dry_depth_m) noexcept;

/// One cell as four, over the four's own beds (`fine.bed`, read; the rest written): the coarse
/// cell's water at one level over them, the lowest filled first, and its velocity in each. So the
/// water is kept to its rounding, the momentum but for cells left under `dry_depth_m`, no velocity
/// is outside the coarse cell's, and a lake at rest coarsened and refined is the lake.
void refine(const CoarseCell& coarse, FineCells& fine, f64 dry_depth_m) noexcept;

}  // namespace engine::water_state
