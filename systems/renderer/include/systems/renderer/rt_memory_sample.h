#pragma once

// **What the card's memory does when the ray tracing chain grows** (R550;
// docs/subsystems/renderer.md, "What the card's memory does at a step"): the device's own figures
// read at every step of the chain's capacity, with the bytes the step made and let go, and between
// steps once every so many frames. A measurement and a setting, off: a renderer whose setting is
// off asks the driver nothing and holds nothing.
//
// The read is one function, `read_device_memory`, and a renderer answers it for its own device
// (`SceneRenderer::device_memory`), so a host that wants the same figures for a page of its own
// asks here and not the driver.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/device.h>
#include <systems/renderer/rt_step.h>

namespace engine::renderer {

// Where a sample's figures come from: null, as every host leaves it, is the device
// (`gfx::Device::memory_budget`); a test gives its own and counts the calls.
struct DeviceMemorySource {
  bool (*ask)(void* context, const gfx::Device& device, gfx::MemoryBudget& out) = nullptr;
  void* context = nullptr;
};

// The device's memory as the driver says it now: budget and use of the device-local heaps, of the
// largest of them alone, and of the rest. False, with `out` all zeros, where nothing answered;
// `out.valid` false where the device reports sizes and no budget. **A driver call**, whose cost is
// not yet known: at most once a frame, and never on a frame's path by default.
bool read_device_memory(const gfx::Device& device, const DeviceMemorySource& source,
                        gfx::MemoryBudget& out) noexcept;

// `renderer.rt.memory_sample`, read once when a renderer is created.
enum class RtMemorySampling : u8 {
  Off,             // no call, no record
  Steps,           // the frames that took a step
  StepsAndSparse,  // and one frame in `renderer.rt.memory_sample_frames`
};
RtMemorySampling rt_memory_sample_tunable() noexcept;
u32 rt_memory_sample_frames_tunable() noexcept;  // 60

// One frame's sample. The frame is the first recorded after what it describes: a step taken before
// a frame records is that frame's, and the frame is built against `capacity_to`.
struct RtMemorySample {
  u32 steps = 0;  // of the chain since the frame before; 0 for a sparse sample
  u32 capacity_from = 0, capacity_to = 0;
  u32 references_from = 0, references_to = 0;
  bool fell_back = false;  // the last is the smallest step, the one asked for could not be made
  // What those steps made and let go, buffer by buffer, and of what was let go what is destroyed
  // already as `memory` is read: none of a swapped step's, so `memory` holds old and new together;
  // all of a waited one's, which freed the old before it made the new (`RtChainHeld`).
  u64 made_bytes = 0;
  u64 let_go_bytes = 0;
  u64 freed_bytes = 0;
  u64 used_before_bytes = 0;  // the device's use before the first was made; 0 where none read it
  gfx::MemoryBudget memory;   // after the frame's last step
  f64 query_ms = 0.0;         // the frame thread's time inside the reads, all of the frame's
};

// The samples of a renderer's frames: taken into storage made at `arm`, carried with the frame's
// slot and handed back when the slot is folded, as the rest of a frame's numbers are. Off, every
// call returns at its first test.
class RtMemorySampler {
 public:
  // `held`: the chain as it stands, so what was made before is no step's. `every` is the sparse
  // period in frames, at least 1.
  void arm(RtMemorySampling sampling, u32 every, u32 slots, const RtChainHeld& held,
           DeviceMemorySource source = {});
  bool on() const noexcept { return sampling_ != RtMemorySampling::Off; }

  // The chain was stepped or laid out again and now holds `held`. Nothing where nothing moved. Two
  // in one frame are one sample, from the first's capacity to the last's.
  void step(const gfx::Device& device, const RtChainHeld& held) noexcept;
  // Before a step is told: the use its maker read as it asked for room, no call of this one's. The
  // frame's first is kept, so a failed step and the smaller one after it count from before both.
  void before(u64 used_bytes) noexcept;
  // The step just told is the smallest, taken because the one asked for could not be made.
  void fell_back() noexcept;
  // A frame begins, its step (if any) taken: the sparse sample, when it is due and the frame has
  // none already.
  void frame(const gfx::Device& device) noexcept;
  // The frame was submitted in `slot`, and `slot`'s frame was folded.
  void submitted(u32 slot) noexcept;
  void folded(u32 slot) noexcept;
  // The last folded frame's sample; null when it has none.
  const RtMemorySample* last() const noexcept { return last_.taken ? &last_.sample : nullptr; }

 private:
  struct Taken {
    RtMemorySample sample;
    bool taken = false;
  };
  void read(const gfx::Device& device) noexcept;

  RtMemorySampling sampling_ = RtMemorySampling::Off;
  u32 every_ = 1;
  u32 since_ = 0;  // frames begun since the last sparse sample was due
  DeviceMemorySource source_;
  RtChainHeld held_;  // as of the last step told
  u64 before_ = 0;    // `before`'s first since the last frame was submitted
  Taken pending_;     // the frame being recorded
  Taken last_;
  Vector<Taken> slots_;
};

}  // namespace engine::renderer
