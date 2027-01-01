// A scene's pipeline list as the name of its cache file (scene_pipeline_cache.h; roadmap R381).
#include "resolve_classes.h"

#include <core/hash/hash.h>
#include <domain/gfx/device.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_cache.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/water_caps.h>
#include <systems/renderer/water_reach.h>
#include <systems/renderer/water_reflect.h>

#include <string_view>

namespace engine::renderer {

namespace {

u64 mix_name(u64 h, const char* name) noexcept {
  const std::string_view text = name != nullptr ? std::string_view(name) : std::string_view();
  return hash_bytes(text.data(), text.size(), h);
}

u64 mix_description(u64 h, const ScenePipelineDesc& desc) noexcept {
  h = hash_combine(h, static_cast<u64>(desc.slot));
  h = hash_combine(h, static_cast<u64>(desc.index));
  h = hash_combine(h, static_cast<u64>(desc.kind));
  h = mix_name(h, desc.module);
  h = mix_name(h, desc.entry);
  h = mix_name(h, desc.fragment_module);
  h = mix_name(h, desc.fragment_entry);
  h = hash_combine(h, static_cast<u64>(desc.push_bytes));
  h = hash_combine(h, desc.bindless_set ? 1u : 0u);
  h = hash_combine(h, static_cast<u64>(desc.color_format));
  h = hash_combine(h, static_cast<u64>(desc.depth_format));
  h = hash_combine(h, (desc.depth_test ? 1u : 0u) | (desc.depth_write ? 2u : 0u));
  h = hash_combine(h, static_cast<u64>(desc.specialization.count));
  for (u32 i = 0; i < desc.specialization.count; ++i) {
    h = hash_combine(h, static_cast<u64>(desc.specialization.ids[i]));
    h = hash_combine(h, static_cast<u64>(desc.specialization.values[i]));
  }
  return h;
}

// W241: a body of the description whose levels the renderer will fit (`live_fit_bodies`). The word
// the reader left on the body, and the grid's own test through the bit the prediction set by it
// (R273). As there, a body no instance places is read as drawn.
bool live_levels_fitted(const SceneDesc& desc, const ResolveVariant& variant) noexcept {
  if ((variant.diagnose & gfx::k_resolve_diagnose_water_live) == 0u) return false;
  for (const SceneMeshInfo& info : desc.mesh_info)
    if (info.water.has_value() && info.water->live_levels) return true;
  return false;
}

// The scene file's facts, as the early compile's key reads them (`EarlyPipelines::start`), with
// the three more a description decides: its sky, whether its instances come and go, and a live
// body's fitted levels. **A fact added to `ScenePipelineFacts` that the scene file or a tunable
// decides is copied here by hand**; one forgotten is two lists in one file, never a wrong pipeline.
// Left out, because only the load knows them: masked materials, morph targets, the trail, the
// cluster cache's room, what the sky's provider answers (the adaptation, the glow), and the vertex
// colours (R244) and the clear coats (R469), which the mesh files hold and the early compile does
// not guess either.
ScenePipelineFacts predicted_facts(const SceneDesc& desc, const ResolveVariant& variant) {
  ScenePipelineFacts facts;
  facts.water = variant.water;
  facts.terrain = variant.terrain;
  facts.stochastic = variant.stochastic;
  facts.foliage = variant.foliage;
  facts.light_cap = variant.light_cap;
  facts.specular = variant.specular;
  facts.reflect = variant.reflect || variant.standing_water;  // W409: a puddle mirrors
  // R235, R270: a transmission is a mesh file's to declare, so today's prediction never has one and
  // both are false; written as the early compile's worker writes them for the day it does.
  facts.transmit = surface_transmit_enabled() && variant.transmit;
  facts.pane_share = transmit_share_enabled() && variant.transmit;
  facts.projection = variant.projection;
  facts.sky = desc.sky.has_value();
  facts.dynamic = world_is_dynamic(desc.world, !desc.streamed.empty());
  facts.wet_reach = variant.water && water_wet_reach_tunable();
  facts.water_reflect_pass = variant.water && variant.shadows && water_reflect_pass_tunable();
  facts.tint = variant.tint;                                     // R261
  facts.lamp_pictures = variant.lamp_pictures;                   // R459
  facts.decals = variant.decals;                                 // R467
  facts.detail_map = variant.detail_map;                         // R468
  facts.whitecaps = variant.water && water_whitecaps_tunable();  // W133
  facts.live_fit = live_levels_fitted(desc, variant);            // W241
  facts.unshadowed_lamps = variant.unshadowed;                   // R464
  facts.sun_disc = sun_disc_tunable() != SunDisc::Off;           // R455
  facts.wet = variant.wet;                                       // W408
  facts.standing_water = variant.standing_water;                 // W409
  facts.snow = variant.snow;                                     // W410
  return facts;
}

}  // namespace

u64 scene_pipeline_list_key(const SceneDesc& desc, const ResolvedSettings& resolved,
                            gfx::Format color_format) {
  const ResolveVariant variant = predict_resolve_variant(desc, resolved, color_format);
  const ScenePipelineFacts facts = predicted_facts(desc, variant);
  ScenePipelineOptions options;
  options.diagnose = variant.diagnose;
  options.classes = resolve_classes_tunable();
  options.class_fold = resolve_class_fold_tunable();

  u64 key = k_hash_seed;
  const Vector<ScenePipelineDesc> descs =
      describe_scene_pipelines(facts, resolved, options, color_format);
  key = hash_combine(key, static_cast<u64>(descs.size()));
  for (const ScenePipelineDesc& d : descs)
    key = mix_description(key, d);
  const Vector<ScenePipeline> list = scene_pipeline_list(facts, resolved, options);
  key = hash_combine(key, static_cast<u64>(list.size()));
  for (const ScenePipeline& p : list) {
    key = mix_name(key, p.shader.c_str());
    key = mix_name(key, p.entry.c_str());
  }

  // The resolve's module by its bytes: a library with no device, so no module is made.
  gfx::ShaderLibrary shaders;
  if (shaders.create(nullptr)) {
    add_resolve_modules(shaders);
    const char* module = resolve_pipeline_choice(facts, variant.shadows, variant.diagnose).module;
    if (const gfx::Shader* resolve = shaders.get(module); resolve != nullptr)
      key = hash_combine(key, resolve->hash);
    shaders.destroy();
  }
  return key != 0 ? key : 1;  // 0 is "no list"
}

u64 scene_pipeline_list_for(const gfx::Device& device, const SceneDesc& desc,
                            const RenderSettings& settings, gfx::Format color_format) {
  if (!device.pipeline_cache_by_list()) return 0;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), nullptr, resolved);
  return scene_pipeline_list_key(desc, resolved, color_format);
}

u64 open_scene_pipeline_list(gfx::Device& device, const SceneDesc& desc,
                             const RenderSettings& settings, gfx::Format color_format) {
  const u64 key = scene_pipeline_list_for(device, desc, settings, color_format);
  if (key != 0) (void)device.open_pipeline_list(key);
  return key;
}

}  // namespace engine::renderer
