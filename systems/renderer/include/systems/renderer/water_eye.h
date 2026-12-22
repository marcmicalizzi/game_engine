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
//
// **The medium** (`renderer.water.underwater`, off): with the switch on and the body named by its
// scene instance (`EyeWater::instance`), the frame is drawn through that body's water: Snell's
// window overhead, the water's own light outside it, and the bed and what stands in the water
// dimmed and fogged by its optics (domain/gfx/shaders/water_eye.slang).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>

namespace engine::renderer {

// No instance named: the host knows the eye is in water and not which instance the water is.
inline constexpr u32 k_eye_water_no_instance = 0xffffffffu;

// The host's answer at the eye. `in_water`: the eye stands under the body's surface and inside its
// outline; `open`: that body is the open sea; `level`: its level, world metres; `instance`: the
// body's place in `SceneData::instances`, whose water the medium is.
struct EyeWater {
  bool in_water = false;
  bool open = false;
  u32 instance = k_eye_water_no_instance;
  f64 level = 0.0;
};

// The first of `instances` (`SceneData::instances`) that places `mesh`, or
// `k_eye_water_no_instance`: a water body's mesh has one, which a host names once for its bodies
// when a scene is attached.
u32 eye_water_instance_of(const Vector<gfx::InstanceDesc>& instances, u32 mesh) noexcept;

// `renderer.water.underwater` (false). Read where the resolve's pipeline is chosen, so a switch
// turned after a load draws from the next one.
bool water_underwater_tunable() noexcept;

// Sets `gfx::k_spec_water_underwater` on `spec` for a scene with water and the switch on, and
// leaves `spec` as it was otherwise, so with the switch off every pipeline's word is the one before
// the medium. The class fold sets it on **every** class of such a scene, not the water classes
// alone: under water the sky's pixels and the ground's are the water's too.
void water_underwater_specialize(gfx::Specialization& spec, bool water) noexcept;

// The band, metres, either side of the level inside which the last frame's answer stands, so a
// view at the waterline does not flicker as a wave passes: the waves' and the tide's reach over a
// lake under a light wind is centimetres, and a body's drawn lift is padded by as much.
inline constexpr f64 k_eye_water_band_m = 0.1;

// The next frame's answer from the query's (`wet` at the eye, the body's `level`, whether it is
// `open`) and the eye's height: in where wet and more than `band` under the level, out where dry
// or more than `band` over it, and between, `last`'s. `instance` is the body's, carried through.
// Deterministic, no state of its own.
inline EyeWater eye_water_next(const EyeWater& last, bool wet, f64 level, bool open, f64 eye_y,
                               f64 band = k_eye_water_band_m,
                               u32 instance = k_eye_water_no_instance) noexcept {
  EyeWater next;
  next.open = open;
  next.level = level;
  next.instance = instance;
  if (!wet || eye_y > level + band) return EyeWater{};
  if (eye_y < level - band) {
    next.in_water = true;
    return next;
  }
  next.in_water = last.in_water;
  return next.in_water ? next : EyeWater{};
}

// The answer as the resolve reads it (`gfx::ResolveParams::eye_water_*`): its flags with the body's
// instance plus one in bits 2 to 31, and the body's level less the eye's height `eye_y` (world
// metres). Dry writes nothing: the block's zeros. An instance past 1,073,741,822 does not fit the
// thirty bits: it is left unnamed, as one the host did not name is, and the frame is drawn as with
// `renderer.water.underwater` off, never through another instance's water. No loaded scene comes
// near it: `GpuScene` refuses one past 2^24 (instance, cluster) pairs.
inline void eye_water_resolve(const EyeWater& eye, f64 eye_y, gfx::ResolveParams& out) noexcept {
  if (!eye.in_water) return;
  out.eye_water_flags = gfx::k_eye_water_in | (eye.open ? gfx::k_eye_water_open : 0u);
  if (eye.instance < (0xffffffffu >> gfx::k_eye_water_instance_shift))
    out.eye_water_flags |= (eye.instance + 1u) << gfx::k_eye_water_instance_shift;
  out.eye_water_depth_m = static_cast<f32>(eye.level - eye_y);
}

}  // namespace engine::renderer
