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

// Everything `resolve_settings` decides besides the maps, compared whole: `next` with the drawn
// maps put in equals `drawn` field by field (its own `operator==`), so what the resolve derives
// from the shadows asked for, from the path and the device, and every tunable it reads — the ones
// a field added later reads too — must be what is drawn, or the change is a rebuild. One field is
// the drawn side's alone: the pair account, which the GPU scene resolves with and a caller's
// resolve of the same settings has none of (`GpuScene::create`).
bool same_rest(const ResolvedSettings& drawn, const ResolvedSettings& next) noexcept {
  ResolvedSettings rest = next;
  copy_map_settings(rest, drawn);
  rest.pairs = drawn.pairs;
  return rest == drawn;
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
