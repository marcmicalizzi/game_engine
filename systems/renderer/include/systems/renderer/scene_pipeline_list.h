#pragma once

// **A scene's pipelines, one list** (roadmap R377, the first stage of R374's design; renderer.md,
// "Where pipelines are created"; docs/experiments/pipelines-before-the-first-frame.md, section 1).
//
// The list is a function of three things and nothing else:
//   - **the scene's facts** (`ScenePipelineFacts`): what its content declares that keys a pipeline
//     — the material flags that pick the resolve's module and its specialization, alpha-tested
//     materials, morph targets, a streamed world, the walker's trail, the cluster structure cache,
//     the lights' cap, a sky. Today they are the GPU scene's flags after the load, or the early
//     compile's prediction of the same from the scene file (`predict_resolve_variant`); R378 reads
//     them from a record the content build writes;
//   - **the device**, through the settings resolved against it (`ResolvedSettings`: the raster
//     path, the vertex path's indexed draw, the ray path, the cascaded maps, the deform pool, the
//     chain, the bounce, the reconstruction's inputs);
//   - **the settings read at the load** (`ScenePipelineOptions`): the resolve's diagnostic word,
//     the resolve's class mode, and which frame passes the load registers.
//
// **The resolve is chosen in one place** (`resolve_pipeline_choice`): the early compile, the
// renderer's creation and the frame passes' linear twin all take its module and its
// specialization from it, so the pipeline the early compile starts and the one the renderer asks
// for cannot be chosen by two copies of a rule. The rest of the list names what
// `SceneRenderer::create_pipelines`, the sky, the overlay, the frame passes and the passes the load
// registers create, and the renderer's case (`scene_pipeline_list_tests.cpp`) holds the device's
// creations equal to it. The bakes (`alpha_coverage`, `opacity_micromap_bake`) are made and used at
// the load, in the same breath, and are not the list's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <systems/renderer/settings.h>

#include <string>

