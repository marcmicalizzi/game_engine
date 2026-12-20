#pragma once

// **An eye under a body's surface** (roadmap W370; docs/subsystems/water.md, "An eye under the
// water"; the grounding is docs/experiments/underwater-view-grounding.md). Whether the frame's eye
// stands in a body's water is asked once a frame, on the host, never per pixel: the renderer may
// not ask the water capability (it is optional and the renderer is not), so the host asks its water
// query at the eye (`water::WaterQuery::sample`, the point rule the walker and a game module use:
// a closed body inside its outline, a fill inside its flooded region, an open body in its outline
// or past it where the ground is below its level) and hands the answer over in
// `FrameDesc::eye_water`. It keys on the scene's water block, an outline and a level, never on a
// generator's name or a mesh's.
//
// **What it changes.** With the eye in a closed body's water the open sea's plane is not drawn
// (`gfx::k_eye_water_in` without `k_eye_water_open` in `ResolveParams::eye_water_flags`): seen from
// under a lake, every pixel of its bed below the sea's level was drawn as the sea's surface, a
// second water with a shore of its own lower than the eye (the forest's mark 14). A wrong picture
// removed, so it is behind no switch. Unset (a host that does not ask, the eye dry) the resolve
// reads 0 and draws exactly what it drew.

#include <core/base/types.h>
#include <domain/gfx/visibility_resolve.h>

namespace engine::renderer {

// The host's answer at the eye. `in_water`: the eye stands under the body's surface and inside its
// outline; `open`: that body is the open sea; `level`: its level, world metres.
struct EyeWater {
  bool in_water = false;
  bool open = false;
  f64 level = 0.0;
};

// The band, metres, either side of the level inside which the last frame's answer stands, so a
// view at the waterline does not flicker as a wave passes: the waves' and the tide's reach over a
// lake under a light wind is centimetres, and a body's drawn lift is padded by as much.
inline constexpr f64 k_eye_water_band_m = 0.1;

// The next frame's answer from the query's (`wet` at the eye, the body's `level`, whether it is
// `open`) and the eye's height: in where wet and more than `band` under the level, out where dry
// or more than `band` over it, and between, `last`'s. Deterministic, no state of its own.
inline EyeWater eye_water_next(const EyeWater& last, bool wet, f64 level, bool open, f64 eye_y,
                               f64 band = k_eye_water_band_m) noexcept {
  EyeWater next;
  next.open = open;
  next.level = level;
  if (!wet || eye_y > level + band) return EyeWater{};
  if (eye_y < level - band) {
    next.in_water = true;
    return next;
  }
  next.in_water = last.in_water;
  return next.in_water ? next : EyeWater{};
}

// The answer as the resolve reads it (`gfx::ResolveParams::eye_water_*`): its flags, and the
// body's level less the eye's height `eye_y` (world metres). Dry writes nothing: the block's zeros.
inline void eye_water_resolve(const EyeWater& eye, f64 eye_y, gfx::ResolveParams& out) noexcept {
  if (!eye.in_water) return;
  out.eye_water_flags = gfx::k_eye_water_in | (eye.open ? gfx::k_eye_water_open : 0u);
  out.eye_water_depth_m = static_cast<f32>(eye.level - eye_y);
}

}  // namespace engine::renderer
