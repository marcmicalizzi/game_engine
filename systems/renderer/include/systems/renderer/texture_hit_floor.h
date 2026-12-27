#pragma once

// **The least width a ray's hit samples its textures at** (roadmap W445;
// docs/subsystems/texture.md, "Stage 1: the bound, built", item 6). The switch, what it does to a
// resolve pipeline, and which rule the texture bound's density follows with it; the shading is
// `hit_density_floor`, domain/gfx/shaders/hit_shade.slang.

#include <domain/gfx/pipeline.h>
#include <domain/texture/texel_density.h>

namespace engine::renderer {

// `renderer.textures.hit_floor`, **false by default**: on, what a reflection or a view through
// water meets samples no finer than a sixteenth of its triangle's mean stretch in UV, as a pixel
// seen directly does. Read when a mesh is measured for the bound and each time a resolve pipeline
// is chosen (`resolve_pipeline_choice`): set it before the load and leave it.
bool texture_hit_floor_tunable() noexcept;

// The density the bound may take a triangle at: `LeastDensity::anisotropic` holds only for hits
// drawn with the floor, so the one switch decides both.
texture::LeastDensity texture_bound_density_rule() noexcept;

// Sets `gfx::k_spec_hit_density_floor` on a resolve pipeline's `spec` where the switch is on and
// the pipeline shades what a ray meets (`shades_hits`: its module traces, or walks the depth buffer
// for the water's reflection); leaves `spec` as it was otherwise.
void texture_hit_floor_specialize(gfx::Specialization& spec, bool shades_hits) noexcept;

}  // namespace engine::renderer
