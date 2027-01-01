#pragma once

// **A scene's pipelines as descriptions** (roadmap R383; renderer.md, "Where pipelines are
// created"; docs/experiments/pipelines-before-the-first-frame.md, section 7).
//
// `describe_scene_pipelines` is what `SceneRenderer::create_pipelines` creates, as data: every
// pipeline's stages (a module's name and an entry point, and a fragment stage's where there is
// one), its push-constant block, whether it takes the bindless set, its attachments' formats and
// depth state, its specialization, and the renderer's slot it fills. It reads the scene's facts,
// the settings resolved against the device and the settings read at the load, and nothing else:
// no device, no module, no scene. `create_pipelines` creates what it returns and nothing more, so
// whoever else asks it — a worker that compiles the list before the upload — asks for the very
// pipelines the renderer will, with the same descriptions, and the two cannot drift apart.
//
// What it does not describe: the resolve's class split (R151, `create_resolve_class_pipelines`, a
// diagnostic the early compile never starts), the frame passes' linear twin and the encode, the
// sky's tables, the overlay and the passes the load registers (`scene_pipeline_list` names those).
// A module's handle and the bindless set's pipeline layout are the caller's: a description names
// the module, and the layout is the one every scene's set is made with
// (`GpuScene::bindless_config`), which a worker's set of the same configuration shares (Vulkan's
// layout compatibility, early_pipelines.h).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>

namespace engine::renderer {

// The cascaded maps' depth atlas: 32-bit float, because a cascade's depth range is the scene's
// extent along the light — kilometres on the desert overlook — and 16 bits of that is 8 cm.
inline constexpr gfx::Format k_shadow_depth_format = gfx::Format::D32Sfloat;

// The renderer's pipeline a description fills (`SceneRenderer`'s own table, one name a member;
// `record_*` and `cache` take `ScenePipelineDesc::index` as well).
enum class ScenePipelineSlot : u8 {
  deform,
  deform_cache,
  deform_alloc_tiles,
  deform_alloc_scan,
  deform_alloc_place,
  // W241: a live body's levels fitted to its state (live_fit.h).
  live_fit_pyramid,
  live_fit_spans,
  live_fit_write,
  motion,
  clas_chunks,
  tlas_references,
  blas_compact,
  records,
  record_count,
  record_ranges,
  record_keep_cut,
  record_keep_ties,
  record_keep_fine,
  record_kept_count,
  record_kept,
  record_emit,
  cache,
  pair_expand,
  pair_shift,
  pair_expand_runs,
  trace,
  half_sun,
  sun_pass,
  gi_sample,
  gi_shade,
  gi_fold,
  vertex_fallback,
  expand,
  direct,
  hardware,
  shadow,
  shadow_fallback,
  hardware_masked,
  shadow_masked,
  vertex_fallback_masked,
  vertex_masked,
  shadow_fallback_masked,
  vertex,
  software,
  fold,
  cull,
  cull_instances,
  cull_items,
  mesh_bounds,
  cull_nodes,
  cull_node_instances,
  cull_node_measure,
  cull_node_guard,
  hiz,
  resolve,
  // R226: a traced frame's drawn-only entries by the mesh rasterizer, and the alpha-tested pairs
  // of the same entries (`renderer.trace.raster_drawn_only`; cluster_mesh_drawn_only.slang).
  drawn_only,
  drawn_only_masked,
  // R380: the water's reflection in a pass of its own (`renderer.water.reflect_pass`;
  // water_reflect_pass.slang).
  water_reflect,
};

enum class ScenePipelineKind : u8 { compute, graphics, mesh };

struct ScenePipelineDesc {
  ScenePipelineSlot slot = ScenePipelineSlot::vertex;
  u8 index = 0;  // the variant of `record_*` (0 plain, 1 cached) or the cache's pass
  ScenePipelineKind kind = ScenePipelineKind::compute;
  // A compute pipeline's module and entry; a graphics pipeline's vertex stage; a mesh pipeline's
  // mesh stage. Names in the shader library, string literals.
  const char* module = nullptr;
  const char* entry = nullptr;
  // The fragment stage's, or a null module for none (a cascade's depth-only draw, and every
  // compute); a depth-only vertex draw keeps the picture's entry name, as its request always had.
  const char* fragment_module = nullptr;
  const char* fragment_entry = nullptr;
  u32 push_bytes = 0;         // a compute pipeline's push-constant block
  bool bindless_set = false;  // a compute pipeline that takes the bindless set's layout as set 0
  gfx::Format color_format = gfx::Format::Undefined;
  gfx::Format depth_format = gfx::Format::Undefined;
  bool depth_test = false;
  bool depth_write = false;
  gfx::Specialization specialization;
};

// The constants the half-rate sun pass, the sun pass and the bounce share with the resolve (R126,
// R283, R69): the foliage and light-cap words, the declared reflectance, the projection, the
// puddles a scene states (W409) and the ground's snow on things where it lays it (W410).
gfx::Specialization scene_fact_specialization(const ScenePipelineFacts& facts) noexcept;
// The sun pass's (R283): the word it shares with the half-rate pass (`facts_word`: those, and the
// sun's disc where it is on, R455), the word that keeps it off the water the resolve shades by the
// water's model, the decals' (R467), since any surface's normal may be a decal's, and the detail
// map's (R468), which may tilt one. The one function both makers of that pass take, the load's list
// and the pipeline queue (scene_renderer_queue.cpp), so a pass made again for a tile's facts is the
// pass it replaces.
gfx::Specialization sun_pass_specialization(const gfx::Specialization& facts_word,
                                            const ScenePipelineFacts& facts) noexcept;
// The bounce's sample (R347, R389): the one bit of the resolve's word it reads, the lamps at its
// hits and their webs, only where its hits are lit by lamps at all. `gi_diagnose`
// (`ResolvedSettings::gi_sample_word`): the terms out of this pipeline alone (R431), the hit's read
// by one probe (R562) and over two levels (R591); 0 adds no constant, so the pipeline is described
// as it was without it.
// No default, so that no caller leaves it out.
gfx::Specialization scene_gi_sample_specialization(const ScenePipelineFacts& facts, u32 diagnose,
                                                   u32 gi_diagnose) noexcept;
// The same with everything the settings say of it, as the renderer makes it: the word above, and
// the hit's sky ray (R586) and coarser start (R588), a constant each given only while it is on.
gfx::Specialization scene_gi_sample_specialization(const ScenePipelineFacts& facts, u32 diagnose,
                                                   const ResolvedSettings& resolved) noexcept;
// The bounce's sample pass: its module, by the ground's layers and `renderer.gi.split` (R564), and
// its entry.
const char* scene_gi_sample_module(bool terrain, bool split) noexcept;
const char* scene_gi_sample_entry(bool split) noexcept;

// What `create_pipelines` creates for these facts and settings, in the order it records them.
// `options.diagnose` and `options.classes` are read (the resolve's word, and whether it is one
// draw); `color_format` is the target's, which the direct path and the resolve draw into.
Vector<ScenePipelineDesc> describe_scene_pipelines(const ScenePipelineFacts& facts,
                                                   const ResolvedSettings& resolved,
                                                   const ScenePipelineOptions& options,
                                                   gfx::Format color_format);

// A description's name as the list and the device's timings give it (`ScenePipeline`): the module,
// two joined by '+' when the fragment stage's is another, and the entry points joined by '/'.
ScenePipeline scene_pipeline_of(const ScenePipelineDesc& desc);

}  // namespace engine::renderer
