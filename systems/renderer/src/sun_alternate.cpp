// The sun's ray on alternating pixels (sun_alternate.h; docs/subsystems/renderer.md, "The sun's ray
// on alternating pixels"; roadmap R162): the two histories, a frame's block a view, and the
// renderer's own few lines about them, here and not in scene_renderer.cpp.
#include <core/base/assert.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <accumulation_need.h>
#include <motion_pass.h>
#include <noted_buffer.h>
#include <renderer_log.h>
#include <shaders/sun_alternate.spv.h>
#include <sun_alternate.h>

namespace engine::renderer {

namespace {

constexpr gfx::BufferUsage k_block_usage =
    gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
// TRANSFER_SRC: a test reads which pixels asked a ray.
constexpr gfx::BufferUsage k_history_usage = k_block_usage | gfx::BufferUsage::TransferSrc;

}  // namespace

bool SunAlternate::create(const gfx::Device& device, const GpuScene& scene,
                          const MotionPass& motion, const ViewSet& views, u32 frames_in_flight,
                          std::string* error) {
  device_ = &device;
  scene_ = &scene;
  motion_ = &motion;
  params_.resize(frames_in_flight);
  AccumulationExtent extent;
  extent.frames_in_flight = frames_in_flight;
  extent.sun = true;
  for (gfx::BufferResource& each : params_) {
    if (!make_noted_buffer(device, accumulation_memory(AccumulationPart::SunBlocks, extent),
                           k_block_usage, true, each, refusal_, error)) {
      return false;
    }
  }
  return resize(views, error);
}

void SunAlternate::release_screen() noexcept {
  for (gfx::BufferResource& each : history_) {
    gfx::destroy_buffer(*device_, each);
    each = gfx::BufferResource{};
  }
  written_ = false;
  carry_ = false;
}

bool SunAlternate::resize(const ViewSet& views, std::string* error) {
  written_ = false;
  carry_ = false;
  refusal_ = MemoryRefusal{};
  view_count_ = views.size();
  u64 words = 0;
  for (u32 v = 0; v < view_count_; ++v) {
    view_offset_[v] = words;
    words += sun_alternate_words(views[v].source_width, views[v].source_height);
  }
  AccumulationExtent extent = accumulation_extent(views);
  extent.sun = true;
  ENGINE_ASSERT(extent.sun_words == words, "a view's history starts where the one before it ends");
  for (gfx::BufferResource& each : history_) {
    gfx::destroy_buffer(*device_, each);
    each = gfx::BufferResource{};
    if (!make_noted_buffer(*device_, accumulation_memory(AccumulationPart::SunHistory, extent),
                           k_history_usage, false, each, refusal_, error)) {
      return false;
    }
  }
  return true;
}

void SunAlternate::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource& each : history_)
    gfx::destroy_buffer(*device_, each);
  for (gfx::BufferResource& each : params_)
    gfx::destroy_buffer(*device_, each);
  *this = SunAlternate{};
}

u64 SunAlternate::device_bytes() const noexcept {
  u64 bytes = history_[0].size + history_[1].size;
  for (const gfx::BufferResource& each : params_)
    bytes += each.size;
  return bytes;
}

void SunAlternate::begin(gfx::RenderGraph& graph, u32 slot, bool vectors_first) {
  // **Whether anything can be carried**: the frame before this one ran the pass, the vectors are
  // measured from it (no reset, so no cut, no resize and not the first frame) and are written
  // before the pass reads them, and its pairs still name what they named. Otherwise every pixel
  // traces, which is the sun pass's frame, and the next one has a whole history to take from.
  const u64 serial = motion_->serial();
  carry_ = vectors_first && written_ && written_serial_ + 1 == serial && motion_->had_history() &&
           !motion_->tables_changed();
  const u32 before = current_;
  current_ = 1 - current_;
  written_ = true;
  written_serial_ = serial;
  slot_ = slot;
  auto* blocks = static_cast<SunAlternateParams*>(params_[slot].mapped);
  for (u32 v = 0; v < view_count_; ++v) {
    SunAlternateParams p;
    p.was = history_[before].address + view_offset_[v] * sizeof(u32);
    p.now = history_[current_].address + view_offset_[v] * sizeof(u32);
    p.motion = motion_->motion_address(v);
    p.prev_depth = motion_->depth_address(v);
    p.prev_visibility = motion_->prev_visibility_address(v);
    p.turn = static_cast<u32>(motion_->drawn_count());
    p.carry = carry_ ? 1u : 0u;
    blocks[v] = p;
  }
  scene_->transfer().add(TransferPath::Params, u64{view_count_} * sizeof(SunAlternateParams));
  // The frame before read the one this frame writes, and wrote the one it reads, both at the
  // compute stage, and the queue orders nothing between two submissions: the imports say so (R421).
  rg_now_ =
      graph.import_buffer("sun history", history_[current_], gfx::PipelineStage::ComputeShader,
                          gfx::MemoryAccess::ShaderStorageRead);
  rg_was_ = carry_ ? graph.import_buffer("sun history before", history_[before],
                                         gfx::PipelineStage::ComputeShader,
                                         gfx::MemoryAccess::ShaderStorageWrite)
                   : gfx::RgBuffer{};
}

