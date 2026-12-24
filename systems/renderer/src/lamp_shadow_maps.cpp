#include "renderer_log.h"

#include <core/log/log.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/lamp_shadow_maps.h>

#include <cmath>

namespace engine::renderer {

namespace {

tunables::Int shadow_lamp_maps{
    "renderer.shadow.lamp_maps", 0, 0, static_cast<i64>(gfx::k_max_lamp_maps),
    "On a card that traces no shadow ray, at most this many spot lamps nearest the eye cast "
    "shadows from a depth map of their own, one more cascade's square of the atlas for all of "
    "them; 0 leaves every lamp unshadowed under the maps (R461; renderer.md, Lamps in the maps)"};

// The light is lit at all: `add_lamp_lights` leaves an unlit lamp out, so this is a caller's own.
// The kind is read by the ranges `light_sample` reads it by (material.slang), not by equality.
bool lit_spot(const gfx::ResolveLight& light) noexcept {
  const f32 kind = light.direction_type.w;
  return kind >= 0.5f && kind < 1.5f && light.color_intensity.w > 0.0f;
}

// Whether the cascades' cache is asked for (R49's `renderer.shadow.cascade_cache`). By its name,
// since a build may be without it, and there nobody asks.
bool kept_cascades_asked() noexcept {
  const tunables::Tunable* cache = tunables::find("renderer.shadow.cascade_cache");
  return cache != nullptr && cache->kind() == tunables::Kind::Bool &&
         static_cast<const tunables::Bool*>(cache)->get();
}

f32 near_plane(const gfx::ResolveLight& light) noexcept {
  return light.spot.z > k_lamp_map_min_near_m ? light.spot.z : k_lamp_map_min_near_m;
}

// What a lamp is ranked by: the eye's distance to its lit sphere, then to itself.
struct Ranked {
  f32 outside = 0.0f;
  f32 distance = 0.0f;
  u32 light = 0;
};

// Strictly before: an equal pair keeps the array's order, which the insertion below visits in.
bool before(const Ranked& a, const Ranked& b) noexcept {
  if (a.outside != b.outside) return a.outside < b.outside;
  return a.distance < b.distance;
}

}  // namespace

bool lamp_map_candidate(const gfx::ResolveLight& light) noexcept {
  if (!lit_spot(light) || !(light.spot.y >= k_lamp_map_min_cos) || !(light.spot.y < 1.0f))
    return false;
  // Past its own globe by enough that the perspective has a depth to divide by.
  return light.position_radius.w > 2.0f * near_plane(light);
}

void fit_lamp_shadow_maps(std::span<const gfx::ResolveLight> lights, u32 first, u32 wanted,
                          u32 cascades, u32 shadow_map, LampShadowMaps& out) noexcept {
  out.count = 0;
  out.too_wide = 0;
  out.side = lamp_map_side(shadow_map);
  if (wanted > gfx::k_max_lamp_maps) wanted = gfx::k_max_lamp_maps;
  if (wanted == 0) return;
  Ranked best[gfx::k_max_lamp_maps];
  u32 kept = 0;
  for (u32 i = first; i < lights.size(); ++i) {
    const gfx::ResolveLight& light = lights[i];
    if (!lamp_map_candidate(light)) {
      if (lit_spot(light) && light.spot.y < k_lamp_map_min_cos) ++out.too_wide;
      continue;
    }
    Ranked lamp;
    lamp.light = i;
    lamp.distance = length(light.position_radius.xyz());  // the eye is the frame's origin
    const f32 outside = lamp.distance - light.position_radius.w;
    lamp.outside = outside > 0.0f ? outside : 0.0f;
    // Insertion into the few kept, nearest first.
    u32 at = kept;
    while (at > 0 && before(lamp, best[at - 1]))
      --at;
    if (at >= wanted) continue;
    if (kept < wanted) ++kept;
    for (u32 k = kept - 1; k > at; --k)
      best[k] = best[k - 1];
    best[at] = lamp;
  }
  for (u32 m = 0; m < kept; ++m) {
    const gfx::ResolveLight& light = lights[best[m].light];
    const f32 cos_outer = light.spot.y;
    const f32 tan_outer = std::sqrt(1.0f - cos_outer * cos_outer) / cos_outer;
    gfx::LampShadowMap& map = out.maps[m];
    map = gfx::make_lamp_shadow_map(light.position_radius.xyz(),
                                    normalize(light.direction_type.xyz()), tan_outer,
                                    near_plane(light), light.position_radius.w, out.side);
    map.owner = best[m].light + 1;
    map.x = cascades * shadow_map + (m & 1u) * out.side;
    map.y = (m >> 1) * out.side;
  }
  out.count = kept;
}

void lamp_map_params(const LampShadowMaps& lamps, gfx::ShadowMapParams& maps,
                     gfx::LampMapParams& out) noexcept {
  out = gfx::LampMapParams{};
  for (u32 m = 0; m < lamps.count; ++m)
    out.maps[m] = lamps.maps[m];
  out.count = lamps.count;
  out.side = lamps.side;
  out.bias_texels = k_shadow_bias_texels;
  maps.light_right.w = static_cast<f32>(lamps.count);
}

gfx::ShadowCascade shadow_run_view(const ShadowCascades& cascades, const LampShadowMaps& lamps,
                                   u32 run) noexcept {
  if (run < cascades.count) return cascades.cascades[run];
  gfx::ShadowCascade view;
  view.view_proj = gfx::lamp_map_view_proj(lamps.maps[run - cascades.count]);
  return view;
}

ShadowTile shadow_run_tile(const ShadowCascades& cascades, const LampShadowMaps& lamps,
                           u32 shadow_map, u32 run) noexcept {
  if (run < cascades.count) return ShadowTile{run * shadow_map, 0, shadow_map};
  const gfx::LampShadowMap& map = lamps.maps[run - cascades.count];
  return ShadowTile{map.x, map.y, lamps.side};
}

u32 shadow_lamp_maps_tunable() noexcept { return static_cast<u32>(shadow_lamp_maps.get()); }

u32 resolve_lamp_maps(bool hybrid, u32 cascades, u32 shadow_map) noexcept {
  const u32 asked = shadow_lamp_maps_tunable();
  if (asked == 0u || hybrid) return 0u;
  if (!lamp_maps_fit_atlas(cascades, shadow_map)) {
    ENGINE_LOG_WARN(log_renderer, "lamps' shadow maps off: the atlas would be wider than 16384",
                    log::field("cascades", cascades), log::field("shadow_map", shadow_map));
    return 0u;
  }
  // The cache yields, whichever switch was set first (`ResolvedSettings::may_keep_cascades`).
  if (kept_cascades_asked()) {
    ENGINE_LOG_WARN(log_renderer,
                    "renderer.shadow.cascade_cache refused beside renderer.shadow.lamp_maps",
                    log::field("lamp_maps", asked),
                    log::field("reason", "the lamps' tiles are cleared with the whole atlas"));
  }
  return asked;
}

void lamp_maps_specialize(gfx::Specialization& spec, bool shadows) noexcept {
  if (!shadows && shadow_lamp_maps_tunable() != 0u) spec.set(gfx::k_spec_scene_lamp_maps, 1u);
}

}  // namespace engine::renderer
