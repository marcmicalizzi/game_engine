#pragma once

// Per-frame submission (docs/plan/04-renderer.md §4.2): N frames in flight, one command pool
// per slot, GPU progress on a timeline semaphore, and deferred destruction of resources the GPU
// may still be reading. begin_frame() blocks only when the GPU is more than N-1 frames behind.
//
//     FrameContext frames;
//     frames.create(device, 2);
//     for (;;) {
//       CommandList commands = frames.begin_frame();       // waits for slot reuse, resets pool
//       ...record...
//       frames.defer_destroy(old_buffer);                  // freed when this slot comes around
//       const u64 value = frames.end_frame();              // submitted; timeline reaches value
//     }
//
// The render graph records into the frame's command buffer; presentation and multi-queue
// submission arrive with the swapchain and async compute.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>

#include <string>

namespace engine::gfx {

class FrameContext {
 public:
  FrameContext() noexcept = default;
  ~FrameContext();
  ENGINE_NON_COPYABLE(FrameContext);

  bool create(const Device& device, u32 frames_in_flight, std::string* error = nullptr);
  // Waits for every submitted frame, runs every deferred destruction, releases the pools.
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  // Waits until the GPU has finished the frame that last used this slot, runs that frame's
  // deferred destructions, resets the pool, and returns the slot's command list (a primary command
  // buffer in the backend) in the recording state.
  CommandList begin_frame();
  // Ends recording and submits on the graphics queue, signaling the timeline with the value
  // returned (frame_index() + 1 at the time of the call).
  u64 end_frame();
  // Binary semaphores around a presented frame: wait for the swapchain acquire before color
  // output, signal the swapchain image's render-finished semaphore when the frame is done.
  struct PresentSync {
    SemaphoreHandle wait;
    PipelineStage wait_stage = PipelineStage::ColorAttachmentOutput;
    SemaphoreHandle signal;
  };
  u64 end_frame(const PresentSync& sync);
  // A binary semaphore owned by the current slot, for Swapchain::acquire(); safe to reuse
  // because begin_frame() waited for the frame that last waited on it.
  SemaphoreHandle acquire_semaphore() const noexcept { return slots_[slot_].acquire; }

  u32 frames_in_flight() const noexcept { return slots_.size(); }
  u32 slot() const noexcept { return slot_; }
  // Frames begun so far; the frame being recorded has index frame_index().
  u64 frame_index() const noexcept { return frame_index_; }
  bool recording() const noexcept { return recording_; }

  // The timeline value the next begin_frame() waits for: the frame that last used the slot it will
  // take, 0 when that slot was never submitted. A caller that times its frames waits for it first,
  // so the wait — the GPU's time — is told from begin_frame's own work.
  u64 next_slot_value() const noexcept {
    return slots_.empty() ? 0
                          : slots_[static_cast<u32>(frame_index_ % slots_.size())].submitted_value;
  }
  // Timeline value the GPU has reached.
  u64 completed() const noexcept;
  // Host wait for the timeline to reach `value`; false on timeout or device loss.
  bool wait(u64 value, u64 timeout_ns = ~u64{0}) const noexcept;
  void wait_idle() const noexcept;

  // Destroyed when the current slot is next recycled, which happens only after the GPU has
  // finished the frame being recorded. Outside a frame (between end_frame and begin_frame) the
  // resource is attached to the most recently submitted frame.
  void defer_destroy(BufferResource buffer);
  void defer_destroy(ImageResource image);
  // **A view the frame may still draw through** (F34; gfx.md, "Render graph v0"): the render
  // graph's own attachment views and transients come this way at its reset, because one graph is
  // shared by every slot and its reset runs while the frame before may still be executing. Each
  // slot's three lists are reserved at `create` (`k_reserved_retirements`), so a frame that retires
  // no more than that allocates nothing.
  void defer_destroy(ImageViewHandle view);
  static constexpr u32 k_reserved_retirements = 16;

  SemaphoreHandle timeline() const noexcept { return timeline_; }

 private:
  struct Slot {
    CommandPoolHandle pool;
    CommandListHandle commands;
    SemaphoreHandle acquire;
    u64 submitted_value = 0;  // 0: never submitted
    Vector<BufferResource> buffers;
    Vector<ImageResource> images;
    Vector<ImageViewHandle> views;
  };
  u32 retire_slot() const noexcept;
  void recycle(Slot& slot);

  const Device* device_ = nullptr;
  SemaphoreHandle timeline_;
  Vector<Slot> slots_;
  u32 slot_ = 0;
  u64 frame_index_ = 0;
  bool recording_ = false;
  // The test seam's frame value (device_lost.h, `test_lose_device_at`), 0 when off: the first
  // slot wait for this value or later answers "lost". Read once, at `create`.
  u64 lose_at_ = 0;
};

}  // namespace engine::gfx