void SunAlternate::declare(gfx::PassBuilder& builder, gfx::RgBuffer motion,
                           gfx::RgBuffer motion_depth) const {
  builder.write(rg_now_, gfx::Access::ComputeReadWrite);  // stored, then changed by atomics
  if (!carry_) return;
  builder.read(rg_was_, gfx::Access::ComputeRead);
  builder.read(motion, gfx::Access::ComputeRead);
  builder.read(motion_depth, gfx::Access::ComputeRead);
  // Last frame's visibility buffer is read and not declared: the frame has one import of it, the
  // accumulation's, or the resolve's where its glossy band reads it (R456). The read is ordered all
  // the same. Last frame's own barrier, before its resolve and its motion pass, made the buffer's
  // words readable at the compute stage; nothing writes it this frame; and the frame after, which
  // draws into it, imports it naming this frame's compute reads (`import_kept`, motion_pass.h;
  // R421).
}

u64 SunAlternate::block(u32 view, u64 resolve_address) const noexcept {
  static_cast<SunAlternateParams*>(params_[slot_].mapped)[view].resolve = resolve_address;
  return params_[slot_].address + u64{view} * sizeof(SunAlternateParams);
}

// ---- the renderer's own -----------------------------------------------------------------------

void SceneRenderer::embed_sun_alternate() {
  shaders_.add_embedded("sun_alternate", shaders::k_sun_alternate_spirv,
                        shaders::k_sun_alternate_spirv_size);
}

// The pipeline in the sun pass's slot is the alternating one under exactly this test
// (scene_pipeline_descs.cpp), so the two never part; and the budget's question counts its bytes
// under it (`accumulation_fits`).
bool SceneRenderer::sun_alternates(const ResolvedSettings& resolved) const noexcept {
  return resolved.sun_alternate && (resolve_diagnose_ & gfx::k_resolve_diagnose_sun_pass) != 0u;
}

bool SceneRenderer::create_sun_alternate(std::string* error) {
  if (!sun_alternates(resolved_)) return true;
  motion_->set_paired_offsets(true);
  sun_alternate_ = new SunAlternate;  // engine-lint: allow-raw-new a member freed below
  if (!sun_alternate_->create(*device_, *scene_, *motion_, views_, desc_.frames_in_flight, error))
    return false;
  ENGINE_LOG_INFO(log_renderer, "the sun's ray on alternating pixels",
                  log::field("device_bytes", sun_alternate_->device_bytes()));
  return true;
}

void SceneRenderer::destroy_sun_alternate() noexcept {
  if (sun_alternate_ == nullptr) return;
  sun_alternate_->destroy();
  delete sun_alternate_;  // engine-lint: allow-raw-new the member made above
  sun_alternate_ = nullptr;
}

// One view of the sun pass, with the pipeline its slot holds: the pass at every pixel, or the
// alternating one, whose block says where the view's is.
void SceneRenderer::dispatch_sun_pass(gfx::CommandList cb, u32 view, u64 resolve_address, u32 width,
                                      u32 height) const {
  const bool alternate = sun_alternate_ != nullptr;
  const u64 pushed = alternate ? sun_alternate_->block(view, resolve_address) : resolve_address;
  const u32 rows = alternate ? k_sun_alternate_rows : gfx::k_sun_pass_rows;
  cb.push_constants(pipelines_.sun_pass.layout, gfx::ShaderStage::Compute, 0, sizeof(u64),
                    &pushed);
  cb.dispatch(gfx::sun_pass_words_per_row(width), (height + rows - 1) / rows, 1);
}

u64 SceneRenderer::sun_alternate_bytes() const noexcept {
  return sun_alternate_ != nullptr ? sun_alternate_->device_bytes() : 0;
}

const gfx::BufferResource* SceneRenderer::sun_alternate_history() const noexcept {
  return sun_alternate_ != nullptr ? &sun_alternate_->history() : nullptr;
}

bool SceneRenderer::sun_alternate_carries() const noexcept {
  return sun_alternate_ != nullptr && sun_alternate_->carries();
}

}  // namespace engine::renderer
