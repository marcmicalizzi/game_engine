#pragma once

// **How far a morphing instance's vertices may stand from their rest** (renderer.md, "The pose
// bound follows the weights"; roadmap R25). The cull pass tests a cluster by spheres fit
// to the rest pose and pads them by `gfx::InstanceDesc::bounds_padding`; too small a padding culls
// a cluster that is on the screen, so what is here only ever errs large.
//
// A vertex moves by the sum over channels of (static + pose) x its delta, which is at most
//
//     sum over channels of (|static| + |pose|) x the channel's largest displacement
//
// by the triangle inequality. The static weights are known where they are set. The pose weights
// are a frame's, so each channel carries a **reach**: a number no smaller than its |pose weight|
// this frame. Two roundings stand between the sum above and what the card draws: a delta is stored
// in 16 bits of its channel's largest component, so it decodes at most half a step an axis longer
// than it was, 2.7e-5 of the largest displacement; and the sum is made in 32-bit floats, 6e-8 of it
// a term. The slack covers both wherever a weight may stand at its reach with no floor over it:
// under the zero floor, and for a reach past 1.
//
// **A weight of exactly 1 has no slack by default**: its reach is the unit floor itself, and a
// vertex may stand past the padding by those 2.7e-5, 27 micrometres a metre of displacement. That
// is the figure every scene inside the range was always culled by, kept to the bit so that no cut
// of theirs moves.
//
// No device and no clock.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/geometry/cluster.h>

#include <span>

namespace engine::renderer {

// What a reach is a multiple of. A weight is rounded **up** to it, exactly (an eighth is a power of
// two), so a clip that plays a weight reprices a few times over its range and not every frame.
inline constexpr f32 k_pose_reach_step = 0.125f;
// The range a glTF weights track lives in, which every channel was priced at whatever it played.
inline constexpr f32 k_pose_reach_unit = 1.0f;
// The two roundings above with room to spare: a thousandth, against 2.7e-5 and 6e-8 a channel.
inline constexpr f32 k_pose_bound_slack = 1.0f + 1.0f / 1024.0f;

// `|weight|` rounded up to a step; 0 for a weight that is not a number or not finite, which has no
// bound to give.
f32 pose_reach_of(f32 weight) noexcept;

// The padding of an instance whose mesh has `channels`: the sum above, `statics` and `reaches` a
// float a channel (a channel past either span at 0), times `slack`, or times `k_pose_bound_slack`
// at the least where a reach is past `k_pose_reach_unit`: a weight on a step there is its own
// reach.
f32 morph_bound(std::span<const geometry::MorphChannel> channels, std::span<const f32> statics,
                std::span<const f32> reaches, f32 slack) noexcept;

// The reach of every channel of a scene, from frame to frame.
class PoseReach {
 public:
  // `channels` reaches at `k_pose_reach_unit`, which is what a load prices before any frame. The
  // one call that allocates.
  void reset(u32 channels);
  void clear() noexcept;

  // A frame's pose weights, one a channel of the scene, those past the span 0. A reach **grows at
  // once** to its weight's step and is never under `floor`; it comes down only when the weight's
  // step is more than one step under it, so a weight that hovers at a step's edge does not reprice
  // every frame. True when any reach moved, or the floor did.
  bool update(std::span<const f32> pose, f32 floor) noexcept;
  // Whether the last `update` moved a reach of channels [first, first + count).
  bool moved(u32 first, u32 count) const noexcept;

  std::span<const f32> of(u32 first, u32 count) const noexcept;
  // The slack the bound takes: none at the unit floor, where a reach stands well over most weights
  // and the padding is the number it always was; the roundings' below it. (`morph_bound` adds it
  // by itself past the unit.)
  f32 slack() const noexcept { return floor_ < k_pose_reach_unit ? k_pose_bound_slack : 1.0f; }

 private:
  Vector<f32> reach_;
  Vector<u8> moved_;
  f32 floor_ = k_pose_reach_unit;
};

}  // namespace engine::renderer
