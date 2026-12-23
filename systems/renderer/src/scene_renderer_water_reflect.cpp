// **The water's reflection in a pass of its own** (roadmap R380, first division;
// docs/experiments/resolve-in-passes.md, "The water's reflection in a pass"; water.md, "The
// reflection in a pass of its own"): the renderer's answer to the switch, the frame's decision and
// the one pass, in a file of their own.
//
// Under `renderer.water.reflect_pass` a compute pass runs the resolve's own water code for every
// water pixel up to where it would trace, traces and shades the reflection there, and leaves the
// radiance in the view's part of the half pass's buffer (water_reflect_pass.slang). The resolve's
// pipelines carry `gfx::k_spec_water_reflect_pass` and read it. It is the question whether the
// resolve, which holds a whole pixel's shading state across every ray it asks, is the wrong shape
// for the card, asked of its largest piece; the answer is on the page, whichever way it falls.
//
// **Why the renderer decides once.** The pass, the words behind the sun pass's in the buffer and
// the resolve's constant are one thing: a resolve with the constant and no pass would read another
// frame's words. So the tunable is read at the creation alone, every pipeline maker takes the
// member's answer (`pipeline_facts`), and a change of the tunable afterwards changes nothing.
//
// **Why it is recorded last before the resolve.** A reflected hit is lit by the bounce's cache
// (hit_shade.slang), which the frame's fold has to have finished, as the resolve's own read has.

#include <core/log/log.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/dispatch.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_reflect.h>

#include <cstring>
#include <renderer_log.h>
#include <shaders/water_reflect_pass.spv.h>
#include <shaders/water_reflect_pass_stochastic.spv.h>
#include <shaders/water_reflect_pass_terrain.spv.h>
#include <shaders/water_reflect_pass_terrain_stochastic.spv.h>

namespace engine::renderer {

void SceneRenderer::add_water_reflect_shaders() {
#define ENGINE_WATER_REFLECT_MODULE(name) \
  shaders_.add_embedded(#name, shaders::k_##name##_spirv, shaders::k_##name##_spirv_size)
  ENGINE_WATER_REFLECT_MODULE(water_reflect_pass);
  ENGINE_WATER_REFLECT_MODULE(water_reflect_pass_terrain);
  ENGINE_WATER_REFLECT_MODULE(water_reflect_pass_stochastic);
  ENGINE_WATER_REFLECT_MODULE(water_reflect_pass_terrain_stochastic);
#undef ENGINE_WATER_REFLECT_MODULE
}

void SceneRenderer::latch_water_reflect_pass(const GpuScene& scene) {
  water_reflect_pass_ = false;
  if (!water_reflect_pass_tunable()) return;
  const char* why = nullptr;
  if (!resolved_.shadows || resolved_.direct) {
    why = "this resolve traces no reflection";
  } else if (!scene.has_water()) {
    why = "the scene has no water";
  } else if (views_.resample()) {
    // As the sun pass's: the resolve shades such a view off the source pixel's centre, a place the
    // pass cannot know.
    why = "a Panini view samples off the pixel's centre";
  }
  if (why != nullptr) {
    ENGINE_LOG_INFO(log_renderer, "water reflection pass refused",
                    log::field("switch", "renderer.water.reflect_pass"), log::field("why", why));
    return;
  }
  water_reflect_pass_ = true;
}

bool SceneRenderer::water_reflect_pass_frame(u32 shade_mode) const noexcept {
  // Only the shaded picture draws water by its model (water_reflect_pass.slang asks the same).
  return water_reflect_pass_ && pipelines_.water_reflect.pipeline.valid() &&
         shade_mode == static_cast<u32>(gfx::ResolveMode::Shaded);
}

void SceneRenderer::add_water_reflect_pass(gfx::RenderGraph& graph, const WaterReflectInputs& in) {
  // What the body keeps: `in` and what it points at are `record_frame`'s, gone when a body runs.
  struct Blocks {
    u32 views = 0;
    u64 params[k_max_views] = {};
  } blocks;
  blocks.views = in.views;
  std::memcpy(blocks.params, in.params, sizeof(blocks.params));
  graph.add_pass(
      "water reflect", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        in.receiver(in.user, b);
        for (const gfx::RgBuffer r : in.light)
          if (r.valid()) b.read(r, gfx::Access::ComputeRead);
        for (const gfx::RgBuffer r : in.far_field)
          if (r.valid()) b.read(r, gfx::Access::RayQueryRead);
        if (scene_->water_live_count() != 0)  // R273: as the resolve
          for (const gfx::RgBuffer r : scene_->water_live_reads(&graph))
            b.read(r, gfx::Access::ComputeRead);
        // Read and written: the half pass and the sun pass may have written the words before these
        // in the same buffer, and a write alone would not be ordered behind them.
        b.write(in.planes, gfx::Access::ComputeReadWrite);
      },
      [this, blocks](gfx::CommandList cb, gfx::RenderGraph&) {
        const gfx::ComputePipeline& pass = pipelines_.water_reflect;
        cb.bind_pipeline(gfx::BindPoint::Compute, pass.pipeline);
        scene_->bindless().bind(cb, gfx::BindPoint::Compute);
        timer_.begin(cb, "water reflect");
        for (u32 v = 0; v < blocks.views; ++v) {
          cb.push_constants(pass.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                            &blocks.params[v]);
          const u32 side = gfx::k_water_reflect_workgroup;
          cb.dispatch((targets_.views[v].width + side - 1) / side,
                      (targets_.views[v].height + side - 1) / side, 1);
        }
        timer_.end(cb);
      });
}

}  // namespace engine::renderer
