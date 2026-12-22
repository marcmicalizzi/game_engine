#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_channel_flume.h>

namespace engine::renderer {

namespace {

tunables::Bool water_channel_flume{
    "renderer.water.channel_flume", false,
    "A look, off until the owner has judged it: the wave that stands over a baked stream's clasts "
    "takes its length from the speed near the surface and never less than a flume's measured "
    "steepness, and the rest of the flume's slope goes to the roughness. A stream with a smooth "
    "bed is not changed. Read when a scene's pipelines are made (water.md, The surface over the "
    "clasts; W387)"};

}  // namespace

bool water_channel_flume_tunable() noexcept { return water_channel_flume.get(); }

void water_channel_flume_specialize(gfx::Specialization& spec, bool water) noexcept {
  if (water && water_channel_flume_tunable()) spec.set(gfx::k_spec_water_channel_flume, 1u);
}

void water_channel_flume_specialize_class(gfx::Specialization& spec, u32 resolve_class) noexcept {
  water_channel_flume_specialize(
      spec, (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0u);
}

}  // namespace engine::renderer
