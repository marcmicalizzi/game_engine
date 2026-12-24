#pragma once

// **The water's reflection where nothing is traced** (roadmap R462; docs/subsystems/water.md,
// "Reflections without rays"; docs/experiments/depth-march-grounding.md). A resolve that traces no
// rays reflects the sky in its water and nothing round it. With `renderer.water.march_steps` over 0
// the resolve is made from **a module of its own**, the untraced water module of the scene's facts
// with the walk compiled in (visibility_resolve_water*_march.slang), which marches the reflected
// view through the frame's own depth and shades what the march meets (shaders/water_march.slang).
// Off, that module is never asked for and the ones that are hold nothing of the walk. No pass, no
// buffer, no word of the resolve's parameters.

#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// The word `renderer.water.march_steps` (0, off) and `renderer.water.march_thickness_m` (0.1) make
// of `gfx::k_spec_water_march`; 0 with the switch off. Read where the resolve's pipeline is chosen,
// so a value set after a load draws from the next choice.
u32 water_march_word() noexcept;

// The module the resolve is made from where the scene has water, the resolve traces nothing and the
// switch is on; null otherwise, which leaves `resolve_module_name`'s. `resolve_pipeline_choice`
// asks for it, so the early compile, the class pipelines and the linear one all follow.
const char* water_march_module(bool water, bool traced, bool terrain, bool stochastic) noexcept;

// Sets `gfx::k_spec_water_march`, the walk's steps and thickness, on `spec` where the module above
// is drawn with, and leaves `spec` as it was otherwise. The class fold, which writes its word anew,
// sets it on **every** class and not the water classes alone: past an open body's mesh its plane is
// drawn by the sky's class and the ground's, and would reflect the sky alone there, in a line along
// the mesh's edge.
void water_march_specialize(gfx::Specialization& spec, bool water, bool traced) noexcept;

}  // namespace engine::renderer
