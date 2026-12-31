#pragma once

// **A smooth surface reflects the scene** (docs/subsystems/renderer.md, "Reflections on smooth
// surfaces"; roadmap R71).
//
// The resolve's ray-traced modules trace one ray along the mirror direction from every pixel of a
// material under `gfx::k_reflect_roughness_end` (surface_reflect.slang), wherever the frame traces
// and its scene has such a material: glass, polished stone and metal alike, by the material's own
// roughness and its reflected share at the view, never by a name.
//
// **What the ray meets: the frame's structures, and the eye's shell.** The water's reflection has
// one plane a frame and its mirrored frustum (water_reflect.h); panes face every way, and what a
// facade reflects is mostly behind the eye and beside it, which no plane's mirror holds. So where
// the frame keeps casters and the scene has a smooth surface, every view's cull carries the **eye's
// shell** (`fit_eye_shell_volume`, eye_shell.h): everything whose cluster sphere comes within
// `renderer.reflect.shell_m` of the eye, whatever the frustum, built non-opaque as casters at the
// camera's LOD, counted in `Stats::shadow_casters` and in the chain's capacity, and dropped first
// when it runs short — the world-space cache's volume of the same kind, so where the cache's shell
// is on as well the one volume is the larger of the two radii. Past the shell a reflection holds
// what the frame's cut and its other casters hold, and the sky beyond them.
//
// Everything is in the frame's space, the eye at the origin (ADR-0053).

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.reflect.surfaces`: 0 off, 1 on (the default wherever the resolve traces), 2 on in even
// frames and off in odd ones, so one flight measures both, 3 the diagnostic (each traced pixel red
// where its ray met nothing, green where it met a surface). True when frame `frame_index` traces.
bool surface_reflect_tunable(u64 frame_index) noexcept;

// The `gfx::ResolveParams::shadow_flags` bits frame `frame_index` sets where the scene has a smooth
// surface and the resolve traces: `k_shadow_surface_reflect`, with `_diagnostic` under 3; 0 off.
u32 surface_reflect_flags(u64 frame_index) noexcept;

// `renderer.reflect.shell_m` (32): the eye's shell's radius for the reflections' rays; 0 none, and
// a reflection holds what the frame's cut and its other casters hold.
f32 surface_reflect_shell_m() noexcept;

// `renderer.reflect.cut_m` (R253; gfx/reflect_cut.h; renderer.md, "A distance past which no mirror
// ray is traced"), **0 by default**: the distance from the eye, in whole metres, from which a
// smooth surface traces no mirror ray and takes the sky alone; 0, every smooth pixel traces. Read
// each time a resolve pipeline is chosen (`resolve_pipeline_choice`), as W373's switch is, so it is
// set before the renderer is made: changed later, the pipelines there are keep their distance and
// one made after (a shader's reload, a frame pass's first, a tile's queued set) takes the new one.
// The eye's shell and its casters are what they were.
u32 surface_reflect_cut_m() noexcept;
// Sets `gfx::k_spec_reflect_cut` on `spec` where the switch is over 0 and `reflects` (the resolve
// traces and the scene has a smooth material), and leaves `spec` as it was otherwise, so with the
// switch off every pipeline's words are the ones before R253.
void surface_reflect_cut_specialize(gfx::Specialization& spec, bool reflects) noexcept;

// `renderer.glass.through` (R235; renderer.md, "Glass seen through"), **0 by default**. The load
// reads it (`surface_transmit_enabled`): off, no material is marked seen through, the resolve's
// family is made without `gfx::k_spec_scene_transmit` and the early compile predicts none, so a
// scene compiles and draws what it did before R235; on, the panes are marked and the variant made.
// After the load, `surface_transmit_flags` is the bit a frame sets where the scene has a material
// seen through and the resolve traces, `gfx::k_shadow_surface_transmit`: turning the switch off
// takes the bit away at once (the pane opaque as before), turning it on takes effect at the next
// load. Its rays meet what a reflection's meet, the shell included.
bool surface_transmit_enabled() noexcept;
u32 surface_transmit_flags() noexcept;

// `renderer.glass.share` (R270; renderer.md, "A pane not seen through"), **0 by default**, read at
// the load: on, a material that states a transmission keeps 1 - t of its diffuse lobe wherever it
// is shaded, so where no ray goes through it the pane is dark and not painted with its tint. Its
// record is marked as `renderer.glass.through` marks it, and the pipelines that shade it are made
// with `gfx::k_spec_transmit_share`; off, neither, and a scene compiles and draws what it did. What
// is loaded keeps what it was loaded with until the next load, both ways; a mesh a tile brings
// after a change is marked by the switch as it then stands, beside panes marked by the old value.
// The two switches are apart: either, both or neither.
bool transmit_share_enabled() noexcept;

// `renderer.material.clear_coat` (R469; renderer.md, "A clear coat"), **0 by default**, read at the
// load: on, a material that states a coat has it packed into its record (`gfx::set_clear_coat`) and
// the pipelines that shade a material are made with `gfx::k_spec_scene_coat`; off, neither
// (that a scene then draws the bytes it drew is a card's to say, and none has yet). What is loaded
// keeps what it was loaded with until the next load; a tile's coated material in a scene loaded
// without one draws without its coat.
bool clear_coat_enabled() noexcept;

// `renderer.reflect.glossy` (R456; renderer.md, "Glossy reflections between a mirror and a matte";
// gfx/glossy_reflect.h), **0 by default**: 0 off, and nothing of it is marked, compiled or written;
// 1 the band from a mirror's roughness to 0.40 traces, a sample of the lobe where the accumulation
// has a history and one ray down the lobe's middle where it has none; 2 the sample at every pixel
// whatever the history, which is the cost's flight and grain on a screen; 3 the middle at every
// pixel. The load reads it (the materials marked, the pipelines' constant, the blocks' room), so
// turning it on takes effect at the next load; turned off, the frame's blocks go at once.
u32 surface_glossy_mode() noexcept;
bool surface_glossy_enabled() noexcept;
// The roughness under which a load marks a material as one that may reflect
// (`gfx::set_may_reflect`): the mirror's end, or the glossy band's with the switch on.
f32 surface_reflect_roughness_end() noexcept;

}  // namespace engine::renderer
