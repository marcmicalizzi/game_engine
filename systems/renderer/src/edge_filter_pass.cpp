#include <core/log/log.h>
#include <systems/renderer/view_set.h>

#include <cstring>
#include <edge_filter_pass.h>
#include <renderer_log.h>

namespace engine::renderer {

EdgeView edge_view_of(const FramePassView& view) noexcept {
  if (view.panini || view.source_width != view.width || view.source_height != view.height) {
    return EdgeView{};
  }
  EdgeView out = edge_view(view.clip_to_ray, view.width, view.height);
  if (out.pitch_x > 0.0f && out.pitch_y > 0.0f) out.visibility = view.visibility;
  return out;
}

bool EdgeFilterPass::create(const gfx::Device& device, u32 frames_in_flight, std::string* error) {
  device_ = &device;
  blocks_.resize(frames_in_flight);
  for (gfx::BufferResource& block : blocks_) {
    if (!gfx::create_buffer(device, sizeof(EdgeView) * k_max_views,
                            gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress, true,
                            block, error)) {
      return false;
    }
  }
  // Said once at load, so a run's log names what its pictures were drawn with.
  ENGINE_LOG_INFO(log_renderer, "edge filter", log::field("reach", k_edge_reach),
                  log::field("device_bytes", device_bytes()));
  return true;
}

void EdgeFilterPass::destroy() noexcept {
  if (device_ == nullptr) return;
  for (gfx::BufferResource& block : blocks_)
    gfx::destroy_buffer(*device_, block);
  *this = EdgeFilterPass{};
}

u64 EdgeFilterPass::device_bytes() const noexcept {
  return sizeof(EdgeView) * k_max_views * static_cast<u64>(blocks_.size());
}

bool EdgeFilterPass::record_thunk(const FramePassContext& context, void* user, std::string* error) {
  return static_cast<EdgeFilterPass*>(user)->record(context, error);
}

bool EdgeFilterPass::record(const FramePassContext& context, std::string* error) {
  if (context.slot >= blocks_.size() || context.view_count > k_max_views) {
    if (error != nullptr) *error = "the edge filter has no block for this frame's slot or views";
    return false;
  }
  if (aside_) return true;  // the encode is named no block, as below
  const gfx::BufferResource& block = blocks_[context.slot];
  EdgeView views[k_max_views];
  for (u32 v = 0; v < context.view_count; ++v) {
    views[v] = edge_view_of(context.views[v]);
    filtered_ = filtered_ || views[v].visibility != 0;
  }
  if (!filtered_) return true;  // no view to filter: the encode is named no block and reads no word
  // Host memory the CPU alone writes, before the submission that reads it, like the frame's own
  // parameters: no barrier of the graph's. The words it names are the visibility buffer's, whose
  // read the encode declares.
  std::memcpy(block.mapped, views, sizeof(views));
  context.report->edges_address = block.address;
  return true;
}

}  // namespace engine::renderer
