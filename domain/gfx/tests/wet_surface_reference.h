#pragma once

// The double-precision mirror of shaders/wet_surface.slang's term (roadmap W408;
// docs/subsystems/materials.md, "A wet surface"), over the wet ground's own (`wet_reference.h`):
// which of its two effects a surface takes, by its pores and its metal. Change one and the other in
// the same commit, and say by how much they still agree.

#include "wet_reference.h"

namespace engine::gfx::wet_surface_reference {

struct Wet {
  double albedo[3] = {0.0, 0.0, 0.0};
  double roughness = 0.0;
  double topped = 0.0;
};

inline Wet term(const double (&albedo)[3], double roughness, double metallic, double s,
                double porosity) {
  namespace wr = wet_reference;
  Wet wet;
  for (int c = 0; c < 3; ++c)
    wet.albedo[c] = albedo[c];
  wet.roughness = roughness;
  if (!(s > 0.0)) return wet;
  const double share = 1.0 - wr::saturate(metallic);
  const double film = wr::film(wr::saturate(s), 0.0);
  const double grains = wr::saturate(porosity / wr::k_porosity_full);
  const double damp = wr::roughness(roughness, s * grains, -1.0);
  wet.roughness = wr::lerp(roughness, wr::roughness(damp, 0.0, film), share);
  if (porosity > 0.0) {
    for (int c = 0; c < 3; ++c)
      wet.albedo[c] = wr::lerp(albedo[c], wr::albedo(albedo[c], s, porosity, 0.0), share);
    wet.topped = film * share;
  }
  return wet;
}

// `wet_surface_under_water`: the term's answer seen under water, `roughness` the dry one.
inline Wet under_water(const Wet& wet, double roughness) {
  Wet under;
  for (int c = 0; c < 3; ++c)
    under.albedo[c] = wet_reference::untop_of(wet.albedo[c], wet.topped);
  under.roughness = roughness;
  return under;
}

}  // namespace engine::gfx::wet_surface_reference
