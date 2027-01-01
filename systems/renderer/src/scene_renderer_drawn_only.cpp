// **The ray path's drawn-only instances by the rasterizer** (roadmap R226, first stage;
// renderer.md, "Drawn-only instances by the rasterizer in a traced frame";
// docs/experiments/frame-waits-on-the-card.md, "Drawn-only instances out of the traced frame's
// structures"): the switch, the frame's decision and the one pass, in a file of their own.
//
// Under `--raster rt` the caster policy's untraced instances (a sward, a litter: anything whose
// instance is flagged `gfx::k_instance_untraced`) are built into the frame's structures for the
// camera's rays alone; no light's ray meets them. With `renderer.trace.raster_drawn_only` the
// frame's records leave their drawn entries out, as a rasterized picture's frame does
// (`record_frame`'s `untraced_drawn`; clas_records.slang refuses them when the mode bit is clear),
// and this pass draws them with the mesh rasterizer into the visibility buffer the trace has just
// written. What the frame saves is their records, their cluster structures, their share of the
// bottom-level and top-level builds, and every camera ray's traversal past them; what it pays is
// one mesh draw over the view's run 0.
//
// **Why after the trace** (the first stage's order). The trace stores a word in every pixel and
// reads none (R284), so a rasterizer before it would be overwritten, and making the trace merge
// would change `trace_main`, which the default frame runs. After it, the rasterizer's atomic max
// over the traced words is the merge, and no module the default frame uses is touched. The second
// stage — rasterize first and end each camera ray at the rasterized depth — is what shortens the
// rays over the drawn-only pixels, and is where a tie between the two writers can be settled by
// the key; it needs a variant of the trace and is not this one.
//
// **Why the frame decides, and not only the settings.** Three frames are traced whole whatever the
// switch says: the reference renderer's (`FrameDesc::rt_complete`), whose path tracer's first ray
// is a camera ray against these structures; a frame under `renderer.sward.caster_m`, where a blade
// near the eye is a caster through its drawn structure (tlas_references.slang, `near_field`) and
// leaving it out would remove a shadow (not where the field casts a coarser cut in records of its
// own, `renderer.sward.caster_error_m`, G269, which stay in the structures); and a frame of more
// than one view, which no case holds yet (the pass below draws every view, and a wrong region
// would be another view's pixels). The last two are refusals, `drawn_only_refusal`: counted, and
// the first said in the log. The scene is still sized as a traced scene (`GpuScene`'s estimate and
// its resident cache count the untraced instances); the per-frame capacity follows what recent
// frames built (`RtCapacity`), so a radius raised while running asks its first whole frames of a
// capacity sized for the mixed ones.

#include <core/log/log.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/render_graph.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/flora_motion.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <renderer_log.h>
#include <shaders/cluster_mesh_drawn_only.spv.h>

