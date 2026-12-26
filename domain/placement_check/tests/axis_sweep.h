#pragma once

// The sort along one axis that found a check's neighbours before `src/neighbours.h` did (roadmap
// G19), kept as what the search is held to and timed against (docs/subsystems/placement_check.md,
// "The search for neighbours"). It is quadratic where the bounds all overlap along its axis. For
// tests and benches alone. It takes the search's two types and none of its functions, so that a
// fault in one of those cannot pass here as well.

#include "../src/neighbours.h"

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <algorithm>

namespace engine::placement_check::reference {

// How far apart the ends of the middle half of `values` are: of N sorted, (N - 1) / 4 are left out
// at each end. There is one at the least.
inline f64 middle_half(Vector<f64>& values) {
  const u32 last = values.size() - 1u;
  const u32 first_kept = last / 4u;
  const u32 last_kept = last - first_kept;
  std::nth_element(values.begin(), values.begin() + first_kept, values.end());
  const f64 least_kept = values[first_kept];
  std::nth_element(values.begin() + first_kept, values.begin() + last_kept, values.end());
  return values[last_kept] - least_kept;
}

// The axis the middle half of the bounds' middles is spread along the furthest; of equal ones x,
// then z.
inline u32 sweep_axis(const Vector<UprightBounds>& bounds) {
  Vector<f64> values;
  values.resize(bounds.size());
  f64 spread[3]{};
  for (u32 axis = 0; axis < 3; ++axis) {
    for (u32 i = 0; i < bounds.size(); ++i)
      values[i] = 0.5 * (bounds[i].lo[axis] + bounds[i].hi[axis]);
    spread[axis] = middle_half(values);
  }
  u32 along = 0;
  if (spread[2] > spread[0]) along = 2;
  if (spread[1] > spread[along]) along = 1;
  return along;
}

// `meeting_pairs` by that sort: the same pairs, each once, in another order.
template <class Visit>
NeighbourCost axis_sweep(Vector<UprightBounds>& bounds, Visit&& visit) {
  NeighbourCost cost;
  if (bounds.empty()) return cost;
  const u32 along = sweep_axis(bounds);
  std::sort(bounds.begin(), bounds.end(),
            [along](const UprightBounds& a, const UprightBounds& b) {
              return a.lo[along] < b.lo[along];
            });
  for (u32 i = 0; i < bounds.size(); ++i) {
    const UprightBounds& a = bounds[i];
    for (u32 j = i + 1; j < bounds.size() && bounds[j].lo[along] <= a.hi[along]; ++j) {
      const UprightBounds& b = bounds[j];
      ++cost.swept;
      bool apart = false;
      for (u32 k = 0; k < 3; ++k)
        apart = apart || a.lo[k] > b.hi[k] || b.lo[k] > a.hi[k];
      if (apart) continue;
      ++cost.met;
      visit(a.solid, b.solid);
    }
  }
  return cost;
}

}  // namespace engine::placement_check::reference
