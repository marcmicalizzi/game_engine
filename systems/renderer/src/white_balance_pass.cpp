#include <core/log/log.h>

#include <cstring>
#include <renderer_log.h>
#include <shaders/white_balance.spv.h>
#include <white_balance_pass.h>

namespace engine::renderer {

bool WhiteBalancePass::create(const gfx::Device& device, GpuScene& scene,
                              gfx::ShaderLibrary& shaders, u32 frames_in_flight,
                              gfx::DisplayWhite white, f32 degree, bool sky_pipeline,
                              std::string* error) {
  device_ = &device;
  white_ = white;
  degree_ = degree;
  sky_pipeline_ = sky_pipeline;
  fix();
  if (sky_pipeline_) {
    shaders.add_embedded("white_balance", shaders::k_white_balance_spirv,
                         shaders::k_white_balance_spirv_size);
    const gfx::Shader* shader = shaders.get("white_balance", error);
    if (shader == nullptr) return false;
    const gfx::DescriptorSetLayoutHandle set_layout = scene.bindless().layout();
    const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set_layout, 1);
    if (!gfx::create_compute_pipeline(device, shader->module, "white_balance_main", sets,
                                      sizeof(u64), pipeline_, error)) {
      return false;
    }
  }
  // The parameters are the sky's dispatch's alone, so a white the run declared makes none.
  if (sky_pipeline_) params_.resize(frames_in_flight);
  blocks_.resize(frames_in_flight);
  stale_.resize(frames_in_flight);
  for (u32 i = 0; i < frames_in_flight; ++i) {
    const gfx::BufferUsage usage =
        gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
    if ((sky_pipeline_ && !gfx::create_buffer(device, sizeof(WhiteBalanceParams), usage, true,
                                              params_[i], error)) ||
        !gfx::create_buffer(device, sizeof(WhiteBalanceBlock), usage, true, blocks_[i], error)) {
      return false;
    }
    std::memcpy(blocks_[i].mapped, &fixed_, sizeof(WhiteBalanceBlock));
    stale_[i] = 0;
  }
  // What the run is balanced to, said once at load (the summary's output block is owed: R391).
  const f32* m = fixed_.rows;
  ENGINE_LOG_INFO(log_renderer, "white balance",
                  log::field("white", gfx::display_white_name(white)),
                  log::field("transform", "bradford"), log::field("degree", degree),
                  log::field("r0", m[0]), log::field("r1", m[1]), log::field("r2", m[2]),
                  log::field("g0", m[4]), log::field("g1", m[5]), log::field("g2", m[6]),
                  log::field("b0", m[8]), log::field("b1", m[9]), log::field("b2", m[10]));
  return true;
}

// A declared white: the matrix once, in double, rounded once (display.h). `off` has none, and the
// stand-in's light is the working space's white, so `sky` where no dispatch writes it (a scene with
// no sky) is the identity too.
void WhiteBalancePass::fix() noexcept {
  fixed_ = WhiteBalanceBlock{};
  if (white_ == gfx::DisplayWhite::Off || white_ == gfx::DisplayWhite::Sky) return;
  f64 w[3];
  gfx::display_white_rec709(white_, w);
  gfx::display_mat3_rows(gfx::white_balance_rec709(w, static_cast<f64>(degree_)), fixed_.rows);
  for (u32 c = 0; c < 3; ++c)
    fixed_.white[c] = static_cast<f32>(w[c]);
}

void WhiteBalancePass::move(gfx::DisplayWhite white, f32 degree) noexcept {
  if (white == white_ && degree == degree_) return;
  white_ = white;
  degree_ = degree;
  fix();
  for (u8& stale : stale_)
    stale = 1;
}

void WhiteBalancePass::destroy() noexcept {
  if (device_ == nullptr) return;
  if (sky_pipeline_) gfx::destroy_compute_pipeline(*device_, pipeline_);
  for (gfx::BufferResource& block : params_)
    gfx::destroy_buffer(*device_, block);
  for (gfx::BufferResource& block : blocks_)
    gfx::destroy_buffer(*device_, block);
  *this = WhiteBalancePass{};
}

