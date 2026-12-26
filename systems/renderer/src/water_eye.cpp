#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_eye.h>

namespace engine::renderer {

namespace {

tunables::Bool water_underwater{
    "renderer.water.underwater", false,
    "An eye under a body's surface sees through its water: the sky in Snell's window overhead, the "
    "water's own light outside it, and the bed and what stands in the water dimmed and fogged by "
    "the body's optics. Read when the resolve's pipelines are made (water.md, An eye under the "
    "water; W370)"};

}  // namespace

u32 eye_water_instance_of(const Vector<gfx::InstanceDesc>& instances, u32 mesh) noexcept {
  for (u32 i = 0; i < instances.size(); ++i)
    if (instances[i].mesh == mesh) return i;
  return k_eye_water_no_instance;
}

bool water_underwater_tunable() noexcept { return water_underwater.get(); }

void water_underwater_specialize(gfx::Specialization& spec, bool water) noexcept {
  if (water && water_underwater_tunable()) spec.set(gfx::k_spec_water_underwater, 1u);
}

}  // namespace engine::renderer
