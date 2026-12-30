#include <domain/gfx/highlight_occlusion.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/highlight_occlusion.h>

#include <iterator>

namespace engine::renderer {

namespace {

constexpr const char* k_highlight_choices[] = {"off", "along_lobe", "horizon"};
static_assert(std::size(k_highlight_choices) ==
              static_cast<usize>(AmbientHighlight::Horizon) + 1);
// The choice is written into the constant as it is.
static_assert(static_cast<u32>(AmbientHighlight::AlongLobe) == gfx::k_highlight_along_lobe);
static_assert(static_cast<u32>(AmbientHighlight::Horizon) == gfx::k_highlight_horizon);

// Off until the owner has seen each beside its cost (R458, R539).
tunables::Enum<AmbientHighlight> highlight{
    "renderer.ambient.highlight", AmbientHighlight::Off, k_highlight_choices,
    "The light the indirect highlight takes. off, the default: the ambient at the normal times the "
    "occlusion map, and nothing of the others is compiled. along_lobe: the ambient along the "
    "direction it reflects (R458). horizon: the sky and the ground, by the share of the "
    "highlight's lobe on each side of the horizon (R539). Under the last two an occlusion map "
    "takes the share of the lobe the crease hides, not the map's own value (renderer.md, The "
    "indirect highlight's own occlusion). Read when the resolve's pipelines are made: set it "
    "before the renderer is"};

}  // namespace

AmbientHighlight highlight_occlusion_tunable() noexcept { return highlight.get(); }

void highlight_occlusion_specialize(gfx::Specialization& spec) noexcept {
  const AmbientHighlight choice = highlight_occlusion_tunable();
  if (choice != AmbientHighlight::Off)
    spec.set(gfx::k_spec_highlight_occlusion, static_cast<u32>(choice));
}

}  // namespace engine::renderer