namespace engine::renderer {

namespace {

tunables::Bool trace_raster_drawn_only{
    "renderer.trace.raster_drawn_only", false,
    "With --raster rt on a device with mesh shaders: the instances the caster policy leaves "
    "untraced (met by no light's ray: a sward, a litter) are left out of the frame's ray tracing "
    "structures and drawn by the mesh rasterizer into the traced visibility buffer instead. An "
    "approximation of the fully traced picture: a pixel holds the nearer of the trace without "
    "those instances and the rasterizer's word for them, so it differs on their silhouettes, along "
    "an alpha-tested one's cut edges, and where one lies within the two writers' depth difference "
    "of a traced surface. A frame of more than one view, one under renderer.sward.caster_m "
    "without renderer.sward.caster_error_m's coarser casters (which need "
    "renderer.rt.caster_instances), and the reference's are traced whole (R226; "
    "docs/subsystems/renderer.md, \"Drawn-only instances by the rasterizer in a traced frame\"; "
    "read when a renderer is made)"};

// The frame's "hw" zone (`gpu_hw`): a traced frame opens no other zone of that name, so the
// rasterizer's time in it is this pass's, with no new bucket in the frame's record.
constexpr const char* k_zone = "hw";

// One view's viewport with the renderer's y flip, as every raster pass sets it.
void set_view_viewport(gfx::CommandList commands, u32 width, u32 height) {
  gfx::Viewport viewport{};
  viewport.x = 0.0f;
  viewport.y = static_cast<f32>(height);
  viewport.width = static_cast<f32>(width);
  viewport.height = -static_cast<f32>(height);
  viewport.min_depth = 0.0f;
  viewport.max_depth = 1.0f;
  commands.set_viewport(viewport);
  const gfx::Rect2D scissor{{0, 0}, {width, height}};
  commands.set_scissor(scissor);
}

}  // namespace

bool trace_raster_drawn_only_tunable() noexcept { return trace_raster_drawn_only.get(); }

void SceneRenderer::add_drawn_only_shader() {
  shaders_.add_embedded("cluster_mesh_drawn_only", shaders::k_cluster_mesh_drawn_only_spirv,
                        shaders::k_cluster_mesh_drawn_only_spirv_size);
}

const char* drawn_only_refusal(u32 views, f32 sward_caster_m, bool coarse_casters) noexcept {
  if (views > 1) return "more than one view";
  // A coarser caster cut stands in records of its own (G269), so the drawn blades cast nothing.
  if (sward_caster_m > 0.0f && !coarse_casters) {
    return "a blade near the eye is a caster (renderer.sward.caster_m)";
  }
  return nullptr;
}

bool SceneRenderer::drawn_only_frame(bool traced, bool rt_complete,
                                     bool caster_instances) noexcept {
  stats_.drawn_only = false;
  if (!resolved_.trace_raster_drawn_only || !traced || rt_complete) return false;
  // A scene with an alpha-tested material needs both draws: with one of them missing, the entries
  // it would have drawn would be in neither the structures nor the picture.
  if (!pipelines_.drawn_only.valid() ||
      (scene_->has_masked() && !pipelines_.drawn_only_masked.valid())) {
    return false;
  }
  // The coarser cut stands where this frame's cull keeps it (`sward_cull_raster`): on the ray path,
  // with the casters' own records laid out in the scene, and not only asked for.
  const bool coarse = caster_instances && sward_caster_error_m_tunable() > 0.0f;
  if (const char* why = drawn_only_refusal(views_.size(), sward_caster_m_tunable(), coarse)) {
    ++stats_.drawn_only_refused;
    if (!drawn_only_refused_logged_) {
      drawn_only_refused_logged_ = true;
      ENGINE_LOG_WARN(log_renderer, "drawn-only instances traced: the frame is refused the switch",
                      log::field("switch", "renderer.trace.raster_drawn_only"),
                      log::field("why", why));
    }
    return false;
  }
  stats_.drawn_only = true;
  return true;
}

void SceneRenderer::add_drawn_only_pass(gfx::RenderGraph& graph, const DrawnOnlyInputs& in) {
  // The masked variant draws the alpha-tested pairs of the same entries; its pipeline exists only
  // for a scene with such a material (`describe_scene_pipelines`).
  const bool masked = scene_->has_masked() && pipelines_.drawn_only_masked.valid();
  graph.add_pass(
      "drawn only", gfx::PassKind::Raster,
      [&](gfx::PassBuilder& b) {
        b.render_area(targets_.width, targets_.height);
        // The trace's words, kept or replaced by atomic max: read and written by the fragment
        // stage, after the trace's compute write, which is the barrier this declaration asks for.
        b.write(in.vis, gfx::Access::FragmentReadWrite);
        b.read(in.args, gfx::Access::IndirectRead);
        b.read(in.visible, gfx::Access::MeshRead);
        if (in.deform) {
          b.read(in.pool, gfx::Access::MeshRead);
          b.read(in.slots, gfx::Access::MeshRead);
        }
        in.read_scene(in.user, b, gfx::Access::MeshRead);
        if (masked) {
          if (in.fading) b.read(in.fade, gfx::Access::FragmentRead);
          in.read_scene(in.user, b, gfx::Access::FragmentRead);
        }
      },
      [this, in, masked](gfx::CommandList cb, gfx::RenderGraph&) {
        const gfx::BindlessSet& bindless = scene_->bindless();
        timer_.begin(cb, k_zone);
        for (u32 variant = 0; variant < (masked ? 2u : 1u); ++variant) {
          cb.bind_pipeline(gfx::BindPoint::Graphics,
                           variant == 1 ? pipelines_.drawn_only_masked : pipelines_.drawn_only);
          bindless.bind(cb, gfx::BindPoint::Graphics);
          for (u32 v = 0; v < in.views; ++v) {
            set_view_viewport(cb, targets_.views[v].width, targets_.views[v].height);
            // Run 0's block: the run the trace's structures were built from, so an entry's index
            // in the whole list — its pool block's — is the one the pool pass filled.
            cb.push_constants(bindless.pipeline_layout(), gfx::ShaderStage::All, 0,
                              sizeof(gfx::ClusterDrawParams), &in.draws[u64{v} * in.draw_stride]);
            cb.draw_mesh_tasks_indirect(scene_->draw_args[0].buffer, scene_->args_offset(v), 1,
                                        sizeof(u32) * 3);
          }
        }
        timer_.end(cb);
      });
}

}  // namespace engine::renderer
