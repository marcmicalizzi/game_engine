// The canopy's gap law in double precision (G250; docs/experiments/grass-shadows-g249.md, "12. The
// canopy's own attenuation (G250)"): the mirror shaders/canopy.slang and gfx::canopy_gap are held
// to, written the way the sources write it (the cotangent form) rather than the way the shader
// rearranges it, so the two are a check on each other and not one formula twice.
#pragma once

#include <cmath>

namespace engine::gfx::canopy_reference {

// Campbell's ellipsoidal extinction coefficient at the sun's elevation `beta` (radians, above 0)
// for leaves of ratio `chi` (Campbell 1986, as Albasha 2020 eq. 12 gives it).
inline double extinction(double beta, double chi) {
  const double cot = std::cos(beta) / std::sin(beta);
  return std::sqrt(chi * chi + cot * cot) / (chi + 1.774 * std::pow(chi + 1.182, -0.733));
}

// The share of the direct sun reaching a point with `above` of the canopy's leaf area `lai` above
// it, clumping `omega`: the gap law, exp(-k Omega L_above). 1 with nothing above; 0 with the sun at
// or below the canopy's plane and anything above.
inline double gap(double lai, double omega, double chi, double beta, double above) {
  const double l = lai * omega * above;
  if (!(l > 0.0)) return 1.0;
  if (!(beta > 0.0)) return 0.0;
  return std::exp(-extinction(beta, chi) * l);
}

}  // namespace engine::gfx::canopy_reference
