#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/texture_hit_floor.h>

namespace engine::renderer {

namespace {

// Off until its cost is measured and a card has drawn it (W445).
tunables::Bool hit_floor{
    "renderer.textures.hit_floor", false,
    "What a reflection or a view through water meets samples its textures no finer than a "
    "sixteenth of its triangle's mean stretch, as a pixel seen directly does, and the texture "
    "bound (renderer.textures.bound) then gives a level to a triangle whose UVs lie on a line "
    "(texture.md, \"Stage 1: the bound, built\", item 6; W445). Set it before the load. false, the "
    "default, reads level 0 at such a hit and holds such a texture whole, as before"};

}  // namespace

bool texture_hit_floor_tunable() noexcept { return hit_floor.get(); }

texture::LeastDensity texture_bound_density_rule() noexcept {
  return texture_hit_floor_tunable() ? texture::LeastDensity::anisotropic
                                     : texture::LeastDensity::minor;
}

void texture_hit_floor_specialize(gfx::Specialization& spec, bool shades_hits) noexcept {
  if (shades_hits && texture_hit_floor_tunable()) spec.set(gfx::k_spec_hit_density_floor, 1u);
}

}  // namespace engine::renderer
