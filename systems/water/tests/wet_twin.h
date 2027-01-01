#pragma once

// What a wet surface's colour is seen as under water, by the reference (`wet_surface_reference.h`):
// the term, then the term under water. Kept out of line on purpose (roadmap T385, 2027-01-01):
// with the two reference functions inlined into the test case that calls them, MSVC 14.52 at `/O2`
// stops with an internal compiler error (C1001), whether they are one expression or two
// statements; called through a function that is not inlined it compiles (docs/ci/hosted-ci.md).

#include <core/base/macros.h>

#include <wet_surface_reference.h>  // domain/gfx/tests

namespace engine::water_test {

ENGINE_NO_INLINE inline gfx::wet_surface_reference::Wet wet_seen_under_water(
    const double (&albedo)[3], double roughness, double metallic, double porosity) {
  const gfx::wet_surface_reference::Wet wetted =
      gfx::wet_surface_reference::term(albedo, roughness, metallic, 1.0, porosity);
  return gfx::wet_surface_reference::under_water(wetted, roughness);
}

}  // namespace engine::water_test
