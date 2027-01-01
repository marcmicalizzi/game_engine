#include <core/log/log.h>

#include <algorithm>
#include <cstring>
#include <glare_pass.h>
#include <renderer_log.h>
#include <shaders/glare.spv.h>

namespace engine::renderer {

namespace {

constexpr u32 k_workgroup = 8;  // glare.slang's

// glare.slang's `GlarePush`.
struct Push {
  u64 view = 0;
  u32 level = 0;
  u32 pad = 0;
};
static_assert(sizeof(Push) == 16, "glare.slang's GlarePush");

constexpr const char* k_zone = "glare";

}  // namespace

bool GlarePass::create(const gfx::Device& device, GpuScene& scene, gfx::ShaderLibrary& shaders,
                       const ViewSet& views, u32 frames_in_flight, u32 surfaces,
                       std::string* error) {
  device_ = &device;
  surfaces_ = surfaces;
  shaders.add_embedded("glare", shaders::k_glare_spirv, shaders::k_glare_spirv_size);
  const gfx::Shader* shader = shaders.get("glare", error);
  if (shader == nullptr) return false;
  const gfx::DescriptorSetLayoutHandle set_layout = scene.bindless().layout();
  const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set_layout, 1);
  if (!gfx::create_compute_pipeline(device, shader->module, "glare_halve_main", sets, sizeof(Push),
                                    halve_, error) ||
      !gfx::create_compute_pipeline(device, shader->module, "glare_double_main", sets, sizeof(Push),
                                    double_, error) ||
      !gfx::create_compute_pipeline(device, shader->module, "glare_main", sets, sizeof(Push),
                                    finish_, error)) {
    return false;
  }
  blocks_.resize(frames_in_flight);
  for (gfx::BufferResource& block : blocks_) {
    if (!gfx::create_buffer(device, sizeof(GlareView) * k_max_views,
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                            block, error)) {
      return false;
    }
  }
  if (!create_chain(views, error)) return false;
  // Said once at load, so a run's log names what its pictures were drawn with.
  const GlareCurve curve;
  ENGINE_LOG_INFO(log_renderer, "glare", log::field("law", "lens"),
                  log::field("surfaces", surfaces_),
                  log::field("scattered", glare_lens_share(curve, surfaces_)),
                  log::field("slope", curve.slope), log::field("device_bytes", device_bytes()));
  return true;
}

bool GlarePass::create_chain(const ViewSet& views, std::string* error) {
  texels_ = 0;
  for (u32 v = 0; v < views.size(); ++v) {
    GlareLevel level[k_glare_max_levels];
    const ViewRect& rect = views[v].rect;
    texels_ += glare_lay_out(rect.width, rect.height, glare_levels(rect.width, rect.height), level);
  }
  // A target too small for one image keeps its light where it is; the buffer is never empty.
  return gfx::create_buffer(*device_, u64{std::max(texels_, 1u)} * 2 * sizeof(u32),
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress,
                            false, chain_, error);
}

bool GlarePass::resize(const ViewSet& views, std::string* error) {
  if (chain_.buffer.valid()) gfx::destroy_buffer(*device_, chain_);
  chain_ = gfx::BufferResource{};
  return create_chain(views, error);
}

void GlarePass::destroy() noexcept {
  if (device_ == nullptr) return;
  gfx::destroy_compute_pipeline(*device_, halve_);
  gfx::destroy_compute_pipeline(*device_, double_);
  gfx::destroy_compute_pipeline(*device_, finish_);
  if (chain_.buffer.valid()) gfx::destroy_buffer(*device_, chain_);
  for (gfx::BufferResource& block : blocks_)
    gfx::destroy_buffer(*device_, block);
  *this = GlarePass{};
}

u64 GlarePass::device_bytes() const noexcept {
  return u64{std::max(texels_, 1u)} * 2 * sizeof(u32) +
         sizeof(GlareView) * k_max_views * static_cast<u64>(blocks_.size());
}

bool GlarePass::record_thunk(const FramePassContext& context, void* user, std::string* error) {
  return static_cast<GlarePass*>(user)->record(context, error);
}

void GlarePass::dispatch(gfx::CommandList cb, const gfx::ComputePipeline& pipeline, u32 slot,
                         u32 level) const {
  cb.bind_pipeline(gfx::BindPoint::Compute, pipeline.pipeline);
  for (u32 v = 0; v < view_count_; ++v) {
    const GlareView& view = views_[v];
    if (level > view.levels) continue;
    const u32 width = level == 0 ? view.width : view.level[level - 1].width;
    const u32 height = level == 0 ? view.height : view.level[level - 1].height;
    Push push;
    push.view = blocks_[slot].address + u64{v} * sizeof(GlareView);
    push.level = level;
    cb.push_constants(pipeline.layout, gfx::ShaderStage::Compute, 0, sizeof(Push), &push);
    cb.dispatch((width + k_workgroup - 1) / k_workgroup, (height + k_workgroup - 1) / k_workgroup,
                1);
  }
}

