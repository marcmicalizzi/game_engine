#pragma once

// **Which lights of a sky can reach anything a frame shades** (docs/subsystems/renderer.md, "A sun
// that reaches nothing asks no ray"; roadmap R450).
//
// A sky's light is dark at a point for one reason: the planet stands between them. The shaders ask
// it per point (sky.slang, `sky_light_at`: a light under the point's own horizon is multiplied by
// zero), after the point has traced its shadow ray. Over a whole frame the question has one answer
// for all points at once, because a higher point sees more of the sky than a lower one: a light
// under the horizon of the highest point the frame can shade is under every point's.
//
// So the question is asked once on the CPU, of the sky provider's own numbers — the planet's
// radius, the air's top, the light's direction, its angular radius and its strength — and of the
// height of the highest point. Nothing here knows an hour, a season or a provider.
//
// `renderer.shadow.skip_unreaching` (off by default) lets a frame act on it: a sun that reaches
// nothing asks for no shadow, and every point is still shaded by the zero the sky gives it.

#include <core/base/types.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/sky.h>

namespace engine::renderer {

class GpuScene;
class SkyPass;
struct FrameSky;
struct SceneData;

// Metres added to the highest point (itself never under the least height the shaders give a point,
// `gfx::k_sky_min_altitude_km`) before its horizon is taken. It is there for their float32
// arithmetic, whose error in this comparison is under 1e-6 of a height and so 10 cm at the top of a
// 100 km air: it alone holds the rule where a provider's light has no disc.
inline constexpr f64 k_light_reach_slack_m = 10.0;

// Whether a light outside the air can give any light to any point at or under `top_m` metres over
// the world's y = 0, which is the planet's ground (sky.slang, `sky_height_of`).
//
// `towards_y` is the y of the unit vector towards the light: the sine of its elevation, the same at
// every point of the flat world. A point at height h sees down to its horizon's dip, whose cosine
// is R / (R + h). The answer is no only where the light's whole disc stands under the dip of
// `top_m` plus the slack: the shaders test the disc's centre alone, so `angular_radius` is margin.
// The two together are worth more than 100 m of extra height at any `top_m` for a disc of the
// earth's sun or moon (renderer.md has the arithmetic).
//
// A light of no strength reaches nothing. Any number that is not finite, and a planet with no
// radius, answers yes: what is not known keeps its rays.
bool light_can_reach(const scene_gen::Atmosphere& air, f32 towards_y, f32 angular_radius,
                     f32 illuminance, f64 top_m) noexcept;

// The height, metres over y = 0, no point the frame shades stands above, for `light_can_reach`.
//
// The scene's bounding sphere's top, where the bounds are the scene: one read whole, with no world
// streamed into it and no terrain under it (whose rings and tiles are laid out past the bounds as
// the eye goes), and with no instance placed again since the load (`moved`). Everywhere else the
// top of the provider's air, which is the most a world under that sky can hold.
//
// `eye_y` is the frame's eye. The resolve and the hits measure a point's height from the eye's
// (sky.slang reads `world.y` of a point in the frame's space, whose origin is the eye), so under an
// eye below y = 0 a point is taken to stand higher than it does, by as much; the answer covers
// both readings.
f64 shaded_top_m(const SceneData& scene, const scene_gen::Atmosphere& air, bool moved,
                 f64 eye_y) noexcept;

// **The lights' two bits as a view's block is given them**, `gfx::k_shadow_sun` and
// `gfx::k_shadow_lights`; the block's other shadow bits are set beside these. With traced shadows
// both, and without them neither. Under the cascaded maps alone the sun's always, with the maps',
// and the lights' where a map is a light's of the array (the moon by night, a lamp's own).
//
// So the lights' bit never comes without the sun's (roadmap R523). The bounce's pass rests on it:
// it reads either bit as "this frame traces" where it read the sun's (gi_update.slang,
// `k_gi_traced`), and the two readings are one until `clear_sun_queries` below. A path that sets
// the lights' bit goes through one of these two, which light_reach_tests.cpp holds to it.
u32 traced_shadow_flags(bool traced) noexcept;
u32 mapped_shadow_flags(bool array_light) noexcept;

// Takes the sun out of what a view's block asks shadows for: `gfx::k_shadow_sun`, and the far
// field's own sun ray (`gfx::k_far_word_sun`), which is asked where the first ray met nothing.
// `gfx::k_shadow_lights` stays: it is what the bounce's pass reads to know the frame traces.
void clear_sun_queries(gfx::ResolveParams& resolve) noexcept;

// `renderer.shadow.skip_unreaching`, read once a frame and view.
bool skip_unreaching_tunable() noexcept;

// What `SceneRenderer::record_frame` calls once a view, when everything else has written the
// block's flags: nothing with the setting off or without a sky; otherwise `clear_sun_queries` where
// the sun cannot reach the scene.
void drop_unreaching_sun(gfx::ResolveParams& resolve, const SkyPass& sky, const FrameSky& frame,
                         const GpuScene& scene, f64 eye_y) noexcept;

}  // namespace engine::renderer
