#include "domain/scene_gen/flood.h"

#include <algorithm>
#include <cmath>

namespace engine::scene_gen {

void flood_from_seed(const FloodGround& ground, f32 extent_m, f32 spacing, Flood& f) {
  f = Flood{};
  f.spacing = spacing;
  f.half = static_cast<u32>(std::ceil(static_cast<f64>(extent_m) / static_cast<f64>(spacing)));
  f.side = 2 * f.half + 1;
  f.state.resize(f.side * f.side);
  std::fill(f.state.begin(), f.state.end(), u8{0});
  const auto node_offset = [&](u32 k) {
    return static_cast<f64>(static_cast<i64>(k) - static_cast<i64>(f.half)) *
           static_cast<f64>(spacing);
  };
  f.i0 = f.j0 = f.half;
  f.i1 = f.j1 = f.half;
  Vector<u32> stack;
  const u32 seed = f.half * f.side + f.half;
  if (!ground.wet(ground.context, node_offset(f.half), node_offset(f.half))) {
    f.state[seed] = 2;
    return;
  }
  f.state[seed] = 1;
  stack.push_back(seed);
  while (!stack.empty()) {
    const u32 node = stack.back();
    stack.pop_back();
    ++f.inside;
    const u32 i = node % f.side;
    const u32 j = node / f.side;
    f.i0 = std::min(f.i0, i);
    f.i1 = std::max(f.i1, i);
    f.j0 = std::min(f.j0, j);
    f.j1 = std::max(f.j1, j);
    if (i == 0 || j == 0 || i + 1 == f.side || j + 1 == f.side) {
      f.spilled = true;
      return;
    }
    const u32 next[4] = {node - 1, node + 1, node - f.side, node + f.side};
    for (const u32 n : next) {
      if (f.state[n] != 0) continue;
      const f64 dx = node_offset(n % f.side);
      const f64 dz = node_offset(n / f.side);
      // A bound (W188) stops the flood as a shore does: a node outside it is never in the region.
      if (ground.bounded != nullptr && !ground.bounded(ground.context, dx, dz)) {
        f.state[n] = 3;
        continue;
      }
      const bool wet = ground.wet(ground.context, dx, dz);
      f.state[n] = wet ? 1 : 2;
      if (wet) stack.push_back(n);
    }
  }
}

u32 flood_crossings(const Flood& f) noexcept {
  u32 crossings = 0;
  for (u32 j = f.j0 - 1; j <= f.j1 + 1; ++j) {
    for (u32 i = f.i0 - 1; i <= f.i1 + 1; ++i) {
      const bool in = f.state[j * f.side + i] == 1;
      if (i + 1 <= f.i1 + 1 && in != (f.state[j * f.side + i + 1] == 1)) ++crossings;
      if (j + 1 <= f.j1 + 1 && in != (f.state[(j + 1) * f.side + i] == 1)) ++crossings;
    }
  }
  return crossings;
}

}  // namespace engine::scene_gen
