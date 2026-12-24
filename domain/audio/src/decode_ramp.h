#pragma once

// The fixed-time ramp and the add loops every decoder that writes channels shares (decoder.h,
// `DecodeInput::ramp_frames`; docs/subsystems/audio.md, "Parameter changes ramp in fixed time").
//
// A gain change is a linear ramp of `ramp` frames from where the gain was to where it is going:
// ramp frame k (1-based) is at `start + (target - start) / ramp * k`, and frame `ramp` and every
// frame after it is at `target` exactly. The ramp's progress is kept per source, so a ramp longer
// than a block continues in the next one and a ramp shorter than a block ends inside it — the
// gain on any frame is a function of how many frames ago the change arrived and nothing else, and
// the block size, which is the device's period, does not appear. The per-frame step is computed
// once per block from the same three numbers every time, so a ramp split across two blocks
// computes the same gains as the same ramp inside one.

#include <core/base/macros.h>
#include <core/base/types.h>

namespace engine::audio {

// The gain `elapsed` frames into a ramp: what the last frame mixed carried, and where a new ramp
// starts when the target moves before the old one arrived.
ENGINE_FORCE_INLINE f32 ramp_gain(f32 start, f32 target, u32 elapsed, u32 ramp) noexcept {
  if (elapsed >= ramp) return target;
  return start + (target - start) / static_cast<f32>(ramp) * static_cast<f32>(elapsed);
}

// One source channel into one layout channel at a constant gain, block frames [first, last).
// `stride` is the source's channel count and `channels` the layout's; neither changes the loop's
// shape, so they are not template parameters (plan 11 §11.4).
ENGINE_FORCE_INLINE void add_constant1(const f32* ENGINE_RESTRICT signal, u32 stride, u32 first,
                                       u32 last, f32* ENGINE_RESTRICT out, u32 channels, u32 a,
                                       f32 ga) noexcept {
  for (u32 i = first; i < last; ++i)
    out[i * channels + a] += signal[i * stride] * ga;
}

// The ramp's frames of a block: block frames [0, count) are ramp frames k0 + 1 .. k0 + count, each
// at start + step * k.
ENGINE_FORCE_INLINE void add_ramped1(const f32* ENGINE_RESTRICT signal, u32 stride, u32 count,
                                     u32 k0, f32* ENGINE_RESTRICT out, u32 channels, u32 a, f32 sa,
                                     f32 da) noexcept {
  for (u32 i = 0; i < count; ++i) {
    const f32 k = static_cast<f32>(k0 + i + 1u);
    out[i * channels + a] += signal[i * stride] * (sa + da * k);
  }
}

}  // namespace engine::audio