bool GlarePass::record(const FramePassContext& context, std::string* error) {
  const u32 slot = context.slot;
  if (slot >= blocks_.size() || context.view_count > k_max_views) {
    if (error != nullptr) *error = "the glare has no block for this frame's slot or views";
    return false;
  }
  // The picture so far: a reconstruction's image where one named it, else the linear image itself.
  FramePassReport& report = *context.report;
  const bool in_place = !report.color.valid();
  const gfx::RgImage source = in_place ? context.color : report.color;
  const GlareCurve curve;
  view_count_ = context.view_count;
  u32 texels = 0;
  u32 levels = 0;
  for (u32 v = 0; v < view_count_; ++v) {
    const FramePassView& view = context.views[v];
    GlareView& out = views_[v];
    out = GlareView{};
    out.x = view.x;
    out.y = view.y;
    out.width = view.width;
    out.height = view.height;
    out.source = in_place ? context.color_storage : report.color_sampled;
    out.output = context.color_storage;
    out.in_place = in_place ? 1u : 0u;
    // A frame's sub-pixel offset slides the picture along its plane and never changes the scale.
    const GlarePlan plan = glare_plan(curve, surfaces_, view.width, view.height,
                                      glare_pixel(view.clip_to_ray, view.height));
    out.levels = plan.levels;
    out.kept = static_cast<f32>(plan.kept);
    out.chain = chain_.address + u64{texels} * 2 * sizeof(u32);
    texels += glare_lay_out(view.width, view.height, plan.levels, out.level);
    for (u32 k = 0; k < plan.levels; ++k)
      out.level[k].share = static_cast<f32>(plan.share[k]);
    levels = std::max(levels, plan.levels);
  }
  if (texels > texels_) {
    if (error != nullptr) *error = "the glare's chain is smaller than this frame's views";
    return false;
  }
  // Host memory the CPU alone writes, before the submission that reads it: no barrier of the
  // graph's.
  std::memcpy(blocks_[slot].mapped, views_, sizeof(GlareView) * view_count_);

  gfx::RenderGraph& graph = *context.graph;
  // One chain for every frame in flight: the first halving waits for the frame before's last read.
  const gfx::RgBuffer chain =
      graph.import_buffer("glare chain", chain_, gfx::PipelineStage::AllCommands,
                          gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  const gfx::Access read = in_place ? gfx::Access::ComputeRead : gfx::Access::SampledRead;
  // One GPU timer zone over the run, opened by its first pass and closed by its last.
  for (u32 k = 1; k <= levels; ++k) {
    graph.add_pass(
        "glare halve", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          if (k == 1) b.read(source, read);
          b.write(chain, gfx::Access::ComputeReadWrite);
        },
        [this, slot, k, timer = context.timer, bindless = context.bindless](gfx::CommandList cb,
                                                                            gfx::RenderGraph&) {
          if (k == 1) timer->begin(cb, k_zone);
          bindless->bind(cb, gfx::BindPoint::Compute);
          dispatch(cb, halve_, slot, k);
        });
  }
  for (u32 k = levels; k >= 1; --k) {
    graph.add_pass(
        "glare double", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) { b.write(chain, gfx::Access::ComputeReadWrite); },
        [this, slot, k, bindless = context.bindless](gfx::CommandList cb, gfx::RenderGraph&) {
          bindless->bind(cb, gfx::BindPoint::Compute);
          dispatch(cb, double_, slot, k);
        });
  }
  const gfx::RgImage color = context.color;
  graph.add_pass(
      "glare", gfx::PassKind::Compute,
      [&](gfx::PassBuilder& b) {
        b.read(chain, gfx::Access::ComputeRead);
        if (!in_place) b.read(source, read);
        b.write(color, in_place ? gfx::Access::ComputeReadWrite : gfx::Access::ComputeWrite);
      },
      [this, slot, levels, timer = context.timer, bindless = context.bindless](gfx::CommandList cb,
                                                                               gfx::RenderGraph&) {
        if (levels == 0) timer->begin(cb, k_zone);
        bindless->bind(cb, gfx::BindPoint::Compute);
        dispatch(cb, finish_, slot, 0);
        timer->end(cb);
      });
  // The frame's picture is the linear image again.
  if (!in_place) {
    report.color = context.color;
    report.color_sampled = context.color_sampled;
  }
  return true;
}

}  // namespace engine::renderer
