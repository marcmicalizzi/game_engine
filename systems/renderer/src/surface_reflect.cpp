#include <domain/gfx/glossy_reflect.h>
#include <domain/gfx/reflect_cut.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/surface_reflect.h>

namespace engine::renderer {

namespace {

tunables::Int surfaces{
    "renderer.reflect.surfaces", 1, 0, 3,
    "A smooth surface (roughness under 0.2: glass, polished stone, metal) reflects the scene "
    "through one ray along its mirror direction where the resolve traces: 0 off (the ambient, as "
    "before), 1 on, 2 on in even frames and off in odd ones, 3 the diagnostic, each traced "
    "pixel red where its ray met nothing and green where it met a surface (renderer.md, "
    "Reflections on smooth surfaces; R71)"};
tunables::Float shell_m{
    "renderer.reflect.shell_m", 32.0, 0.0, 1024.0,
    "Metres round the eye whose geometry the frame's ray tracing structures hold as casters "
    "whatever the frustum, for the smooth surfaces' reflections, in a scene that has one (0: none, "
    "the frame's cut alone) (renderer.md, Reflections on smooth surfaces; R71)"};
// At most the ray's own reach (surface_reflect.slang, `k_surface_reflect_m`).
tunables::Int cut_m{
    "renderer.reflect.cut_m", 0, 0, 4000,
    "Metres from the eye at which a smooth surface stops tracing its mirror ray and takes the sky "
    "alone along it, the ray's picture faded to that sky over the distance's last quarter: 0, the "
    "default, every smooth pixel traces and nothing of the cut is compiled. Read when the "
    "resolve's pipelines are made: set it before the renderer is (renderer.md, A distance past "
    "which no mirror ray is traced; R253)"};
// Off by default (R235 stage A lands switched off; renderer.md, "Glass seen through", says why):
// read at the load, which then compiles the through ray's variant and marks the panes; turned off
// later, the frame's bit goes at once; turned on later, it waits for the next load.
tunables::Int through{
    "renderer.glass.through", 0, 0, 1,
    "A pane seen through (KHR_materials_transmission, thin-walled) gives its diffuse share to what "
    "one ray finds straight through it where the resolve traces: 0 off, the default (the pane "
    "drawn "
    "opaque, as before, and nothing of it compiled); 1 on from the next load (renderer.md, Glass "
    "seen through; R235)"};
// Off by default (R270): on, a scene with a transmitting material changes. Read at the load.
tunables::Int share{
    "renderer.glass.share", 0, 0, 1,
    "A material that states a transmission (KHR_materials_transmission) keeps only the rest of its "
    "diffuse where nothing is traced through it, so a pane is dark and not painted with its tint: "
    "0 off, the default (its whole base colour is drawn as an opaque diffuse, as before, and "
    "nothing of this is compiled); 1 on from the next load (renderer.md, A pane not seen through; "
    "R270)"};
// Off by default (R469): on, a scene with a coated material changes. Read at the load.
tunables::Int coat{
    "renderer.material.clear_coat", 0, 0, 1,
    "A material that states a clear coat (KHR_materials_clearcoat) draws it, a second smooth "
    "highlight over the surface that takes from the surface what it reflects: 0 off, the default "
    "(the surface without its coat, as before, and nothing of this compiled); 1 on from the next "
    "load (renderer.md, A clear coat; R469)"};
// Off by default (R456's first stage lands switched off): read at the load, as the switch above.
tunables::Int glossy{
    "renderer.reflect.glossy", 0, 0, 3,
    "A surface between a mirror and a matte (roughness 0.1 to 0.4: satin metal, worn stone, "
    "varnish, damp paving) reflects the scene through one ray a pixel where the resolve traces: 0 "
    "off, the default (nothing of it compiled); 1 a sample of the lobe where the engine's "
    "accumulation has a history and the lobe's middle where it has none; 2 the sample at every "
    "pixel, a measurement; 3 the middle at every pixel. Read at the load (renderer.md, Glossy "
    "reflections between a mirror and a matte; R456)"};

}  // namespace

bool surface_reflect_tunable(u64 frame_index) noexcept {
  switch (surfaces.get()) {
    case 0: return false;
    case 2: return (frame_index & 1u) == 0u;
    default: return true;
  }
}

u32 surface_reflect_flags(u64 frame_index) noexcept {
  if (!surface_reflect_tunable(frame_index)) return 0u;
  return surfaces.get() == 3
             ? gfx::k_shadow_surface_reflect | gfx::k_shadow_surface_reflect_diagnostic
             : gfx::k_shadow_surface_reflect;
}

f32 surface_reflect_shell_m() noexcept { return static_cast<f32>(shell_m.get()); }

u32 surface_reflect_cut_m() noexcept { return static_cast<u32>(cut_m.get()); }

void surface_reflect_cut_specialize(gfx::Specialization& spec, bool reflects) noexcept {
  const u32 cut = surface_reflect_cut_m();
  if (reflects && cut != 0u) spec.set(gfx::k_spec_reflect_cut, cut);
}

bool surface_transmit_enabled() noexcept { return through.get() != 0; }

u32 surface_transmit_flags() noexcept {
  return through.get() != 0 ? gfx::k_shadow_surface_transmit : 0u;
}

bool transmit_share_enabled() noexcept { return share.get() != 0; }

bool clear_coat_enabled() noexcept { return coat.get() != 0; }

u32 surface_glossy_mode() noexcept { return static_cast<u32>(glossy.get()); }

bool surface_glossy_enabled() noexcept { return glossy.get() != 0; }

f32 surface_reflect_roughness_end() noexcept {
  return surface_glossy_enabled() ? gfx::k_glossy_end : gfx::k_reflect_roughness_end;
}

}  // namespace engine::renderer
