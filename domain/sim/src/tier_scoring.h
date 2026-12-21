#pragma once

// The scoring pass of `TierAssignment::assign_tiers` as runs over entities, one function a part,
// so the module's own bench can time each alone (docs/subsystems/sim.md, "The tier pass in
// parts"). Not public: a capability calls `TierAssignment`.

#include <core/base/types.h>
#include <core/math/world.h>
#include <domain/sim/tiers.h>

namespace engine::sim::detail {

// scores[i] = TierAssignment::score(positions[i], importance[i], observers, params), an entity at
// a time.
void score_run_scalar(const WorldPos* positions, const f32* importance, u32 count,
                      const ObserverSet& observers, const TierParams& params, f32* scores) noexcept;

// Both hysteresis bands of each score, as `assign_tiers` keeps them: the tight tier in the low
// nibble, the widened one in the high nibble.
void bands_run(const f32* scores, u32 count, const TierParams& params, u8* bands) noexcept;

}  // namespace engine::sim::detail
