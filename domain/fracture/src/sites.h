#pragma once

// Where a material's law puts its sites (docs/subsystems/fracture.md, "The three laws").

#include "solid.h"

namespace engine::fracture {

struct Site {
  Vec3i at{};
  u32 unit = 0;
};

// The ranges a law's fields must lie in, before anything is read of the solid.
Refusal check_law(const FractureLaw& law) noexcept;

// The law's metric as integers: a delta counts for less along the grain.
void law_metric(const FractureLaw& law, i64 (&metric)[3]) noexcept;

// Sites strictly inside the solid, each with room around it, in an order that is a function of the
// law alone. At least one, unless the solid is too thin for any.
Refusal place_sites(const Solid& solid, const FractureLaw& law, const FractureOptions& options,
                    const i64 (&metric)[3], Vector<Site>& out, FractureReport& report);

}  // namespace engine::fracture
