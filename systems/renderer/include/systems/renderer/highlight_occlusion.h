#pragma once

// **An indirect highlight that respects creases and the direction it reflects** (roadmap R458;
// docs/subsystems/renderer.md, "The indirect highlight's own occlusion"; the forms and what they
// are held to: docs/experiments/highlight-occlusion.md), and the world's horizon in it (R539;
// docs/experiments/highlight-horizon.md). The setting and what it does to a resolve pipeline; the
// shading is domain/gfx/shaders/highlight_occlusion.slang and highlight_horizon.slang.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// The light the resolve's indirect highlight takes. Each value is the resolve constant's own.
enum class AmbientHighlight : u32 {
  Off,        // the ambient at the normal, times an occlusion map's value
  AlongLobe,  // R458: the ambient along the lobe's own direction
  Horizon,    // R539: the sky and the ground by the share of the lobe on each side of the horizon
};

// `renderer.ambient.highlight`: `off`, **the default**, `along_lobe` or `horizon`. Under the last
// two an occlusion map takes from the highlight the share of its lobe the crease hides rather than
// the map's own value. Read each time a resolve pipeline is chosen (`resolve_pipeline_choice`), so
// it is set before the renderer is made.
AmbientHighlight highlight_occlusion_tunable() noexcept;
// Sets `gfx::k_spec_highlight_occlusion` on a resolve pipeline's `spec` to the choice; off, leaves
// `spec` as it was, so every pipeline's words are the ones before R458.
void highlight_occlusion_specialize(gfx::Specialization& spec) noexcept;

}  // namespace engine::renderer