WhiteBalanceBlock WhiteBalancePass::latest() const noexcept {
  WhiteBalanceBlock out = fixed_;
  if (recorded_ && last_slot_ < blocks_.size()) {
    std::memcpy(&out, blocks_[last_slot_].mapped, sizeof(WhiteBalanceBlock));
  }
  return out;
}

u64 WhiteBalancePass::device_bytes() const noexcept {
  return sizeof(WhiteBalanceParams) * static_cast<u64>(params_.size()) +
         sizeof(WhiteBalanceBlock) * static_cast<u64>(blocks_.size());
}

bool WhiteBalancePass::record_thunk(const FramePassContext& context, void* user,
                                    std::string* error) {
  return static_cast<WhiteBalancePass*>(user)->record(context, error);
}

bool WhiteBalancePass::record(const FramePassContext& context, std::string* error) {
  const u32 slot = context.slot;
  if (slot >= blocks_.size()) {
    if (error != nullptr) *error = "the white balance has no block for this frame slot";
    return false;
  }
  last_slot_ = slot;
  // `off` in play (R400): no block named, so the encode's address is 0 and its branch not taken.
  recorded_ = white_ != gfx::DisplayWhite::Off;
  if (!recorded_) return true;
  gfx::RenderGraph& graph = *context.graph;
  // Host-visible and per slot: written by the CPU here, before the frame is submitted, when the
  // slot's block holds another white (the frame that last read it has finished: the slot is this
  // frame's), or by the sky's dispatch below, and read by this frame's encode.
  const bool dispatch =
      white_ == gfx::DisplayWhite::Sky && sky_pipeline_ && context.sky_params != 0;
  if (dispatch) {
    stale_[slot] = 1;  // the dispatch's words, not `fixed_`'s
  } else if (stale_[slot] != 0) {
    std::memcpy(blocks_[slot].mapped, &fixed_, sizeof(WhiteBalanceBlock));
    stale_[slot] = 0;
  }
  const gfx::RgBuffer block =
      graph.import_buffer("white balance", blocks_[slot], gfx::PipelineStage::AllCommands,
                          gfx::MemoryAccess::MemoryRead | gfx::MemoryAccess::MemoryWrite);
  if (dispatch) {
    WhiteBalanceParams p;
    p.sky = context.sky_params;
    p.block = blocks_[slot].address;
    const gfx::DisplayMat3 cone = gfx::white_balance_cone();
    gfx::display_mat3_rows(cone, p.cone);
    gfx::display_mat3_rows(gfx::display_mat3_inverse(cone), p.cone_inv);
    const f64 d65[3] = {1.0, 1.0, 1.0};
    f64 dest[3];
    gfx::display_mat3_apply(cone, d65, dest);
    const gfx::DisplayMat3 n = gfx::display_rec709_to_xyz();
    for (u32 c = 0; c < 3; ++c) {
      p.dest[c] = static_cast<f32>(dest[c]);
      p.luminance[c] = static_cast<f32>(n.m[1][c]);
    }
    p.dest[3] = degree_;
    std::memcpy(params_[slot].mapped, &p, sizeof(p));
    const u64 address = params_[slot].address;
    graph.add_pass(
        "white balance", gfx::PassKind::Compute,
        [&](gfx::PassBuilder& b) {
          b.read(context.sky.frame, gfx::Access::ComputeRead);
          b.write(block, gfx::Access::ComputeReadWrite);
        },
        [this, address, timer = context.timer, bindless = context.bindless](gfx::CommandList cb,
                                                                            gfx::RenderGraph&) {
          cb.bind_pipeline(gfx::BindPoint::Compute, pipeline_.pipeline);
          bindless->bind(cb, gfx::BindPoint::Compute);
          timer->begin(cb, "white balance");
          cb.push_constants(pipeline_.layout, gfx::ShaderStage::Compute, 0, sizeof(u64), &address);
          cb.dispatch(1, 1, 1);
          timer->end(cb);
        });
  }
  context.report->white = block;
  context.report->white_address = blocks_[slot].address;
  return true;
}

}  // namespace engine::renderer
