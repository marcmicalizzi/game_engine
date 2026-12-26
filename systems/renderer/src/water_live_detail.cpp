#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_live_detail.h>

namespace engine::renderer {

namespace {

tunables::Bool water_live_detail{
    "renderer.water.live_detail", false,
    "A look, off until the owner has judged it: running live water draws ripples carried by its "
    "current and crests that stand still over the bed, where the default only blurs its mirror; "
    "still water is unchanged. Read when the resolve's pipelines are made (water-shading.md, The "
    "flow's own surface; R274)"};

}  // namespace

bool water_live_detail_tunable() noexcept { return water_live_detail.get(); }

void water_live_detail_specialize(gfx::Specialization& spec, bool water, u32 diagnose) noexcept {
  if (water && (diagnose & gfx::k_resolve_diagnose_water_live) != 0u && water_live_detail_tunable())
    spec.set(gfx::k_spec_water_live_detail, 1u);
}

void water_live_detail_specialize_class(gfx::Specialization& spec, u32 diagnose,
                                        u32 resolve_class) noexcept {
  water_live_detail_specialize(
      spec, (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0u, diagnose);
}

}  // namespace engine::renderer
