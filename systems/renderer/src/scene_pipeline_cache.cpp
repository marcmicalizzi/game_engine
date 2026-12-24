// A scene's pipeline list as the name of its cache file (scene_pipeline_cache.h; roadmap R381).
#include "resolve_classes.h"

#include <core/hash/hash.h>
#include <domain/gfx/device.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_cache.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>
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

// The scene file's facts, as the early compile's key reads them (`EarlyPipelines::start`), with
// the two more a description names outright: its sky, and whether its instances come and go.
ScenePipelineFacts predicted_facts(const SceneDesc& desc, const ResolveVariant& variant) {
  ScenePipelineFacts facts;
  facts.water = variant.water;
  facts.terrain = variant.terrain;
  facts.stochastic = variant.stochastic;
  facts.foliage = variant.foliage;
  facts.light_cap = variant.light_cap;
  facts.specular = variant.specular;
  facts.reflect = variant.reflect;
  facts.transmit = variant.transmit;
  facts.projection = variant.projection;
  facts.sky = desc.sky.has_value();
  facts.dynamic = world_is_dynamic(desc.world, !desc.streamed.empty());
  facts.wet_reach = variant.water && water_wet_reach_tunable();
  facts.water_reflect_pass = variant.water && variant.shadows && water_reflect_pass_tunable();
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
