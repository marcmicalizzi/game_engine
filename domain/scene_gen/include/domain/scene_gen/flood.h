#pragma once

// **The flood of a hollow from a seed** (roadmap S97; moved here from `systems/water/src/fill.cpp`
// by W325; docs/subsystems/scene_gen.md, "Water that is joined"): four neighbours a node over a
// square lattice about the seed, stopped by the ground at or above the level and by a body's bound.
// `water::fill_body` draws a body that fills by it, and `engine-content flow solve` checks one by
// it, so the two cannot differ. It is on integer indices — a connected component, which no visiting
// order changes — so the same bytes come from every toolchain.
//
// An open body's reach past its outline is the other question about joined water, over a domain of
// kilometres and by rows (open_reach.h): it shares the rule, four neighbours below a level, and not
// this lattice, whose state is a byte a node.

#include <core/base/types.h>
#include <core/containers/vector.h>

namespace engine::scene_gen {

struct Flood {
  f32 spacing = 0.0f;
  u32 half = 0;  // nodes either side of the seed, which is node (half, half)
  u32 side = 0;
  // 0 not asked, 1 in the region, 2 asked and not in it (the ground at or above the level), 3 asked
  // and outside the body's bound (W188), whatever the ground there.
  Vector<u8> state;
  u32 i0 = 0, i1 = 0, j0 = 0, j1 = 0;  // the region's box, nodes
  u32 inside = 0;                      // nodes in the region; 0: the seed is dry
  bool spilled = false;                // the region reached the lattice's border
};

// What a node is, asked at its offset from the seed in x and z, metres.
struct FloodGround {
  const void* context = nullptr;
  // Whether the node is inside the body's bound; null: no bound.
  bool (*bounded)(const void* context, f64 dx, f64 dz) = nullptr;
  // Whether the ground there is below the level.
  bool (*wet)(const void* context, f64 dx, f64 dz) = nullptr;
};

// Floods the lattice of `spacing` metres that reaches `extent_m` either side of the seed. Stops at
// the first node of the region on the lattice's border (`spilled`).
void flood_from_seed(const FloodGround& ground, f32 extent_m, f32 spacing, Flood& out);

// The lattice edges between a node in the region and one out of it. For a flood that has a region
// and did not spill.
u32 flood_crossings(const Flood& f) noexcept;

}  // namespace engine::scene_gen
