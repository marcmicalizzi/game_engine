#pragma once

// **Lamps in the maps** (roadmap R461; docs/subsystems/renderer.md, "Lamps in the maps"): which of
// a frame's lamps get a depth map of their own on a card that traces no shadow ray, and the maps
// fit to them. Pure arithmetic on the CPU, once a frame, over the frame's light array: nothing here
// touches a device or allocates.
//
// A lamp's map is **one more run of the cascades' machinery and nothing beside it**: a run of the
// visible list behind the cascades', culled by the same pass with the lamp's six planes and the
// camera's own LOD, posed by the same pool pass, drawn by the same depth-only pipelines into a tile
// of the same atlas, and read behind the same query. The tiles are the quarters of one more
// cascade's square, on the atlas's right.
//
// **What gets one, in this first stage**: a spot lamp (`gfx::k_light_spot`: a scene's or a placed
// prop's `lamp` with a direction) whose cone one perspective can hold. A point lamp or a fire needs
// six, and is lit through walls as before.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/lamp_shadow_map.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/shadow_cascades.h>

#include <span>

namespace engine::renderer {

// The runs a frame's shadow maps draw at most: every cascade's, then every lamp's.
inline constexpr u32 k_max_shadow_runs = gfx::k_max_shadow_cascades + gfx::k_max_lamp_maps;

// **The widest cone one map holds**: a half-angle of 75 degrees, its cosine. A tile's texels are
// one width everywhere at a given depth, and that width goes with the tangent of the half-angle: at
// 75 degrees it is 3.7 times a 45 degree cone's, it runs away past there, and at 90 there is no
// tile at all. A choice, not a measurement. A wider spot is what several faces are for, and is
// counted.
inline constexpr f32 k_lamp_map_min_cos = 0.25881905f;
// The nearest a lamp's map begins where its globe says less, metres: a lamp of no radius still
// needs a near plane, and a centimetre keeps the depth's precision (`b / d`) where a caster is.
inline constexpr f32 k_lamp_map_min_near_m = 0.01f;

// A tile of the atlas, in texels.
struct ShadowTile {
  u32 x = 0;
  u32 y = 0;
  u32 side = 0;
};

// A frame's lamps with a map.
struct LampShadowMaps {
  u32 count = 0;
  u32 side = 0;      // texels a side of a tile
  u32 too_wide = 0;  // lit spots with no map for a cone past what one holds
  gfx::LampShadowMap maps[gfx::k_max_lamp_maps];
};

// Texels a side of a lamp's tile beside cascades of `shadow_map` texels: half, so that the 2 x 2 of
// them is one cascade's square.
constexpr u32 lamp_map_side(u32 shadow_map) noexcept { return shadow_map / 2; }
// The atlas's width in cascades' squares: the cascades, and one more where lamps have maps.
constexpr u32 shadow_atlas_tiles(u32 cascades, u32 lamp_maps) noexcept {
  return cascades + (lamp_maps != 0 ? 1u : 0u);
}
// Whether that atlas is no wider than an image may be on every device the maps run on (16,384
// texels, the size `resolve_settings` holds four cascades to).
constexpr bool lamp_maps_fit_atlas(u32 cascades, u32 shadow_map) noexcept {
  return u64{shadow_atlas_tiles(cascades, 1u)} * shadow_map <= 16384u;
}

// **Whether a light of the array may have a map**: a lit spot whose cone one perspective holds and
// whose reach is past its own globe. The one place a lamp's own word on casting is asked: a scene
// that marks a lamp as casting no shadow (roadmap R464) leaves it out here.
bool lamp_map_candidate(const gfx::ResolveLight& light) noexcept;

// The frame's maps: at most `wanted` of the candidates among `lights[first..]`, **nearest the eye**
// by the distance from the eye (the frame's origin) to the lamp's lit sphere — 0 for an eye inside
// it — then to the lamp itself, then by their place in the array, so a frame of the same lamps from
// the same eye takes the same ones in the same order. The tiles stand right of `cascades` squares
// of `shadow_map` texels.
void fit_lamp_shadow_maps(std::span<const gfx::ResolveLight> lights, u32 first, u32 wanted,
                          u32 cascades, u32 shadow_map, LampShadowMaps& out) noexcept;

// The block behind the frame's `gfx::ShadowMapParams`, and `light_right.w` of that one, which says
// it is there.
void lamp_map_params(const LampShadowMaps& lamps, gfx::ShadowMapParams& maps,
                     gfx::LampMapParams& out) noexcept;

// **A run's light view and tile**: run `r` is cascade `r` for the first `cascades.count`, then the
// lamps'. A lamp's view states no texel (`texel_world` 0): its cut is the picture's, since a
// perspective map's texel has no one size in the world to cut by.
gfx::ShadowCascade shadow_run_view(const ShadowCascades& cascades, const LampShadowMaps& lamps,
                                   u32 run) noexcept;
ShadowTile shadow_run_tile(const ShadowCascades& cascades, const LampShadowMaps& lamps,
                           u32 shadow_map, u32 run) noexcept;

// `renderer.shadow.lamp_maps` (0; read when the settings are resolved): at most this many lamps
// with a map, up to `gfx::k_max_lamp_maps`.
u32 shadow_lamp_maps_tunable() noexcept;
// `ResolvedSettings::lamp_maps` under the cascaded maps: the tunable, but 0 under hybrid, whose
// resolve traces a lamp's shadow already, and 0 with a line in the log where the atlas would be too
// wide (`lamp_maps_fit_atlas`). **Where lamps have maps no cascade is kept between frames**: a kept
// tile needs an atlas that is not cleared whole, which the lamps' tiles are drawn into. A cache
// asked for beside them is refused here in one line naming both switches, and the lamps' number is
// what it was.
u32 resolve_lamp_maps(bool hybrid, u32 cascades, u32 shadow_map) noexcept;
// Sets `gfx::k_spec_scene_lamp_maps` on an untraced resolve's `spec` where the switch is on; off,
// or on a pipeline that traces its shadows (`shadows`), `spec` is untouched.
void lamp_maps_specialize(gfx::Specialization& spec, bool shadows) noexcept;

}  // namespace engine::renderer
