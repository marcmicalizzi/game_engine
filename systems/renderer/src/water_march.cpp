#include <domain/gfx/depth_march.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/water_march.h>

namespace engine::renderer {

namespace {

tunables::Int water_march_steps{
    "renderer.water.march_steps", 0, 0, gfx::k_water_march_max_steps,
    "Where the resolve traces no rays, the water reflects what the picture itself holds: the most "
    "samples of the frame's depth a water pixel reads along its reflected view before a crossing "
    "is halved down to a pixel. 0, off, reflects the sky alone. Off until the owner has seen it "
    "beside its cost; nothing where the resolve traces. Read when the resolve's pipelines are made "
    "(water.md, Reflections without rays; R462)"};
tunables::Float water_march_thickness{
    "renderer.water.march_thickness_m", 0.1, 0.0, 100.0,
    "How thick a surface of the picture is taken to be by renderer.water.march_steps, metres of "
    "view depth, beside what one pixel's walk along the ray already covers: a ray farther behind a "
    "surface than that passes behind it. More fills in what is seen at a grazing angle and shows "
    "thin things in front of what they hide; kept to a centimetre (water.md, Reflections without "
    "rays; R462)"};

}  // namespace

u32 water_march_word() noexcept {
  return gfx::pack_water_march(static_cast<u32>(water_march_steps.get()),
                               static_cast<f32>(water_march_thickness.get()));
}

const char* water_march_module(bool water, bool traced, bool terrain, bool stochastic) noexcept {
  if (!water || traced || water_march_word() == 0u) return nullptr;
  if (terrain) {
    return stochastic ? "visibility_resolve_water_terrain_stochastic_march"
                      : "visibility_resolve_water_terrain_march";
  }
  return stochastic ? "visibility_resolve_water_stochastic_march"
                    : "visibility_resolve_water_march";
}

void water_march_specialize(gfx::Specialization& spec, bool water, bool traced) noexcept {
  if (!water || traced) return;
  const u32 word = water_march_word();
  if (word != 0u) spec.set(gfx::k_spec_water_march, word);
}

}  // namespace engine::renderer
