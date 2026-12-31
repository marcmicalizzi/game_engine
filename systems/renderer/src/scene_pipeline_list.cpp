// A scene's pipelines, one list (scene_pipeline_list.h; renderer.md, "Where pipelines are
// created"; roadmap R377). Every condition here is `SceneRenderer::create_pipelines`' (and the
// sky's, the overlay's, the frame passes' and `create_motion`'s) read off the same facts and
// settings; the renderer's case holds the device's creations equal to it on scenes that reach each
// branch, so a pipeline added there and not here fails a case rather than a frame.
#include "resolve_classes.h"

#include <domain/gfx/lamp_picture.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gi_read_one.h>
#include <systems/renderer/highlight_occlusion.h>
#include <systems/renderer/lamp_shadow_maps.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/texture_hit_floor.h>
#include <systems/renderer/vertex_colors.h>
#include <systems/renderer/water_caps.h>
#include <systems/renderer/water_channel_flume.h>
#include <systems/renderer/water_eye.h>
#include <systems/renderer/water_live_detail.h>
#include <systems/renderer/water_live_slope.h>
#include <systems/renderer/water_march.h>
#include <systems/renderer/water_reach.h>
#include <systems/renderer/water_reflect.h>
#include <systems/renderer/water_refract.h>
#include <systems/renderer/wet_surfaces.h>

#include <string>
#include <utility>

