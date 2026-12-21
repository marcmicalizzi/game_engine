#include <systems/renderer/settings_swap.h>

namespace engine::renderer {

const char* settings_change_name(SettingsChange change) noexcept {
  switch (change) {
    case SettingsChange::unchanged: return "unchanged";
    case SettingsChange::swap: return "swap";
    case SettingsChange::rebuild: return "rebuild";
  }
  return "rebuild";
}

void copy_map_settings(ResolvedSettings& to, const ResolvedSettings& from) noexcept {
  to.csm = from.csm;
  to.shadow_cascades = from.shadow_cascades;
  to.shadow_texel_lod = from.shadow_texel_lod;
  to.shadow_texel_error = from.shadow_texel_error;
  to.shadow_texel_cover = from.shadow_texel_cover;
  to.settings.shadows = from.settings.shadows;
  to.settings.shadow_cascades = from.settings.shadow_cascades;
  to.settings.shadow_map = from.settings.shadow_map;
  to.settings.shadow_distance = from.settings.shadow_distance;
}

namespace {

// Whether the maps' fields agree: what `copy_map_settings` copies.
bool same_maps(const ResolvedSettings& a, const ResolvedSettings& b) noexcept {
  return a.csm == b.csm && a.shadow_cascades == b.shadow_cascades &&
         a.shadow_texel_lod == b.shadow_texel_lod &&
         a.shadow_texel_error == b.shadow_texel_error &&
         a.shadow_texel_cover == b.shadow_texel_cover && a.settings.shadows == b.settings.shadows &&
         a.settings.shadow_cascades == b.settings.shadow_cascades &&
         a.settings.shadow_map == b.settings.shadow_map &&
         a.settings.shadow_distance == b.settings.shadow_distance;
}

// What `resolve_settings` decides from the shadows asked for besides the maps, and what it decides
// from the path and the device that the swap does not make: equal settings resolve to equal
// values here unless a tunable read at the resolve changed between the two, which this catches.
bool same_rest(const ResolvedSettings& a, const ResolvedSettings& b) noexcept {
  return a.direct == b.direct && a.vertex_path == b.vertex_path && a.ray_path == b.ray_path &&
         a.shadows == b.shadows && a.hybrid == b.hybrid && a.rt_chain == b.rt_chain &&
         a.gi_mode == b.gi_mode && a.occlusion == b.occlusion && a.casters == b.casters &&
         a.caster_instances == b.caster_instances && a.caster_horizon == b.caster_horizon &&
         a.caster_horizon_m == b.caster_horizon_m && a.static_forms == b.static_forms &&
         a.shadow_opaque_coverage == b.shadow_opaque_coverage &&
         a.shadow_coverage_table == b.shadow_coverage_table &&
         a.shadow_micromaps == b.shadow_micromaps && a.vertex_indexed == b.vertex_indexed &&
         a.deform_pass == b.deform_pass && a.reconstruction_inputs == b.reconstruction_inputs &&
         a.accumulation == b.accumulation && a.caster_index_fallback == b.caster_index_fallback;
}

}  // namespace

SettingsChange settings_change(const ResolvedSettings& drawn,
                               const ResolvedSettings& next) noexcept {
  // `next` with the drawn maps: whatever still differs is not the maps'.
  RenderSettings asked = next.settings;
  asked.shadows = drawn.settings.shadows;
  asked.shadow_cascades = drawn.settings.shadow_cascades;
  asked.shadow_map = drawn.settings.shadow_map;
  asked.shadow_distance = drawn.settings.shadow_distance;
  if (!(asked == drawn.settings) || !same_rest(drawn, next)) return SettingsChange::rebuild;
  return same_maps(drawn, next) ? SettingsChange::unchanged : SettingsChange::swap;
}

}  // namespace engine::renderer
