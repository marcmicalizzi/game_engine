#include <domain/gfx/highlight_occlusion.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/highlight_occlusion.h>

namespace engine::renderer {

namespace {

// Off until the owner has seen it beside its cost (R458).
tunables::Bool highlight{
    "renderer.ambient.highlight", false,
    "The indirect highlight reads the ambient along the direction it reflects, and an occlusion "
    "map takes from it the share of the highlight's lobe the crease hides, not the map's own value "
    "(renderer.md, The indirect highlight's own occlusion; R458). Read when the resolve's "
    "pipelines are made: set it before the renderer is. false, the default, takes the ambient at "
    "the normal times the map, as before, and nothing of it is compiled"};

}  // namespace

bool highlight_occlusion_tunable() noexcept { return highlight.get(); }

void highlight_occlusion_specialize(gfx::Specialization& spec) noexcept {
  if (highlight_occlusion_tunable()) spec.set(gfx::k_spec_highlight_occlusion, 1u);
}

}  // namespace engine::renderer