namespace engine::renderer {

namespace {

void add(Vector<ScenePipeline>& out, const char* shader, const char* entry) {
  ScenePipeline p;
  p.shader = shader;
  p.entry = entry;
  out.push_back(std::move(p));
}

}  // namespace

void scene_tint_specialize(gfx::Specialization& spec, bool tinted) noexcept {
  if (tinted) spec.set(gfx::k_spec_scene_tint, 1u);
}

void scene_coat_specialize(gfx::Specialization& spec, bool coated) noexcept {
  if (coated) spec.set(gfx::k_spec_scene_coat, 1u);
}

void scene_unshadowed_specialize(gfx::Specialization& spec, bool unshadowed) noexcept {
  if (unshadowed) spec.set(gfx::k_spec_scene_unshadowed_lamps, 1u);
}

void scene_lamp_pictures_specialize(gfx::Specialization& spec, bool pictured) noexcept {
  if (pictured) spec.set(gfx::k_spec_scene_lamp_pictures, 1u);
}

ResolvePipelineChoice resolve_pipeline_choice(const ScenePipelineFacts& facts, bool shadows,
                                              u32 diagnose) noexcept {
  ResolvePipelineChoice out;
  out.module = resolve_module_name(shadows, facts.water, facts.terrain, facts.stochastic);
  out.specialization =
      resolve_diagnosed(resolve_specialization(facts.foliage, facts.light_cap, facts.specular,
                                               facts.reflect, facts.transmit, facts.projection),
                        diagnose);
  // R253 (`renderer.reflect.cut_m`, 0): only where the resolve traces and a material may reflect;
  // at 0 every pipeline's words are the ones they were.
  surface_reflect_cut_specialize(out.specialization, shadows && facts.reflect);
  // W369 (`renderer.water.refract_objects`, on): only the traced water modules declare it, so
  // only their pipelines carry it; off, every pipeline's word is the one it was.
  if (shadows && facts.water && water_refract_objects_tunable())
    out.specialization.set(gfx::k_spec_water_refract_objects, 1u);
  // W365 (`renderer.water.live_flume_slope`, off): the water modules of a scene with a live body,
  // whose word says so (`gfx::k_resolve_diagnose_water_live`); off, nothing is set.
  water_live_flume_specialize(out.specialization, facts.water, diagnose);
  // R274 (`renderer.water.live_detail`, off): the same pipelines; off, nothing is set.
  water_live_detail_specialize(out.specialization, facts.water, diagnose);
  // R270 (`renderer.glass.share`, off): every module declares it, traced or not.
  if (facts.pane_share) out.specialization.set(gfx::k_spec_transmit_share, 1u);
  // W373 (`renderer.water.shore_fade`, `baked`): every water module declares it, traced or not;
  // set only off the default, so at the default every pipeline's word is the one it was.
  water_shore_fade_specialize(out.specialization, facts.water);
  // R462 (`renderer.water.march_steps`, 0): the untraced water modules' `_march` twin with the
  // walk's constant; off, the module and the word are the ones above.
  const char* const march =
      water_march_module(facts.water, shadows, facts.terrain, facts.stochastic);
  if (march != nullptr) {
    out.module = march;
    water_march_specialize(out.specialization, facts.water, shadows);
  }
  // W445 (`renderer.textures.hit_floor`, off): the modules that shade what a ray met, traced or
  // walked; off, nothing is set.
  texture_hit_floor_specialize(out.specialization, shadows || march != nullptr);
  // R330: on every water module's pipeline too, where the scene holds the table that
  // `renderer.water.wet_reach` (off) builds, so no pipeline reads a table that is not there.
  water_wet_reach_specialize(out.specialization, facts.water && facts.wet_reach);
  // W133: the same, where an open body carries the record `renderer.water.whitecaps` (off) writes.
  water_whitecaps_specialize(out.specialization, facts.water && facts.whitecaps);
  // W370 (`renderer.water.underwater`, off): every water module declares it; off, no word moves.
  water_underwater_specialize(out.specialization, facts.water);
  // G245 (`renderer.sward.vertex_shade`, off): every module declares it; off, nothing is set.
  sward_shade_specialize(out.specialization);
  sward_card_law_specialize(out.specialization);  // G305 (`renderer.sward.card_law`, off): the same
  // R458 (`renderer.ambient.highlight`, off): every module declares it; off, nothing is set.
  highlight_occlusion_specialize(out.specialization);
  // R585 (`renderer.gi.resolve_read_one`, off): the traced modules declare it, and the water's
  // reflection pass, which takes this word, reads a hit as the resolve would; off, nothing is set.
  gi_resolve_read_one_specialize(out.specialization, shadows);
  // R461 (`renderer.shadow.lamp_maps`, off): the untraced modules alone declare it.
  lamp_maps_specialize(out.specialization, shadows);
  // R455 (`renderer.shadow.sun_disc`, off, as the load read it): every module that traces.
  sun_disc_specialize(out.specialization, shadows && facts.sun_disc);
  // R380: on the traced water modules' pipelines, where the renderer draws the reflection in a pass
  // of its own (`renderer.water.reflect_pass`, off), so no pipeline reads planes no pass wrote.
  water_reflect_pass_specialize(out.specialization, water_reflect_pass_made(facts, shadows));
  // R244: on every module, where the scene holds colours (`renderer.material.vertex_color`, off).
  vertex_color_specialize(out.specialization, facts.vertex_color);
  scene_tint_specialize(out.specialization, facts.tint);  // R261
  // R464: a lamp that casts no shadow; the maps and the unshadowed tier ask no ray toward one.
  scene_unshadowed_specialize(out.specialization, shadows && facts.unshadowed_lamps);
  // W387 (`renderer.water.channel_flume`, off): on every water module's pipeline, only while on.
  water_channel_flume_specialize(out.specialization, facts.water);
  scene_coat_specialize(out.specialization, facts.coat);  // R469 (`renderer.material.clear_coat`)
  scene_lamp_pictures_specialize(out.specialization, facts.lamp_pictures);  // R459
  scene_wet_specialize(out.specialization, facts.wet);    // W408
  scene_standing_water_specialize(out.specialization, facts.standing_water);  // W409
  scene_snow_specialize(out.specialization, facts.snow);  // W410
  decals_specialize(out.specialization, facts.decals);    // R467: on every module, with a decal
  detail_map_specialize(out.specialization, facts.detail_map);  // R468: on every module
  // R576 (`renderer.debug.dark_room_terms`, 0), a diagnosis: every module declares it; at 0 nothing
  // is set.
  dark_room_specialize(out.specialization);
  return out;
}

bool water_reflect_pass_made(const ScenePipelineFacts& facts, bool shadows) noexcept {
  return shadows && facts.water && facts.water_reflect_pass;
}

ResolvePipelineChoice water_reflect_pass_choice(const ScenePipelineFacts& facts,
                                                u32 diagnose) noexcept {
  ScenePipelineFacts traced = facts;
  traced.water_reflect_pass = false;
  ResolvePipelineChoice out = resolve_pipeline_choice(traced, true, diagnose);
  out.module = water_reflect_pass_module(facts.terrain, facts.stochastic);
  return out;
}

Vector<ScenePipeline> scene_pipeline_list(const ScenePipelineFacts& facts,
                                          const ResolvedSettings& resolved,
                                          const ScenePipelineOptions& options) {
  Vector<ScenePipeline> out;
  const bool direct = resolved.direct;
  const bool mesh_pipeline = !resolved.direct && !resolved.vertex_path && !resolved.ray_path &&
                             resolved.settings.raster != RasterMode::Software;
  const bool indexed = resolved.vertex_indexed;
  // The deformed-vertex pool's passes.
  if (resolved.deform_pass) {
    const char* deform = facts.trail ? "deform_trail" : "deform";
    const char* alloc = facts.trail ? "deform_alloc_trail" : "deform_alloc";
    add(out, deform, "deform_main");
    if (facts.morphed) add(out, deform, "deform_cache_main");
    add(out, alloc, "deform_alloc_tiles_main");
    add(out, alloc, "deform_alloc_scan_main");
    add(out, alloc, "deform_alloc_place_main");
  }
  // A live body's levels fitted to its state (W241), under `renderer.water.live_levels`.
  if (facts.live_fit) {
    add(out, "live_fit", "live_fit_pyramid_main");
    add(out, "live_fit", "live_fit_spans_main");
    add(out, "live_fit", "live_fit_write_main");
  }
  if (resolved.reconstruction_inputs) add(out, "motion", "motion_main");
  // The ray tracing chain: its records in their plain variant, and the cached one beside it with
  // the resident cluster structure cache (R106), whose four passes come from the same module.
  if (resolved.rt_chain) {
    const char* records = facts.trail ? "clas_records_trail" : "clas_records";
    add(out, "clas_chunks", "clas_chunks_main");
    add(out, "tlas_references", "tlas_references_main");
    add(out, "tlas_references", "blas_compact_main");
    // R321 (measurement only): the bucketing pass from the module without the field kinds.
    const char* bucket = facts.trail ? "clas_records_trail_field_out" : "clas_records_field_out";
    add(out, resolved.trace_field_out ? bucket : records, "records_main");
    const u32 variants = facts.rt_cache ? 2u : 1u;
    for (u32 v = 0; v < variants; ++v) {
      add(out, records, v == 0 ? "ranges_count_main" : "ranges_count_cached_main");
      add(out, records, v == 0 ? "ranges_main" : "ranges_cached_main");
      add(out, records, "keep_cut_main");
      add(out, records, "keep_ties_main");
      add(out, records, "keep_fine_main");
      add(out, records, v == 0 ? "ranges_kept_count_main" : "ranges_kept_count_cached_main");
      add(out, records, v == 0 ? "ranges_kept_main" : "ranges_kept_cached_main");
      add(out, records, v == 0 ? "emit_main" : "emit_cached_main");
    }
    if (facts.rt_cache) {
      add(out, records, "cache_scan_main");
      add(out, records, "cache_evict_main");
      add(out, records, "cache_assign_main");
      add(out, records, "cache_references_main");
    }
  }
  if (facts.dynamic) {
    add(out, "pair_expand", "pair_expand_main");
    add(out, "pair_expand", "pair_shift_main");
    add(out, "pair_expand", "pair_expand_runs_main");
  }
  if (resolved.ray_path) {
    add(out, "ray_visibility", resolved.trace_tie_count ? "trace_count_main" : "trace_main");
  }
  // R226: the drawn-only entries' mesh draw over the trace, and its masked variant.
  if (resolved.trace_raster_drawn_only) {
    add(out, "cluster_mesh_drawn_only", "mesh_drawn_only_main/fs_visibility");
    if (facts.masked)
      add(out, "cluster_mesh_drawn_only", "mesh_drawn_only_main_masked/fs_visibility_masked");
  }
  if (resolved.shadows) {
    add(out, "resolve_half_sun", "half_sun_main");
    if ((options.diagnose & gfx::k_resolve_diagnose_sun_pass) != 0u) {
      if (resolved.sun_alternate)  // R162
        add(out, "sun_alternate", "sun_alternate_main");
      else
        add(out, "resolve_half_sun", "sun_pass_main");
    }
    // R380: the water's reflection in a pass of its own, by the resolve's module's own difference.
    if (facts.water && facts.water_reflect_pass && !direct) {
      const char* reflect = "water_reflect_pass";
      if (facts.terrain && facts.stochastic) {
        reflect = "water_reflect_pass_terrain_stochastic";
      } else if (facts.terrain) {
        reflect = "water_reflect_pass_terrain";
      } else if (facts.stochastic) {
        reflect = "water_reflect_pass_stochastic";
      }
      add(out, reflect, "water_reflect_main");
    }
  }
  if (resolved.gi_mode != GiMode::Off) {
    const char* gi = facts.terrain ? "gi_update_terrain" : "gi_update";
    const char* sample = scene_gi_sample_module(facts.terrain, resolved.gi_split);
    add(out, sample, scene_gi_sample_entry(resolved.gi_split));
    if (resolved.gi_split) add(out, sample, "gi_shade_main");
    add(out, gi, "gi_fold_main");
  }
  // The rasterizers. The vertex path's indexed draw has its own module, a fallback whose fragment
  // stage is `cluster_vertex`'s, and the expand pass.
  const char* vertex = indexed ? "cluster_vertex_indexed" : "cluster_vertex";
  if (indexed) {
    add(out, "cluster_vertex_indexed+cluster_vertex", "vs_cluster_fallback/fs_visibility");
    add(out, "vertex_expand", "expand_main");
  }
  if (direct) add(out, "cluster_mesh", "mesh_main/fs_color");
  if (mesh_pipeline) add(out, "cluster_mesh", "mesh_main/fs_visibility");
  // The cascaded maps: the picture's own rasterizer with no fragment stage.
  if (resolved.csm) {
    if (mesh_pipeline) {
      add(out, "cluster_mesh", "mesh_main");
    } else {
      add(out, vertex, indexed ? "vs_cluster_indexed" : "vs_cluster");
      if (indexed) add(out, "cluster_vertex_indexed", "vs_cluster_fallback");
    }
  }
  // The masked variants, only for a scene with an alpha-tested material.
  if (facts.masked && (mesh_pipeline || resolved.vertex_path)) {
    if (mesh_pipeline) {
      add(out, "cluster_mesh", "mesh_main_masked/fs_visibility_masked");
      if (resolved.csm) add(out, "cluster_mesh", "mesh_main_masked/fs_mask_depth");
    } else if (indexed) {
      add(out, "cluster_vertex_indexed",
          "vs_cluster_fallback_masked/fs_visibility_fallback_masked");
      add(out, "cluster_vertex_indexed", "vs_cluster_indexed_masked/fs_visibility_indexed_masked");
      if (resolved.csm) {
        add(out, "cluster_vertex_indexed", "vs_cluster_indexed_masked/fs_mask_depth_indexed");
        add(out, "cluster_vertex_indexed", "vs_cluster_fallback_masked/fs_mask_depth_fallback");
      }
    } else {
      add(out, "cluster_vertex", "vs_cluster_masked/fs_visibility_masked");
      if (resolved.csm) add(out, "cluster_vertex", "vs_cluster_masked/fs_mask_depth");
    }
  }
  // What every renderer makes: the picture's vertex draw, the software rasterizer, the fold, the
  // cull pass's entries and the Hi-Z.
  add(out, vertex,
      indexed ? "vs_cluster_indexed/fs_visibility_indexed" : "vs_cluster/fs_visibility");
  add(out, "cluster_sw_raster", "sw_raster_main");
  add(out, "fold_args", "fold_args_main");
  add(out, "cluster_cull", indexed ? "cull_vertex_main" : "cull_main");
  add(out, "cluster_cull", "cull_instances_main");
  add(out, "cluster_cull", indexed ? "cull_items_vertex_main" : "cull_items_main");
  add(out, "cluster_cull", "mesh_bounds_main");
  add(out, "cluster_cull", "cull_nodes_main");
  add(out, "cluster_cull", "cull_node_instances_main");
  add(out, "cluster_cull", "cull_node_measure_main");
  add(out, "cluster_cull", "cull_node_guard_main");
  add(out, "hiz_build", "hiz_build_main");
  // The resolve: the one draw (made early on its worker or here), the class split's pipelines
  // (R151), and with a frame pass the same at the linear format, with the encode.
  const ResolvePipelineChoice resolve =
      resolve_pipeline_choice(facts, resolved.shadows, options.diagnose);
  const ResolveClassMode mode = resolve_class_mode_for(options.classes, facts.masked);
  if (resolve_one_draw_built(mode) || direct) add(out, resolve.module, "vs_fullscreen/fs_resolve");
  if (mode != ResolveClassMode::Off && !direct) {
    add(out, facts.water ? "resolve_classify_water" : "resolve_classify",
        "vs_classify/fs_classify");
    const char* plain =
        facts.water && mode != ResolveClassMode::Draws
            ? resolve_module_name(resolved.shadows, false, facts.terrain, facts.stochastic)
            : nullptr;
    for (u32 f = 0; f < (options.frame_passes ? 2u : 1u); ++f) {
      if (options.class_fold) {
        for (u32 c = 0; c < gfx::k_resolve_classes; ++c) {
          if (!facts.water && (gfx::k_resolve_class_water_mask & (1u << c)) != 0) continue;
          add(out, resolve.module, "vs_fullscreen/fs_resolve");
        }
      } else {
        add(out, resolve.module, "vs_fullscreen/fs_resolve");
      }
      if (plain != nullptr) add(out, plain, "vs_fullscreen/fs_resolve");
    }
  }
  if (options.frame_passes) {
    add(out, resolve.module, "vs_fullscreen/fs_resolve");
    // R472: with a look, the encode's fragment stage is the look's module.
    if (resolved.look) {
      const std::string name = std::string("frame_encode+") + frame_encode_look_module(resolved);
      add(out, name.c_str(), "vs_encode/fs_encode_look");
    } else {
      add(out, frame_encode_module(resolved), "vs_encode/fs_encode");
    }
  }
  // The sky's tables (sky.h), only where the scene names a sky.
  if (facts.sky) {
    add(out, "sky_luts", "transmittance_main");
    add(out, "sky_luts", "multiscatter_main");
    add(out, "sky_luts", "sky_view_main");
    add(out, "sky_luts", "aerial_main");
    add(out, "sky_luts", "sky_frame_main");
    // A sky that declares a glow (W350): its transfer once a scene and its rows.
    if (facts.sky_glow) {
      add(out, "sky_luts", "glow_transfer_main");
      add(out, "sky_luts", "glow_main");
    }
  }
  // The overlay's two (overlay.h): into the target's format and into the UI layer's.
  add(out, "overlay", "vs_overlay/fs_overlay");
  add(out, "overlay", "vs_overlay/fs_overlay");
  // The passes the load registers (`SceneRenderer::create_motion`).
  if (options.exposure) {
    add(out, "exposure", "exposure_histogram_main");
    add(out, "exposure", "exposure_adapt_main");
  }
  if (options.white_sky) add(out, "white_balance", "white_balance_main");  // R391
  if (options.texture_feedback) add(out, "texture_feedback", "texture_feedback_main");
  if (options.texture_residency) add(out, "texture_feedback", "texture_feedback_main");
  if (options.accumulation) add(out, "accumulate", "accumulate_main");
  if (resolved.glare != Glare::Off) {  // R473
    add(out, "glare", "glare_halve_main");
    add(out, "glare", "glare_double_main");
    add(out, "glare", "glare_main");
  }
  return out;
}

}  // namespace engine::renderer
