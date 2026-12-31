#pragma once

// **The room the timer has for a frame's zones** (T448, R547; docs/subsystems/renderer.md, "The
// timer says when it is full"): what `SceneRenderer::create` sizes its `gfx::GpuTimer` by, here so
// that a test with no device reads the same sum. A row that adds a timed pass adds its zones here
// in the same commit: a zone past the room is timed by nobody and counted in
// `FrameGpu::timer_zones_lost`. What holds the sum is `timer_capacity_tests.cpp`, whose table names
// every zone of the fullest frame of one view, checks the sum against it exactly, and draws that
// frame and requires none lost. The terms:
// - 74, the first view and what a frame has once, counted on 2026-12-27 (R547): 72 in the fullest
//   frame, the vertex path's with rays near, the maps far and every pass that is off by default,
//   and 2 of the three load tables below, which are not to spare. 15 for the frame passes: the
//   medium's four and its shafts' two (R465, which a frame with maps never opens: the room is one
//   sum), the rain's two, the accumulation's two, one each for the exposure, the white
//   balance, the collision, the textures' feedback and the encode. 11 for the uploads and the
//   tables: the upload, the two copies of a room that moves its meshes (R222), the tables' carry,
//   numbering, copy and expansion, the meshes' bounds, the nodes' measure, the morph shapes' cache,
//   the textures' residency. 9 for the camera: the nodes' two, the instances and their fold, the
//   cull, the index expansion, two draws, the occlusion term's Hi-Z. 4 for the pool's two runs. 9
//   for the cascades: as many for their cull, then their pool's two, their expansion and their
//   raster. 11 for the chain's seven and its cache's four, in two slot classes; 2 for the far
//   field. 4 for the sky. 7 for the half-rate pass, the sun's own, the bounce's two, the water's
//   reflection, the classes' and the resolve.
// - 16 a further view: its own cull, raster, Hi-Z, pool, trace and resolve zones.
// - 4 for sampling over time's inputs, the motion pass and the pool's second write, once a run:
//   whether the load asked for them or not, since a game may switch them in play (R496). They open
//   3; the fourth is the third load table's.
// - 1, the live bodies' fit (W241): one zone a frame whatever the views, in a scene that has one.
// - 1, the bounce's hits (R564, `renderer.gi.split`): one zone, every view's dispatch in it.
// - 1, the glare (R473, `renderer.display.glare`): one zone for its whole run, every image and view.
// - `k_max_frame_steps`: a zone a frame step (frame_step.h).
// - `k_resolve_classes` a view with the frame's zones on: a zone a class's draw (R406).
//
// **The margin is 0.** A renderer's first frame under a sky also makes the sky's load tables, a
// zone each (`k_sky_load_table_zones`), and the 2 of the first term and the 1 of the inputs' that
// the fullest later frame leaves unused are exactly those three: neither is there to be reclaimed.

#include <core/base/types.h>
#include <domain/gfx/resolve_classes.h>
#include <systems/renderer/frame_step.h>

namespace engine::renderer {

// The zones of the sky's load tables, one each: "sky transmittance", "sky multiscatter" and "sky
// glow transfer", made once a renderer, in the first frame it draws under a sky
// (scene_renderer.cpp, where `sky_.tables_built()` is false). **Nothing ties this count to them**:
// a fourth table there turns no test red, with a device or without, so whoever adds one raises
// this and the sum below by hand.
inline constexpr u32 k_sky_load_table_zones = 3;

// The zones a frame of `views` views has room for; `published` is `renderer.frame.zones`.
constexpr u32 timer_room(u32 views, bool published) noexcept {
  return 74 + 16 * (views - 1) + 4 + 1 + 1 + 1 + k_max_frame_steps +
         (published ? gfx::k_resolve_classes * views : 0u);
}

}  // namespace engine::renderer
