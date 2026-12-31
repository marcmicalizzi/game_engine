#pragma once

// **Glare as a frame pass of the renderer's own** (roadmap R473; docs/subsystems/renderer.md,
// "Glare"; docs/experiments/glare-grounding.md). Where `renderer.display.glare` names a law it is
// registered at `FramePassStage::Finished`, after a reconstruction, and spreads the finished linear
// picture's light as a camera's lens does (glare.h) through a chain of half-size images
// (shaders/glare.slang), before the encode's exposure, white balance and curve. Each view has a
// chain of its own: a monitor of a surround is a picture of its own.
//
// **Where it writes.** Without a reconstruction the picture is the frame passes' linear image, and
// it is written in place: each thread of the last dispatch reads and writes its own pixel. With
// one, the picture is the reconstruction's and is also its history, which nothing may write, so the
// linear image, which nobody reads after the reconstruction has, takes the result and is the
// frame's picture again. Neither way has an image of its own: what the pass holds is the chain, a
// third of the target's pixels at 8 bytes.
//
// **Off is nothing**: no pass registered, no module loaded, no buffer.

#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/glare.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/view_set.h>

#include <string>

namespace engine::renderer {

class GlarePass {
 public:
  bool create(const gfx::Device& device, GpuScene& scene, gfx::ShaderLibrary& shaders,
              const ViewSet& views, u32 frames_in_flight, u32 surfaces, std::string* error);
  // The device is idle for both (every caller waits first).
  bool resize(const ViewSet& views, std::string* error);
  void destroy() noexcept;

  // The frame pass: `user` is the pass.
  static bool record_thunk(const FramePassContext& context, void* user, std::string* error);

  u64 device_bytes() const noexcept;

 private:
  bool create_chain(const ViewSet& views, std::string* error);
  bool record(const FramePassContext& context, std::string* error);
  // One dispatch a view of image `level`, for the views whose chain has it (0: the picture).
  void dispatch(gfx::CommandList cb, const gfx::ComputePipeline& pipeline, u32 slot,
                u32 level) const;

  const gfx::Device* device_ = nullptr;
  u32 surfaces_ = 0;
  gfx::ComputePipeline halve_;
  gfx::ComputePipeline double_;
  gfx::ComputePipeline finish_;
  gfx::BufferResource chain_;           // every view's images, on the device
  u32 texels_ = 0;                      // what it holds
  Vector<gfx::BufferResource> blocks_;  // per frame slot: `k_max_views` GlareViews, host-visible
  // The frame being recorded: what its dispatches are sized by.
  u32 view_count_ = 0;
  GlareView views_[k_max_views];
};

}  // namespace engine::renderer
