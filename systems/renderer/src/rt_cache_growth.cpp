// The cluster structure cache grown from use (R268): the arithmetic and its tunables
// (rt_cache_growth.h; docs/subsystems/renderer.md, "The cache grown from use").

#include <foundation/tunables/tunables.h>
#include <systems/renderer/rt_cache_growth.h>

#include <algorithm>

namespace engine::renderer {

namespace {

constexpr u64 k_mib = u64{1} << 20;

// Read once, when a renderer is created, as the chain's are (rt_capacity.cpp).
tunables::Int rt_cache_grow_mib{
    "renderer.rt.cache_grow_mib", 0, 0, 1 << 20,
    "Most device memory, in MiB, the resident cluster structure cache's slots may grow to while "
    "a scene that overflows them is drawn, and never over a sixteenth of the device (R268); 0 is "
    "the ceiling it was loaded under, so nothing grows; nothing grows either with a "
    "renderer.rt.cache_slots named, or without the worker's swapped steps"};
tunables::Int rt_cache_grow_step_mib{
    "renderer.rt.cache_grow_step_mib", 128, 1, 1 << 20,
    "A growth of the cluster structure cache is a whole number of steps of this many MiB (R268)"};
tunables::Int rt_cache_grow_frames{
    "renderer.rt.cache_grow_frames", 120, 1, 1 << 20,
    "Frames that overflow the cluster structure cache, less those that do not, before it grows "
    "(R268)"};

}  // namespace

u32 rt_cache_grow_mib_tunable() noexcept { return static_cast<u32>(rt_cache_grow_mib.get()); }
u32 rt_cache_grow_step_mib_tunable() noexcept {
  return static_cast<u32>(rt_cache_grow_step_mib.get());
}
u32 rt_cache_grow_frames_tunable() noexcept { return static_cast<u32>(rt_cache_grow_frames.get()); }

u32 rt_cache_grow_cap_mib(u32 asked_mib, u64 device_local_bytes) noexcept {
  const u64 share = device_local_bytes / k_rt_cache_grow_device_share / k_mib;
  return static_cast<u32>(std::min<u64>(asked_mib, share));
}

u32 rt_cache_grow_target_mib(const RtCacheGrowthConfig& config, u32 slots, u64 slot_bytes,
                             u32 overflow) noexcept {
  if (config.cap_mib <= config.held_mib) return 0;
  const u64 demand = u64{slots} + overflow;
  const u64 room = demand + demand * config.headroom_pct / 100;
  const u64 wanted_mib = (room * slot_bytes + k_mib - 1) / k_mib;
  const u64 held = config.held_mib;
  const u64 step = std::max(config.step_mib, 1u);
  const u64 past = wanted_mib > held ? wanted_mib - held : 1;  // at least one step
  const u64 target = held + (past + step - 1) / step * step;
  return static_cast<u32>(std::min<u64>(target, config.cap_mib));
}

void RtCacheGrowth::reset(const RtCacheGrowthConfig& config, u32 slots, u64 slot_bytes) noexcept {
  config_ = config;
  slots_ = slots;
  slot_bytes_ = slot_bytes;
  forget();
}

u32 RtCacheGrowth::observe(u32 overflow) noexcept {
  if (!on()) return 0;
  if (overflow == 0) {
    if (run_ > 0 && --run_ == 0) forget();
    return 0;
  }
  if (overflow > most_) {
    second_ = most_;
    most_ = overflow;
  } else if (overflow > second_) {
    second_ = overflow;
  }
  const u32 sustain = std::max(config_.sustain_frames, 1u);
  if (run_ < sustain) ++run_;
  if (run_ < sustain) return 0;
  return rt_cache_grow_target_mib(config_, slots_, slot_bytes_, second_);
}

void RtCacheGrowth::grown(u32 mib, u32 slots, u64 slot_bytes) noexcept {
  config_.held_mib = mib;
  slots_ = slots;
  slot_bytes_ = slot_bytes;
  forget();
}

void RtCacheGrowth::forget() noexcept { run_ = most_ = second_ = 0; }

}  // namespace engine::renderer