namespace engine::renderer {

// What a scene's content declares that keys its pipelines.
struct ScenePipelineFacts {
  bool water = false;        // a water material (`GpuScene::has_water`)
  bool terrain = false;      // a layered ground's material (`has_terrain_materials`)
  bool stochastic = false;   // a stochastic mesh material (`has_stochastic_materials`)
  bool foliage = false;      // foliage optics (`has_foliage_materials`, R177)
  bool light_cap = false;    // more lights than the shadow rays' cap (`scene_light_cap`, R213)
  bool specular = false;     // a declared reflectance (`has_specular_materials`, R234)
  bool reflect = false;      // a smooth material (`has_reflective_materials`, R71)
  bool transmit = false;     // a material seen through (`has_transmitting_materials`, R235)
  bool pane_share = false;   // a pane gives up its share (`gives_transmitted_share`, R270)
  bool projection = false;   // a projected material (`has_projected_materials`, R236)
  bool masked = false;       // an alpha-tested material (`has_masked`)
  bool morphed = false;      // morph targets (`GpuScene::morphed`)
  bool dynamic = false;      // instances that come and go (`GpuScene::dynamic`)
  bool trail = false;        // the walker's trail (`GpuScene::trail().on()`, W222)
  bool rt_cache = false;     // the resident cluster structure cache (`GpuScene::rt_cache`)
  bool sky = false;          // a sky the scene names (`SkyPass::active`)
  bool sky_adapted = false;  // that sky asks for the eye's adaptation (`SkyExposure::Adapted`)
  bool sky_glow = false;     // that sky declares a lit region's glow (`SkyPass::has_glow`, W350)
  bool wet_reach = false;    // the wet ground's reach table is held (`GpuScene::water_reach`, R330)
  // The renderer draws the water's reflection in a pass of its own (R380): not the scene's word but
  // the renderer's, read once from `renderer.water.reflect_pass` and refused where it cannot be
  // (`SceneRenderer::water_reflect_pass_built`), so the pass and the resolve that reads it agree.
  bool water_reflect_pass = false;
  bool vertex_color = false;  // the meshes' colours are held (`SceneData::vertex_colors`, R244)
  bool tint = false;          // an instance declares a tint (`SceneData::tinted`, R261)
  bool snow = false;          // the ground's snow lies on things (`GpuScene::has_snow_cover`, W410)
  bool whitecaps = false;     // an open body carries whitecaps (`water_whitecaps_held`, W133)
  bool live_fit = false;      // a live body's levels are fitted to its state (live_fit.h, W241)
  bool coat = false;          // a clear coat (`has_coated_materials`, R469)
  bool unshadowed_lamps = false;  // a lamp the frame lights casts no shadow (R464)
  bool lamp_pictures = false;  // a lamp the frame lights throws a picture (`scene_light_bits`, R459)
  // The sun's disc is sampled (R455): the renderer's word as R380's is, `renderer.shadow.sun_disc`
  // read once at the load, so a pipeline made later in play carries what the loaded ones do.
  bool sun_disc = false;
  bool wet = false;           // a surface the rain has wet (`wet_surfaces_held`, W408)
  bool standing_water = false;  // the scene states puddles (`standing_water_stated`, W409)
  bool decals = false;        // the scene lists a decal (`SceneData::decals`, R467)
  bool detail_map = false;    // a material wears a detail map (`GpuScene::has_detail_maps`, R468)
  bool operator==(const ScenePipelineFacts&) const noexcept = default;
};

// The resolve's module and its specialization (R177, R213, R234, R71, R235, R236, R283).
struct ResolvePipelineChoice {
  // Its name in the shader library (`resolve_module_name`, or R462's `water_march_module`).
  const char* module = nullptr;
  gfx::Specialization specialization;
};
ResolvePipelineChoice resolve_pipeline_choice(const ScenePipelineFacts& facts, bool shadows,
                                              u32 diagnose) noexcept;
// Whether these facts and shadows make the water's reflection pass (R380), and the pass's module
// and specialization: the resolve's own word without the constant that makes it read the pass, so
// a hit is shaded by the terms the resolve would have shaded it by.
bool water_reflect_pass_made(const ScenePipelineFacts& facts, bool shadows) noexcept;
ResolvePipelineChoice water_reflect_pass_choice(const ScenePipelineFacts& facts,
                                                u32 diagnose) noexcept;
// R261: `gfx::k_spec_scene_tint` where an instance of the scene declares a tint, and `spec` as it
// was otherwise: the one rule the choice above, the resolve's class folds, the bounce's sampling
// pass and the reference path tracer take, so no reader of a tinted scene is made without it.
void scene_tint_specialize(gfx::Specialization& spec, bool tinted) noexcept;
// R469: `gfx::k_spec_scene_coat` where a material of the scene holds a clear coat, by the same rule
// and for the same four readers.
void scene_coat_specialize(gfx::Specialization& spec, bool coated) noexcept;
// R464: `gfx::k_spec_scene_unshadowed_lamps` where a lamp the frame lights casts no shadow
// (`SceneLightBits::unshadowed`), and `spec` as it was otherwise. The choice above and the
// resolve's class folds take it only where they trace, since no map and no unshadowed tier asks a
// ray toward a lamp; the bounce's sampling pass and the path tracer trace whenever they run.
void scene_unshadowed_specialize(gfx::Specialization& spec, bool unshadowed) noexcept;
// R459: `gfx::k_spec_scene_lamp_pictures` where a lamp the frame lights throws a picture, and `spec`
// as it was otherwise; taken in the same four places, since each reads a lamp's light.
void scene_lamp_pictures_specialize(gfx::Specialization& spec, bool pictured) noexcept;

// The output encode's module where the frame has no look (`describe_frame_pass_pipelines` and the
// list alike): the one with the edge filter in it where the filter is on (R478; renderer.md,
// "The edge filter").
constexpr const char* frame_encode_module(const ResolvedSettings& resolved) noexcept {
  return resolved.edge_filter ? "frame_encode_edges" : "frame_encode";
}
// The same where the frame has a look (R472): the fragment stage's module, under `frame_encode`'s
// vertex stage. With the filter on as well it is the one that tones each pixel and then mixes.
constexpr const char* frame_encode_look_module(const ResolvedSettings& resolved) noexcept {
  return resolved.edge_filter ? "frame_encode_look_edges" : "frame_encode_look";
}

// The settings read at the load that choose pipelines beyond the resolved settings.
struct ScenePipelineOptions {
  u32 diagnose = 0;  // `resolve_diagnose_of`: the resolve's word, R283
  // `renderer.resolve.classes` as read when the pipelines are made (`resolve_classes_tunable`),
  // and its fold (`resolve_class_fold_tunable`, R287). R373's class modules
  // (`renderer.resolve.class_module`) are a diagnostic the list does not name.
  ResolveClassMode classes = ResolveClassMode::Off;
  bool class_fold = false;
  // A frame pass the load registers, or an overlay's UI layer: the resolve's linear-format twin,
  // the encode, and the classes' linear twins (`SceneRenderer::linear_wanted`).
  bool frame_passes = false;
  bool exposure = false;           // the eye's adaptation (`exposure_options_from_tunables`)
  bool white_sky = false;          // the white balance from the sky (`white_balance_reads_sky`)
  bool texture_feedback = false;   // `TextureFeedback::path_wanted` names a file
  bool texture_residency = false;  // the scene's textures have a ceiling (`texture_residency_run`)
  bool accumulation = false;       // the engine's own accumulation (`Accumulation` not off)
};

// One pipeline as the device's timings name it (`gfx::PipelineCreation`): the module's name, two
// joined by '+' when a graphics pipeline's stages come from two, and the entry points joined by
// '/'.
struct ScenePipeline {
  std::string shader;
  std::string entry;
  bool operator==(const ScenePipeline&) const noexcept = default;
};

// The list, in no particular order; a pipeline made twice (the record passes' plain and cached
// variants share three entry points) is listed twice.
Vector<ScenePipeline> scene_pipeline_list(const ScenePipelineFacts& facts,
                                          const ResolvedSettings& resolved,
                                          const ScenePipelineOptions& options);

}  // namespace engine::renderer
