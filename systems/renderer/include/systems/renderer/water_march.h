#pragma once

// **The water's reflection where nothing is traced** (roadmap R462; docs/subsystems/water.md,
// "Reflections without rays"; docs/experiments/depth-march-grounding.md). A resolve that traces no
// rays reflects the sky in its water and nothing round it. With `renderer.water.march_steps`
// above 0 its water modules march the reflected view through the frame's own depth and shade what
// the march meets (shaders/water_march.slang). It is a value of the pipeline and nothing else: no
// pass, no buffer, no word of the resolve's parameters.

#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// The word `renderer.water.march_steps` (0, off) and `renderer.water.march_thickness_m` (0.1) make
// of `gfx::k_spec_water_march`; 0 with the switch off. Read where the resolve's pipeline is chosen,
// so a value set after a load draws from the next choice.
u32 water_march_word() noexcept;

// Sets `gfx::k_spec_water_march` on `spec` where the scene has water, the resolve traces nothing
// and the switch is on, and leaves `spec` as it was otherwise, so with the switch off, and wherever
// the resolve traces, every pipeline's word is the one before R462. The class fold sets it on
// **every** class of such a scene and not the water classes alone: past an open body's mesh its
// plane is drawn by the sky's class and the ground's, and would reflect the sky alone there, in a
// line along the mesh's edge.
void water_march_specialize(gfx::Specialization& spec, bool water, bool traced) noexcept;

}  // namespace engine::renderer
