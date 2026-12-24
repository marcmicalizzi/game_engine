#pragma once

// **An indirect highlight that respects creases and the direction it reflects** (roadmap R458;
// docs/subsystems/renderer.md, "The indirect highlight's own occlusion"; the forms and what they
// are held to: docs/experiments/highlight-occlusion.md). The switch and what it does to a resolve
// pipeline; the shading is domain/gfx/shaders/highlight_occlusion.slang.

#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.ambient.highlight`, **false by default**: on, the resolve's indirect highlight reads
// the ambient along its lobe's own direction rather than at the normal, and an occlusion map takes
// from it the share of that lobe the crease hides rather than the map's own value. Read each time a
// resolve pipeline is chosen (`resolve_pipeline_choice`), so it is set before the renderer is made.
bool highlight_occlusion_tunable() noexcept;
// Sets `gfx::k_spec_highlight_occlusion` on a resolve pipeline's `spec` where the switch is on;
// off, leaves `spec` as it was, so every pipeline's words are the ones before R458.
void highlight_occlusion_specialize(gfx::Specialization& spec) noexcept;

}  // namespace engine::renderer
