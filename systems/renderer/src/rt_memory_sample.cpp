#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/rt_memory_sample.h>

#include <algorithm>

namespace engine::renderer {

namespace {

constexpr const char* k_memory_sample_choices[] = {"off", "steps", "steps_and_sparse"};
tunables::Enum<RtMemorySampling> rt_memory_sample{
    "renderer.rt.memory_sample", RtMemorySampling::Off, k_memory_sample_choices,
    "A measurement: the device's memory budget and use, by heap, in a flight's frame records "
    "(rt_memory). off, no driver call; steps, on the frames that took a step of the ray tracing "
    "chain's capacity, with the bytes the step made and let go; steps_and_sparse, and on one frame "
    "in renderer.rt.memory_sample_frames between them (read when a renderer is created)"};
// Sixty: a second of a fast flight and two or three of a slow one, so a slow spell of ten seconds
// holds several samples and a flight pays for one driver call in sixty frames.
tunables::Int rt_memory_sample_frames{
    "renderer.rt.memory_sample_frames", 60, 1, 1 << 20,
    "Frames between two of the samples renderer.rt.memory_sample=steps_and_sparse takes between "
    "the ray tracing chain's steps; 1 samples every frame"};

}  // namespace

RtMemorySampling rt_memory_sample_tunable() noexcept { return rt_memory_sample.get(); }
u32 rt_memory_sample_frames_tunable() noexcept {
  return static_cast<u32>(rt_memory_sample_frames.get());
}

bool read_device_memory(const gfx::Device& device, const DeviceMemorySource& source,
                        gfx::MemoryBudget& out) noexcept {
  out = gfx::MemoryBudget{};
  return source.ask != nullptr ? source.ask(source.context, device, out)
                               : device.memory_budget(out);
}

void RtMemorySampler::arm(RtMemorySampling sampling, u32 every, u32 slots, const RtChainHeld& held,
                          DeviceMemorySource source) {
  *this = RtMemorySampler{};
  sampling_ = sampling;
  every_ = std::max(every, 1u);
  source_ = source;
  held_ = held;
  if (on()) slots_.assign(slots, Taken{});  // off holds none
}

void RtMemorySampler::read(const gfx::Device& device) noexcept {
  const i64 started = time::monotonic_ns();
  (void)read_device_memory(device, source_, pending_.sample.memory);
  pending_.sample.query_ms += static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
}

void RtMemorySampler::step(const gfx::Device& device, const RtChainHeld& held) noexcept {
  if (!on()) return;
  if (held.capacity == held_.capacity && held.references == held_.references &&
      held.made_bytes == held_.made_bytes && held.let_go_bytes == held_.let_go_bytes) {
    return;
  }
  RtMemorySample& sample = pending_.sample;
  if (!pending_.taken) {
    sample = RtMemorySample{};
    sample.capacity_from = held_.capacity;
    sample.references_from = held_.references;
    sample.used_before_bytes = before_;
    pending_.taken = true;
  }
  ++sample.steps;
  sample.capacity_to = held.capacity;
  sample.references_to = held.references;
  sample.made_bytes += held.made_bytes - held_.made_bytes;
  sample.let_go_bytes += held.let_go_bytes - held_.let_go_bytes;
  sample.freed_bytes += held.freed_bytes - held_.freed_bytes;
  held_ = held;
  read(device);
}

void RtMemorySampler::before(u64 used_bytes) noexcept {
  if (on() && before_ == 0) before_ = used_bytes;
}

void RtMemorySampler::fell_back() noexcept {
  if (pending_.taken) pending_.sample.fell_back = true;
}

void RtMemorySampler::frame(const gfx::Device& device) noexcept {
  if (sampling_ != RtMemorySampling::StepsAndSparse) return;
  const bool due = since_ == 0;
  since_ = since_ + 1 == every_ ? 0 : since_ + 1;
  if (!due || pending_.taken) return;
  pending_.taken = true;
  pending_.sample = RtMemorySample{};
  pending_.sample.capacity_from = pending_.sample.capacity_to = held_.capacity;
  pending_.sample.references_from = pending_.sample.references_to = held_.references;
  read(device);
}

void RtMemorySampler::submitted(u32 slot) noexcept {
  if (slot >= slots_.size()) return;  // off: there are none
  slots_[slot] = pending_;
  pending_.taken = false;
  before_ = 0;
}

void RtMemorySampler::folded(u32 slot) noexcept {
  if (slot >= slots_.size()) return;
  last_ = slots_[slot];
}

}  // namespace engine::renderer
