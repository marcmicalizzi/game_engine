#include <domain/gfx/resolve_classes.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_caps.h>

namespace engine::renderer {

namespace {

tunables::Bool water_whitecaps{
    "renderer.water.whitecaps", false,
    "An open body that draws a wind's waves shows whitecaps where they fold, the foam they leave "
    "and its streaks along the wind, as much of the sea as the wind's speed asks for. Read when a "
    "scene is read (water.md, Whitecaps and wind streaks; W133)"};
tunables::Bool water_whitecaps_fresh{
    "renderer.water.whitecaps_fresh", false,
    "With renderer.water.whitecaps: every whitecap as white as fresh foam. Off, foam thins as it ages "
    "and the sea's white is about a third as bright. Read when a scene is read (water.md, Whitecaps "
    "and wind streaks; W133)"};

}  // namespace

bool water_whitecaps_tunable() noexcept { return water_whitecaps.get(); }
bool water_whitecaps_fresh_tunable() noexcept { return water_whitecaps_fresh.get(); }

bool water_whitecaps_on(const SceneWater& water) noexcept {
  return water.whitecaps && water.body.open && !water.channel &&
         !water.body.shape.grid.has_value() && water.waves.size() == gfx::k_water_waves;
}

bool water_whitecaps_held(const SceneData& data) noexcept {
  for (const SceneMeshInfo& info : data.mesh_info)
    if (info.water.has_value() && water_whitecaps_on(*info.water)) return true;
  return false;
}

void water_whitecaps_specialize(gfx::Specialization& spec, bool held) noexcept {
  if (held) spec.set(gfx::k_spec_water_whitecaps, 1u);
}

void water_whitecaps_specialize_class(gfx::Specialization& spec, bool held,
                                      u32 resolve_class) noexcept {
  water_whitecaps_specialize(
      spec, held && (gfx::k_resolve_class_water_mask & (1u << resolve_class)) != 0);
}

}  // namespace engine::renderer
