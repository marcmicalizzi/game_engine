#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_live_slope.h>

namespace engine::renderer {

namespace {

tunables::Bool water_live_flume{
    "renderer.water.live_flume_slope", false,
    "A look, off until the owner has judged it: running live water is as rough as a flume's runs "
    "say (an rms slope of 0.048 in tranquil flow, where the default gives 0.005 to 0.008), so a "
    "riffle's mirror is softer. Read when the resolve's pipelines are made (water-shading.md, The "
    "lobe by a flume's runs; W365)"};

}  // namespace

bool water_live_flume_tunable() noexcept { return water_live_flume.get(); }

void water_live_flume_specialize(gfx::Specialization& spec, bool water, u32 diagnose) noexcept {
  if (water && (diagnose & gfx::k_resolve_diagnose_water_live) != 0u && water_live_flume_tunable())
    spec.set(gfx::k_spec_water_live_flume, 1u);
}

void water_live_flume_specialize_class(gfx::Specialization& spec, u32 diagnose,
                                       u32 resolve_class) noexcept {
  water_live_flume_specialize(spec, (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0u,
                              diagnose);
}

}  // namespace engine::renderer
