#pragma once

// **Which settings changes a running renderer swaps in, and which it is rebuilt for** (roadmap
// R405, its second part; ADR-0087 decision 9; renderer.md, "A settings change swapped at a frame's
// boundary"; docs/experiments/pipelines-before-the-first-frame.md, section 8).
//
// A host that is asked for new settings for a scene it is drawing either rebuilds the GPU scene
// and the renderer (what every change was before R405, and still is with `renderer.pipelines.swap`
// off) or asks the renderer for the change (`SceneRenderer::request_settings`), which makes the
// pipelines the new settings lack on a thread of its own while the old ones draw and swaps them in
// at a frame's boundary. This header is the rule that tells the two apart, with no device: two
// settings resolved against the same device and scene, compared.
//
// **What the swap makes today: the shadow maps.** A change of the maps' mode or size — off to
// `csm`, back, or another count of cascades, size or reach — that leaves everything the rays
// decide as it was. The maps are drawn by pipelines of their own (the cascades' depth-only
// rasterizers) into an atlas of their own, and the GPU scene keeps a run of its visible list per
// cascade; the swap's frame makes the atlas and those runs again at the new count (the owner,
// 2026-12-20: no scene keeps the cascades' room for a mode it is not in). **Everything else is a
// rebuild**, the traced shadows first: turning the rays on or off changes whether the frame builds
// acceleration structures at all, whether the cull keeps casters, the bounce and two-pass
// occlusion (`resolve_settings`), which are the scene's own structures and not a pipeline list.
// Which other settings join the swap is R405's later work, each with the buffers it sizes.

#include <core/base/types.h>
#include <systems/renderer/settings.h>

namespace engine::renderer {

enum class SettingsChange : u8 {
  unchanged,  // nothing drawn differs: the same pipelines, the same buffers
  swap,       // only the shadow maps differ: made in the background and swapped at a boundary
  rebuild,    // something the swap does not make differs: the scene and the renderer made again
};

const char* settings_change_name(SettingsChange change) noexcept;

// The fields of `from` the shadow maps' mode and size set, into `to`: `csm`, the cascades and
// their texel cut as resolved, and the settings that ask for them (`shadows`, `shadow_cascades`,
// `shadow_map`, `shadow_distance`). Nothing else of `to` is touched.
void copy_map_settings(ResolvedSettings& to, const ResolvedSettings& from) noexcept;

// What a change from `drawn` to `next` is, both resolved against the same device and scene:
// `unchanged` where the maps' fields and everything else agree, `swap` where only the maps' fields
// differ, `rebuild` where anything else does (the settings asked for, or any other field they
// resolved to, compared whole; only the pair account, which `drawn` alone carries, is left out).
SettingsChange settings_change(const ResolvedSettings& drawn,
                               const ResolvedSettings& next) noexcept;

}  // namespace engine::renderer
