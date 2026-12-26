#pragma once

// **The resolve by pixel class** (roadmap R151; docs/subsystems/renderer.md, "The resolve by pixel
// class"; the measurements, docs/experiments/resolve-by-class-2026-11-12.md). What a frame's
// resolve pass draws under `renderer.resolve.classes`: the plan — which classes, and which of them
// by the module without water — and the per-class draws of one view. The classify pass and the
// pipelines are `SceneRenderer`'s (`create_resolve_class_pipelines`, resolve_classes.cpp); the
// classes and their depths are gfx's (domain/gfx/resolve_classes.h, resolve_classify.slang).

#include <core/base/types.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>

#include <span>
#include <string>

namespace engine::renderer {

// The resolve module of a combination (scene_renderer.cpp's `resolve_module`), for the split's
// pipelines: the scene's own, and the same combination with no water.
const char* resolve_module_name(bool shadows, bool water, bool terrain, bool stochastic) noexcept;

// R373 (`renderer.resolve.class_module`): the module of a class of its own for a combination — the
// variant's resolve with the class folded by slangc — or null where the class has none. Four today:
// the sky and the ground of the traced layered-ground variant with stochastic mesh materials and of
// the traced water variant.
const char* resolve_class_module_name(bool shadows, bool water, bool terrain, bool stochastic,
                                      u32 resolve_class) noexcept;
// Their embedded SPIR-V into `library` (resolve_classes.cpp); a module is loaded on its first use.
void add_resolve_class_modules(gfx::ShaderLibrary& library);

// The sixteen resolve modules' embedded SPIR-V into `library` (early_pipelines.cpp): the renderer's
// library and the early compile's (early_pipelines.h) hold the same bytes under the same names.
void add_resolve_modules(gfx::ShaderLibrary& library);
// The shader manifest a library reads: `named`, or `<exe dir>/../shaders/manifest.json` where it
// exists, or none.
std::string resolve_manifest_path(const std::string& named);

// The specialization every pipeline of the resolve's family is made with (R177; renderer.md,
// "Foliage lit from both sides"): `gfx::k_spec_scene_foliage` false where the scene has no foliage
// material, so its foliage lines drop out at the driver's compile; nothing set where it has one.
// And `gfx::k_spec_scene_light_cap` false where the scene cannot light more lights than the cap on
// the shadow rays (R213, `scene_light_cap`), so the capped walk drops out the same way. And
// `gfx::k_spec_scene_specular` false where no material declares its own reflectance (R234,
// `GpuScene::has_specular_materials`), so the record's read and brdf.slang's declared lines do.
// `gfx::k_spec_scene_reflect` true only where the scene has a smooth material (R71,
// `GpuScene::has_reflective_materials`): every other scene's resolve has none of its lines.
// `gfx::k_spec_scene_transmit` true only where the scene has a material seen through (R235,
// `GpuScene::has_transmitting_materials`), the same way round.
// `gfx::k_spec_scene_projection` false where no material is projected by its surface's facing
// (R236, `GpuScene::has_projected_materials`), so the projection's lines fold out the same way.
gfx::Specialization resolve_specialization(bool foliage, bool light_cap, bool specular,
                                           bool reflect, bool transmit, bool projection) noexcept;
// R283 (docs/experiments/resolve-in-passes.md): the word of `gfx::k_spec_resolve_diagnose` the
// resolve's pipelines are made with — the measurement's bits of `renderer.resolve.diagnose`, the
// sun pass's under `renderer.shadow.sun_pass` and R325's shortcut under
// `renderer.water.reflect_lite` — where the resolve traces shadows, and 0 elsewhere;
// and `spec` with it set where it is not 0, so a pipeline without it is made as it was.
u32 resolve_diagnose_word(bool shadows) noexcept;
gfx::Specialization resolve_diagnosed(gfx::Specialization spec, u32 diagnose) noexcept;
// R213: whether a scene of these fires, lamps and props can light more lights than the cap
// (`shadow_light_cap_compiled`, settings.h). R361: read from the lights the renderer will load,
// so with `scene_lights` off (`RenderSettings::scene_lights`, `--no-lights`) as a scene of none.
bool scene_light_cap(bool scene_lights, std::span<const FireDesc> fires,
                     std::span<const FireDesc> lamps, std::span<const SceneProp> props) noexcept;
// R347: `gfx::k_resolve_diagnose_hit_lamps` where a resolve made with `diagnose` (the word above,
// zero with `direct`) traces shadows and the file names a fire or a lamp (`hit_lamps_compiled`),
// else 0; the renderer and the early compile both ask it, with the same file and the same
// `scene_lights` (R361: off, nothing is lit, so no bit).
u32 scene_hit_lamps(bool traced, bool scene_lights, std::span<const FireDesc> fires,
                    std::span<const FireDesc> lamps, std::span<const SceneProp> props) noexcept;

struct ResolveClassPlan {
  u32 classes = 0;  // gfx::ResolveClass bits the resolve draws; 0: the one fullscreen draw
  u32 plain = 0;    // of them, the ones drawn by `plain_module`
  gfx::PipelineHandle classify;
  gfx::PipelineHandle module;        // the scene's own resolve module, depth-equal
  gfx::PipelineHandle plain_module;  // the same combination without water, depth-equal
  // R287 (`renderer.resolve.class_fold`): where valid, the class drawn by `module` is drawn by its
  // own pipeline instead, the class a constant of it (R373: or the class's own module's pipeline,
  // `renderer.resolve.class_module`); null handles leave `module`.
  const gfx::PipelineHandle* folded = nullptr;
};

// What a frame knows that decides its plan.
struct ResolveClassFrame {
  ResolveClassMode mode = ResolveClassMode::Off;  // the tunable, this frame
  bool water = false;      // the scene has a water material: the two water classes exist
  bool open_sea = false;   // an open body: any pixel may be the sea's, so every class needs water
  // W370 (`renderer.water.underwater`): under a body's surface every pixel is the water's.
  bool underwater = false;
  bool resample = false;   // a Panini view: the resolve reads a source pixel the map names
  bool measuring = false;  // a stop word (R115): the frame is a measurement's, drawn by one module
  // The one draw's pipeline exists. A renderer made under `draws` or `modules` builds none (the
  // driver would compile the resolve's module a second time beside the split's), so a frame of
  // such a renderer is never the one draw: `off` then draws as `draws`.
  bool one_draw = true;
  // The split's own measurement switch (settings.h, `ResolveClassMeasure`).
  u32 mask = gfx::k_resolve_class_all;
};

// What a mode is on a scene: `auto` is `draws` where the scene holds alpha-tested materials (the
// leaves: classes that interleave at the pixel's scale, which is what the split returns) and the
// one draw everywhere else, where the split would cost its classify pass for nothing. Every other
// mode is itself.
constexpr ResolveClassMode resolve_class_mode_for(ResolveClassMode asked, bool foliage) noexcept {
  if (asked != ResolveClassMode::Auto) return asked;
  return foliage ? ResolveClassMode::Draws : ResolveClassMode::Off;
}
// Whether a renderer made under that mode builds the one draw's pipeline: `off` has nothing else,
// and `cycle` draws it every third block of frames.
constexpr bool resolve_one_draw_built(ResolveClassMode made) noexcept {
  return made == ResolveClassMode::Off || made == ResolveClassMode::Cycle;
}

// The plan of one frame from the pipelines that exist: nothing without the classify pass and the
// module's depth-equal pipeline (a renderer made under `off`), every class the scene can hold
// otherwise, and under `modules` the classes that cannot touch water by the plain module — unless
// the scene has an open sea (an empty pixel and a pixel below the level are the sea's), the view
// resamples (the classify pass and the resolve would each have to map a pixel to the same source
// pixel in two shaders' arithmetic), or the frame is a measurement's.
ResolveClassPlan plan_resolve_classes(const ResolveClassFrame& frame, gfx::PipelineHandle classify,
                                      gfx::PipelineHandle module,
                                      gfx::PipelineHandle plain_module) noexcept;

// One view's resolve as a draw per class of `plan`: the fullscreen triangle at each class's depth
// (the viewport's depth range; the rectangle with the renderer's y flip, as every pass sets it),
// the plain module's classes first. The bindless set and the push block are bound by the caller.
// R406: with `zones` (the renderer's timer, given only under `renderer.frame.zones`), each class's
// draw is a zone of its own inside the caller's `resolve` zone, named by its class and view
// (`resolve_class_zone_name`); null, nothing is recorded.
void record_resolve_class_draws(gfx::CommandList commands, const ResolveClassPlan& plan, u32 x,
                                u32 y, u32 width, u32 height, gfx::GpuTimer* zones = nullptr,
                                u32 view = 0);
// The zone a class's draw is timed in, for a view: `resolve sky` for view 0 (as the resolve's own
// zone is `resolve`), `resolve sky.1` for view 1, and so on; "" past the classes or the views.
const char* resolve_class_zone_name(u32 resolve_class, u32 view) noexcept;

}  // namespace engine::renderer
