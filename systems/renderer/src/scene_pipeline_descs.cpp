// A scene's pipelines as descriptions (scene_pipeline_descs.h; renderer.md, "Where pipelines are
// created"; roadmap R383). Every condition here was `SceneRenderer::create_pipelines`' own, read
// off the same facts and settings: the creation now walks this list, and the off-device case holds
// its names equal to `scene_pipeline_list`'s on every tier, so the hand-written list stays the
// second witness it was.
#include "resolve_classes.h"

#include <domain/gfx/cluster_acceleration.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/gi_cache.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/dark_room.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/snow_cover.h>
#include <systems/renderer/standing_water.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/vertex_colors.h>
#include <systems/renderer/wet_surfaces.h>

#include <string>

namespace engine::renderer {

namespace {

ScenePipelineDesc compute(ScenePipelineSlot slot, const char* module, const char* entry,
                          u32 push_bytes, u8 index = 0) {
  ScenePipelineDesc d;
  d.slot = slot;
  d.index = index;
  d.kind = ScenePipelineKind::compute;
  d.module = module;
  d.entry = entry;
  d.push_bytes = push_bytes;
  return d;
}

// A graphics or mesh pipeline over the bindless set's layout, with no attachment yet.
ScenePipelineDesc raster(ScenePipelineSlot slot, ScenePipelineKind kind, const char* module,
                         const char* entry, const char* fragment_module,
                         const char* fragment_entry) {
  ScenePipelineDesc d;
  d.slot = slot;
  d.kind = kind;
  d.module = module;
  d.entry = entry;
  d.fragment_module = fragment_module;
  d.fragment_entry = fragment_entry;
  return d;
}

// The same into the cascades' atlas: depth tested and written.
ScenePipelineDesc into_atlas(ScenePipelineDesc d) {
  d.depth_format = k_shadow_depth_format;
  d.depth_test = true;
  d.depth_write = true;
  return d;
}

}  // namespace

gfx::Specialization scene_fact_specialization(const ScenePipelineFacts& facts) noexcept {
  gfx::Specialization out = resolve_specialization(facts.foliage, facts.light_cap, facts.specular,
                                                   false, false, facts.projection);
  // W409: here and not at each maker, so the two sun passes, the pipeline queue's own and the
  // bounce's sample are all given it. The bounce shades a puddle a ray meets; the sun passes' module
  // has no layered ground and declares no such constant, which changes nothing there.
  scene_standing_water_specialize(out, facts.standing_water);
  // W410: snow bends the normal the sun pass turns a pixel away by, and lies on what the bounce
  // meets; the half pass, made from the same word, reads nothing of it. Here, so that the pipelines
  // a tile's facts bring (`make_fact_pipelines`) are told as the load's are.
  scene_snow_specialize(out, facts.snow);
  return out;
}

gfx::Specialization sun_pass_specialization(const gfx::Specialization& facts_word,
                                            const ScenePipelineFacts& facts) noexcept {
  gfx::Specialization out =
      resolve_diagnosed(facts_word, facts.water ? gfx::k_resolve_diagnose_pass_water : 0u);
  decals_specialize(out, facts.decals);  // R467: any normal may be a decal's
  detail_map_specialize(out, facts.detail_map);  // R468: it tilts a normal
  return out;
}

const char* scene_gi_sample_module(bool terrain, bool split) noexcept {
  if (split) return terrain ? "gi_split_terrain" : "gi_split";
  return terrain ? "gi_update_terrain" : "gi_update";
}
const char* scene_gi_sample_entry(bool split) noexcept {
  return split ? "gi_trace_main" : "gi_sample_main";
}

gfx::Specialization scene_gi_sample_specialization(const ScenePipelineFacts& facts, u32 diagnose,
                                                   u32 gi_diagnose) noexcept {
  const u32 lamps = (diagnose & gfx::k_resolve_diagnose_hit_lamps) != 0u
                        ? (gfx::k_resolve_diagnose_hit_lamps | gfx::k_resolve_diagnose_webs)
                        : 0u;
  gfx::Specialization out = resolve_diagnosed(scene_fact_specialization(facts), diagnose & lamps);
  vertex_color_specialize(out, facts.vertex_color);  // R244: the bounce's hits, as the resolve's
  // R261: the sampling pass alone shades a hit's colour; the fold and the half pass read none.
  scene_tint_specialize(out, facts.tint);
  // R464: at the bounce's hits, where they are lit by the lamps at all.
  scene_unshadowed_specialize(out, lamps != 0u && facts.unshadowed_lamps);
  if (facts.pane_share) out.set(gfx::k_spec_transmit_share, 1u);  // R270: at the bounce's hits
  scene_coat_specialize(out, facts.coat);                         // R469: the same
  scene_lamp_pictures_specialize(out, facts.lamp_pictures);  // R459: the lamps lighting that hit
  scene_wet_specialize(out, facts.wet);  // W408: a wet wall bounces its wet colour
  decals_specialize(out, facts.decals);                           // R467: the hit's decals
  dark_room_specialize(out);  // R576's diagnosis: the hit fallback's sky share; 0 sets nothing
  if (gi_diagnose != 0u) out.set(gfx::k_spec_gi_sample_diagnose, gi_diagnose);  // R431: the last
  return out;
}

gfx::Specialization scene_gi_sample_specialization(const ScenePipelineFacts& facts, u32 diagnose,
                                                   const ResolvedSettings& resolved) noexcept {
  gfx::Specialization out =
      scene_gi_sample_specialization(facts, diagnose, resolved.gi_sample_word());
  if (resolved.gi_hit_sky_ray) out.set(gfx::k_spec_gi_hit_sky_ray, 1u);  // R586
  if (resolved.gi_hit_coarse_start) out.set(gfx::k_spec_gi_hit_coarse_start, 1u);  // R588
  return out;
}

Vector<ScenePipelineDesc> describe_scene_pipelines(const ScenePipelineFacts& facts,
                                                   const ResolvedSettings& resolved,
                                                   const ScenePipelineOptions& options,
                                                   gfx::Format color_format) {
  using Slot = ScenePipelineSlot;
  using Kind = ScenePipelineKind;
  Vector<ScenePipelineDesc> out;
  // The mesh-shader pipelines only for a path that draws with them (`create_pipelines` says why).
  const bool direct = resolved.direct;
  const bool mesh_pipeline = !resolved.direct && !resolved.vertex_path && !resolved.ray_path &&
                             resolved.settings.raster != RasterMode::Software;
  const bool indexed = resolved.vertex_indexed;
  if (resolved.deform_pass) {
    const char* deform = facts.trail ? "deform_trail" : "deform";  // W222: chosen at the load
    const char* alloc = facts.trail ? "deform_alloc_trail" : "deform_alloc";
    const u32 params = sizeof(gfx::DeformParams);
    const u32 places = sizeof(gfx::DeformAllocParams);
    out.push_back(compute(Slot::deform, deform, "deform_main", params));
    flora_flutter_ease_specialize(out.back().specialization);  // G366: at 0 nothing is set
    if (facts.morphed)
      out.push_back(compute(Slot::deform_cache, deform, "deform_cache_main", params));
    out.push_back(compute(Slot::deform_alloc_tiles, alloc, "deform_alloc_tiles_main", places));
    out.push_back(compute(Slot::deform_alloc_scan, alloc, "deform_alloc_scan_main", places));
    out.push_back(compute(Slot::deform_alloc_place, alloc, "deform_alloc_place_main", places));
  }
  // W241: a live body's levels fitted to its state, before the cut. Only for a scene with one.
  if (facts.live_fit) {
    const u32 block = sizeof(LiveFitPush);
    out.push_back(compute(Slot::live_fit_pyramid, "live_fit", "live_fit_pyramid_main", block));
    out.push_back(compute(Slot::live_fit_spans, "live_fit", "live_fit_spans_main", block));
    out.push_back(compute(Slot::live_fit_write, "live_fit", "live_fit_write_main", block));
  }
  if (resolved.reconstruction_inputs)
    out.push_back(compute(Slot::motion, "motion", "motion_main", sizeof(u64)));
  if (resolved.rt_chain) {
    const char* records = facts.trail ? "clas_records_trail" : "clas_records";
    const u32 params = sizeof(gfx::ClusterRecordParams);
    const u32 references = sizeof(gfx::TlasReferenceParams);
    out.push_back(compute(Slot::clas_chunks, "clas_chunks", "clas_chunks_main",
                          sizeof(gfx::ClusterChunkParams)));
    out.push_back(
        compute(Slot::tlas_references, "tlas_references", "tlas_references_main", references));
    out.push_back(compute(Slot::blas_compact, "tlas_references", "blas_compact_main", references));
    // R321 (measurement only): the bucketing pass from the module that leaves the field kinds out.
    const char* bucket = facts.trail ? "clas_records_trail_field_out" : "clas_records_field_out";
    out.push_back(compute(Slot::records, resolved.trace_field_out ? bucket : records,
                          "records_main", params));
    // The ranges and the emit pass in their plain variants, and — with a cache — the cached ones
    // beside them (R106).
    const u8 variants = static_cast<u8>(facts.rt_cache ? 2 : 1);
    for (u8 v = 0; v < variants; ++v) {
      const bool plain = v == 0;
      out.push_back(compute(Slot::record_count, records,
                            plain ? "ranges_count_main" : "ranges_count_cached_main", params, v));
      out.push_back(compute(Slot::record_ranges, records,
                            plain ? "ranges_main" : "ranges_cached_main", params, v));
      out.push_back(compute(Slot::record_keep_cut, records, "keep_cut_main", params, v));
      out.push_back(compute(Slot::record_keep_ties, records, "keep_ties_main", params, v));
      out.push_back(compute(Slot::record_keep_fine, records, "keep_fine_main", params, v));
      out.push_back(compute(Slot::record_kept_count, records,
                            plain ? "ranges_kept_count_main" : "ranges_kept_count_cached_main",
                            params, v));
      out.push_back(compute(Slot::record_kept, records,
                            plain ? "ranges_kept_main" : "ranges_kept_cached_main", params, v));
      out.push_back(
          compute(Slot::record_emit, records, plain ? "emit_main" : "emit_cached_main", params, v));
    }
    // The resident cluster structure cache's four passes, from the same module.
    if (facts.rt_cache) {
      const char* entries[4] = {"cache_scan_main", "cache_evict_main", "cache_assign_main",
                                "cache_references_main"};
      for (u8 k = 0; k < 4; ++k)
        out.push_back(compute(Slot::cache, records, entries[k], params, k));
    }
  }
  // A streamed world's pair-table expansion.
  if (facts.dynamic) {
    const u32 params = sizeof(PairExpandParams);
    out.push_back(compute(Slot::pair_expand, "pair_expand", "pair_expand_main", params));
    out.push_back(compute(Slot::pair_shift, "pair_expand", "pair_shift_main", params));
    out.push_back(compute(Slot::pair_expand_runs, "pair_expand", "pair_expand_runs_main", params));
  }
  if (resolved.ray_path) {
    // R298: the tie count's entry where the measurement is on (renderer.trace.tie_count).
    ScenePipelineDesc trace =
        compute(Slot::trace, "ray_visibility",
                resolved.trace_tie_count ? "trace_count_main" : "trace_main", sizeof(u64));
    trace.bindless_set = true;
    out.push_back(trace);
  }
  // R226: the drawn-only instances' entries by the mesh rasterizer over the trace's words, and its
  // masked variant for a scene with an alpha-tested material. Only under the switch: a renderer
  // made with it off describes the list it described before.
  if (resolved.trace_raster_drawn_only) {
    const char* m = "cluster_mesh_drawn_only";
    out.push_back(
        raster(Slot::drawn_only, Kind::mesh, m, "mesh_drawn_only_main", m, "fs_visibility"));
    if (facts.masked) {
      out.push_back(raster(Slot::drawn_only_masked, Kind::mesh, m, "mesh_drawn_only_main_masked",
                           m, "fs_visibility_masked"));
    }
  }
  // The half-rate sun pass (R126), and R283's sun pass where the resolve's word asks for it, told
  // whether the resolve shades water by the water's model.
  if (resolved.shadows) {
    ScenePipelineDesc half =
        compute(Slot::half_sun, "resolve_half_sun", "half_sun_main", sizeof(u64));
    half.bindless_set = true;
    half.specialization = scene_fact_specialization(facts);
    sun_disc_specialize(half.specialization, facts.sun_disc);  // R455 (off): as the resolve aims
    out.push_back(half);
    if ((options.diagnose & gfx::k_resolve_diagnose_sun_pass) != 0u) {
      ScenePipelineDesc sun = half;
      sun.slot = Slot::sun_pass;
      sun.entry = "sun_pass_main";
      // R162: another module in the same slot, with the same push constant. The constants are set
      // below for both: whatever specializes the sun pass specializes the alternating one.
      if (resolved.sun_alternate) {
        sun.module = "sun_alternate";
        sun.entry = "sun_alternate_main";
      }
      sun.specialization = sun_pass_specialization(half.specialization, facts);
      out.push_back(sun);
    }
    // R380: the water's reflection before the resolve, only for a renderer made with it.
    if (!direct && water_reflect_pass_made(facts, resolved.shadows)) {
      const ResolvePipelineChoice choice = water_reflect_pass_choice(facts, options.diagnose);
      ScenePipelineDesc reflect =
          compute(Slot::water_reflect, choice.module, "water_reflect_main", sizeof(u64));
      reflect.bindless_set = true;
      reflect.specialization = choice.specialization;
      out.push_back(reflect);
    }
  }
  // Indirect light (R69): the terrain module where the scene has terrain layers.
  if (resolved.gi_mode != GiMode::Off) {
    const char* gi = facts.terrain ? "gi_update_terrain" : "gi_update";
    ScenePipelineDesc sample =
        compute(Slot::gi_sample, scene_gi_sample_module(facts.terrain, resolved.gi_split),
                scene_gi_sample_entry(resolved.gi_split), sizeof(gfx::GiStepPush));
    sample.bindless_set = true;
    sample.specialization = scene_gi_sample_specialization(facts, options.diagnose, resolved);
    out.push_back(sample);
    if (resolved.gi_split) {  // R564, the hits' light: the same module, facts and block
      sample.slot = Slot::gi_shade;
      sample.entry = "gi_shade_main";
      out.push_back(sample);
    }
    ScenePipelineDesc fold = compute(Slot::gi_fold, gi, "gi_fold_main", sizeof(gfx::GiStepPush));
    fold.bindless_set = true;
    out.push_back(fold);
  }
  // The picture's vertex draw: indexed where the device allows it (its own module, and a fallback
  // with `cluster_vertex`'s fragment stage), the capacity draw otherwise.
  const char* vertex_module = indexed ? "cluster_vertex_indexed" : "cluster_vertex";
  const ScenePipelineDesc vertex = raster(
      Slot::vertex, Kind::graphics, vertex_module, indexed ? "vs_cluster_indexed" : "vs_cluster",
      vertex_module, indexed ? "fs_visibility_indexed" : "fs_visibility");
  if (indexed) {
    out.push_back(raster(Slot::vertex_fallback, Kind::graphics, "cluster_vertex_indexed",
                         "vs_cluster_fallback", "cluster_vertex", "fs_visibility"));
    out.push_back(
        compute(Slot::expand, "vertex_expand", "expand_main", sizeof(gfx::VertexExpandParams)));
  }
  if (direct) {
    ScenePipelineDesc d =
        raster(Slot::direct, Kind::mesh, "cluster_mesh", "mesh_main", "cluster_mesh", "fs_color");
    d.color_format = color_format;
    d.depth_format = gfx::Format::D32Sfloat;
    d.depth_test = true;
    d.depth_write = true;
    out.push_back(d);
  }
  if (mesh_pipeline) {
    out.push_back(raster(Slot::hardware, Kind::mesh, "cluster_mesh", "mesh_main", "cluster_mesh",
                         "fs_visibility"));
  }
  // The cascaded maps: the picture's own rasterizer with no fragment stage.
  if (resolved.csm) {
    if (mesh_pipeline) {
      out.push_back(into_atlas(
          raster(Slot::shadow, Kind::mesh, "cluster_mesh", "mesh_main", nullptr, nullptr)));
    } else {
      // No fragment stage; the entry the picture's draw names is kept, so the device's request
      // (`entries`, device.cpp) is the one it was before R383, and so is any cache keyed by it.
      out.push_back(into_atlas(raster(Slot::shadow, Kind::graphics, vertex.module, vertex.entry,
                                      nullptr, vertex.fragment_entry)));
      if (indexed) {
        out.push_back(
            into_atlas(raster(Slot::shadow_fallback, Kind::graphics, "cluster_vertex_indexed",
                              "vs_cluster_fallback", nullptr, vertex.fragment_entry)));
      }
    }
  }
  // The masked variants, only for a scene with an alpha-tested material.
  if (facts.masked && (mesh_pipeline || resolved.vertex_path)) {
    if (mesh_pipeline) {
      out.push_back(raster(Slot::hardware_masked, Kind::mesh, "cluster_mesh", "mesh_main_masked",
                           "cluster_mesh", "fs_visibility_masked"));
      if (resolved.csm) {
        out.push_back(into_atlas(raster(Slot::shadow_masked, Kind::mesh, "cluster_mesh",
                                        "mesh_main_masked", "cluster_mesh", "fs_mask_depth")));
      }
    } else if (indexed) {
      const char* m = "cluster_vertex_indexed";
      out.push_back(raster(Slot::vertex_fallback_masked, Kind::graphics, m,
                           "vs_cluster_fallback_masked", m, "fs_visibility_fallback_masked"));
      out.push_back(raster(Slot::vertex_masked, Kind::graphics, m, "vs_cluster_indexed_masked", m,
                           "fs_visibility_indexed_masked"));
      if (resolved.csm) {
        out.push_back(into_atlas(raster(Slot::shadow_masked, Kind::graphics, m,
                                        "vs_cluster_indexed_masked", m, "fs_mask_depth_indexed")));
        out.push_back(
            into_atlas(raster(Slot::shadow_fallback_masked, Kind::graphics, m,
                              "vs_cluster_fallback_masked", m, "fs_mask_depth_fallback")));
      }
    } else {
      const char* m = "cluster_vertex";
      out.push_back(raster(Slot::vertex_masked, Kind::graphics, m, "vs_cluster_masked", m,
                           "fs_visibility_masked"));
      if (resolved.csm) {
        out.push_back(into_atlas(raster(Slot::shadow_masked, Kind::graphics, m, "vs_cluster_masked",
                                        m, "fs_mask_depth")));
      }
    }
  }
  // What every renderer makes: the picture's vertex draw, the software rasterizer, the fold, the
  // cull pass's entries and the Hi-Z.
  out.push_back(vertex);
  out.push_back(compute(Slot::software, "cluster_sw_raster", "sw_raster_main",
                        sizeof(gfx::ClusterDrawParams)));
  out.push_back(compute(Slot::fold, "fold_args", "fold_args_main", sizeof(gfx::FoldArgsParams)));
  const u32 word = sizeof(u64);
  out.push_back(
      compute(Slot::cull, "cluster_cull", indexed ? "cull_vertex_main" : "cull_main", word));
  out.push_back(compute(Slot::cull_instances, "cluster_cull", "cull_instances_main", word));
  // R435: the two entries that call `append_instance_items`; unset, both are asked for as before.
  if (resolved.kept_unlisted) out.back().specialization.set(gfx::k_spec_kept_unlisted, 1u);
  out.push_back(compute(Slot::cull_items, "cluster_cull",
                        indexed ? "cull_items_vertex_main" : "cull_items_main", word));
  out.push_back(compute(Slot::mesh_bounds, "cluster_cull", "mesh_bounds_main", word));
  out.push_back(compute(Slot::cull_nodes, "cluster_cull", "cull_nodes_main", word));
  out.push_back(
      compute(Slot::cull_node_instances, "cluster_cull", "cull_node_instances_main", word));
  if (resolved.kept_unlisted) out.back().specialization.set(gfx::k_spec_kept_unlisted, 1u);
  out.push_back(compute(Slot::cull_node_measure, "cluster_cull", "cull_node_measure_main", word));
  out.push_back(compute(Slot::cull_node_guard, "cluster_cull", "cull_node_guard_main", word));
  out.push_back(compute(Slot::hiz, "hiz_build", "hiz_build_main", sizeof(gfx::HizParams)));
  // The resolve's one draw, unless the renderer is made to draw by class (R151): its module and
  // specialization from the one choice (`resolve_pipeline_choice`).
  const ResolveClassMode mode = resolve_class_mode_for(options.classes, facts.masked);
  if (resolve_one_draw_built(mode) || direct) {
    const ResolvePipelineChoice choice =
        resolve_pipeline_choice(facts, resolved.shadows, options.diagnose);
    ScenePipelineDesc resolve = raster(Slot::resolve, Kind::graphics, choice.module,
                                       "vs_fullscreen", choice.module, "fs_resolve");
    resolve.color_format = color_format;
    resolve.specialization = choice.specialization;
    out.push_back(resolve);
  }
  return out;
}

ScenePipeline scene_pipeline_of(const ScenePipelineDesc& desc) {
  ScenePipeline p;
  p.shader = desc.module;
  p.entry = desc.entry;
  if (desc.fragment_module != nullptr) {
    if (std::string(desc.fragment_module) != p.shader) {
      p.shader += '+';
      p.shader += desc.fragment_module;
    }
    p.entry += '/';
    p.entry += desc.fragment_entry;
  }
  return p;
}

}  // namespace engine::renderer
