#pragma once

// **The cluster structure cache grown from use** (roadmap R268; docs/subsystems/renderer.md, "The
// cache grown from use"): when a scene's frames overflow the resident cache, how much larger a
// cache is made, and how large it may ever be. The arithmetic alone, with no device in it, so that
// a table of counters in and a decision out can hold it (tests/rt_capacity_tests.cpp); making the
// larger cache is `GpuScene`'s (rt_step.h, `RtCacheStep`) and `SceneRenderer::step_rt_cache`'s.
//
// **From the overflow the frames counted, never from the need the load prints.** A forest's scene
// needs forty-one times the slots its cache has and overflows none of them, because a frame asks
// its cut; a city's frame does. So a scene that does not overflow never grows, whatever the cap.

#include <core/base/types.h>

namespace engine::renderer {

// `renderer.rt.cache_grow_mib` (0): the most MiB of slots the cache may grow to while a scene is
// drawn. 0 is the ceiling it was loaded under, so nothing grows: the cache before this rule.
u32 rt_cache_grow_mib_tunable() noexcept;
// `renderer.rt.cache_grow_step_mib` (128): a growth is a whole number of these past what is held.
u32 rt_cache_grow_step_mib_tunable() noexcept;
// `renderer.rt.cache_grow_frames` (120): the overflowing frames that ask for a growth.
u32 rt_cache_grow_frames_tunable() noexcept;

// **The cap, on this device**: what was asked, and never over a sixteenth of the device-local
// memory (`k_rt_cache_grow_device_share`), which is the share the chain's own budget takes before
// its micromap factor. A cap somebody chose on a 32 GB card would otherwise be a sixth of an 8 GB
// one's memory when the same settings are carried there. 0 — nothing grows — for 0 asked, or on a
// device that does not say how much memory it has.
inline constexpr u32 k_rt_cache_grow_device_share = 16;
u32 rt_cache_grow_cap_mib(u32 asked_mib, u64 device_local_bytes) noexcept;

struct RtCacheGrowthConfig {
  u32 held_mib = 0;  // the ceiling the slots stand under now
  u32 cap_mib = 0;   // never past it; at or under `held_mib`, nothing grows
  u32 step_mib = 128;
  u32 sustain_frames = 120;
  u32 headroom_pct = 25;  // `renderer.rt.headroom_pct`, the chain's own
};

// The MiB a cache of `slots` slots of `slot_bytes` grows to for a frame `overflow` misses over it:
// room for every slot and every miss past them, `headroom_pct` more, in whole steps past what is
// held, at least one, and never past the cap. 0 where the cap allows nothing. On a frame that
// overflows every slot holds a key that frame drew (an older one would have been evicted), so
// slots and overflow together are the distinct structures it asked for; with two slot classes one
// may overflow while the other has room, and the sum is then over what was asked.
u32 rt_cache_grow_target_mib(const RtCacheGrowthConfig& config, u32 slots, u64 slot_bytes,
                             u32 overflow) noexcept;

// **When** (renderer.md, "The cache grown from use"). A count goes up by one on a frame that
// overflows and down by one on a frame that does not, and at `sustain_frames` the cache is asked to
// grow: a camera cut's one frame counts one and is forgotten by the next, while a street that
// overflows on most of its frames is answered. The size is from the **second** largest overflow of
// the run, so that one frame's spike — a cut inside a run — does not size what the rest never ask.
// When the count is back at nothing the run is forgotten, its sizes with it. The cache is never
// made smaller while the scene is drawn: the cap bounds it, and giving slots back would build
// again, on the walk back, what the walk out paid for.
class RtCacheGrowth {
 public:
  void reset(const RtCacheGrowthConfig& config, u32 slots, u64 slot_bytes) noexcept;
  // Whether anything can still grow: false at the default cap, and once the cap is held.
  bool on() const noexcept { return config_.cap_mib > config_.held_mib; }
  // A frame's overflow in, each submitted frame once: the MiB to grow to, or 0.
  u32 observe(u32 overflow) noexcept;
  // The cache stands under `mib` now, with `slots` slots: a new run.
  void grown(u32 mib, u32 slots, u64 slot_bytes) noexcept;
  // The growth asked for was not made (no memory for it): another whole run asks again.
  void forget() noexcept;
  const RtCacheGrowthConfig& config() const noexcept { return config_; }
  u32 run() const noexcept { return run_; }

 private:
  RtCacheGrowthConfig config_;
  u32 slots_ = 0;
  u64 slot_bytes_ = 0;
  u32 run_ = 0;     // the leaky count
  u32 most_ = 0;    // the run's largest overflow
  u32 second_ = 0;  // and its second largest
};

}  // namespace engine::renderer
