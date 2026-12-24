#pragma once

// **The water reflects the scene: the mirrored caster volume** (docs/subsystems/water.md,
// "Shading"; docs/subsystems/renderer.md, "Shadows"; roadmap R129).
//
// The resolve's ray-traced water modules trace one ray per water pixel along the view reflected off
// the wave normal against the frame's top-level structure (`water_reflect.slang`). A reflection's
// volume is the **mirrored frustum**, which the frame's cut does not hold: what the water shows is
// what a camera reflected in its plane sees, so a tree over the eye's shoulder or a mountain above
// the frame's top edge is in the water and in no view. A pair that stands there is therefore made a
// **caster** of the view — built into the structures non-opaque, never drawn, counted in
// `Stats::shadow_casters` and in the chain's capacity like any caster — by one more caster volume
// in the view's cull block, behind the shadows' own: the view's closed frustum reflected in the
// plane `y = level`, cut by the plane itself (only what stands above the water is reflected) and
// held inside a sphere of `gfx::k_water_reflect_m` round the eye (the reflection ray's reach).
//
// **Why a volume rather than a run of its own.** The cull pass already tests a pair its frustum
// rejects against the view's caster volumes and keeps one inside as a caster at the camera's own
// LOD, with every test a caster takes; a pair its frustum keeps is drawn or a cone caster already,
// so a separate mirrored run would put it in the structures twice. The volume costs the pairs the
// frustum rejects one more plane test each, needs no change to the cull shader, and leaves the
// drawn and caster entries a partition of the frame's pairs (renderer.md, "The ray tracing chain's
// index space"). What it gives up: the cull counts the mirrored casters with the others, so the
// frame cannot say how many of its casters the reflection asked for (a measurement takes the
// difference with `renderer.water.reflect` cycling).
//
// **One plane a frame** (`GpuScene::water_reflect_level`): the open body's level when the scene has
// one, else the level of the body nearest the eye. A body at another level still traces against
// everything the structures hold — its reflection loses only what stands outside every view and
// outside the chosen plane's mirrored frustum.
//
// Everything is in the frame's space, the eye at the origin (ADR-0053).

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/gfx/pipeline.h>
#include <systems/renderer/caster_volume.h>

namespace engine::renderer {

// The closed frustum of `view_proj` reflected in the plane `y = level`, above that plane and inside
// the sphere of `reach` round the eye. False, and an empty volume, when the eye is not above the
// plane (looking up from under the water reflects nothing this way) or the projection has no
// frustum.
bool fit_water_reflect_volume(const Mat4& view_proj, f32 level, f32 reach,
                              const CasterBounds& bounds, CasterVolume& out) noexcept;

// `renderer.water.reflect`: 0 off, 1 on (the default), 2 on in even frames and off in odd ones, 3 a
// cycle of four frames — off, on with no hit shadow, at half rate, at every pixel — so one flight
// measures them all. True when frame `frame_index` reflects.
bool water_reflect_tunable(u64 frame_index) noexcept;

// `renderer.water.reflect_volume` (true): the mirrored caster volume. False reflects only what the
// frame's cut holds, which is the test's way to show what the volume adds.
bool water_reflect_volume_tunable() noexcept;

// `renderer.water.reflect_shadow`: the hit's sun shadow — 0 none, 1 half rate (the default), 2
// every pixel; 3 the diagnostic, both rate bits, each water pixel a colour saying what its rays met
// (water_reflect.slang) — as the `gfx::ResolveParams::shadow_flags` bits beside
// `k_shadow_water_reflect`, or under `renderer.water.reflect` 3 the rate frame `frame_index` takes
// in the cycle.
u32 water_reflect_shadow_flags(u64 frame_index) noexcept;

// `renderer.water.reflect_lite` (false; R325, docs/experiments/resolve-in-passes.md, "The water's
// own rays"): a water pixel's reflected hit shaded by fewer terms, a shortcut the owner judges —
// as `gfx::k_resolve_diagnose_water_reflect_lite` in the word that keys the resolve's pipeline
// (`resolve_diagnose_of`), read when the renderer is made, so off is the pipeline without it.
// R329: by halves — `true` both (R325's), `ambient` or `root` one each — so the word is 0, both
// bits, `..._lite_ambient` or `..._lite_root`.
u32 water_reflect_lite_word() noexcept;

// `renderer.water.live_relief_mm` (0, off; R273, 2026-12-16; water-shading.md, "Thin live water on
// the ground"): a relief, metres, that the GPU scene packs into every terrain layer's entry for
// thin live water's film to take its knee at, read when a scene is loaded; 0 packs none. A stand-in
// for each layer's own relief until a layer declares one, there to be looked at before it is kept.
f32 water_live_relief_tunable_m() noexcept;

// `renderer.water.shore_fade` (`baked`; roadmap W373; water.md, "The shore"): which still water
// fades its top in from the waterline, as the value of `gfx::k_spec_water_shore_fade` —
// `gfx::k_water_shore_fade_baked` (0, the default), `..._both`, `..._neither` or `..._mirror`
// (W375). Read when the resolve's pipeline is chosen (`resolve_pipeline_choice`, at the renderer's
// making and at every later choice, as W369's switch), so it is set before the renderer is made;
// set on a pipeline's word only off the default, so the default's words are the ones before W373.
u32 water_shore_fade_tunable() noexcept;

// Sets `gfx::k_spec_water_shore_fade` on `spec` to that value where `water` and the value is not
// the default, and leaves `spec` as it was otherwise: the one rule `resolve_pipeline_choice` takes
// with the scene's water.
void water_shore_fade_specialize(gfx::Specialization& spec, bool water) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`, the water and the wet ground, which
// holds the ground inside a live grid's film), so the mask is read here alone.
void water_shore_fade_specialize_class(gfx::Specialization& spec, u32 resolve_class) noexcept;

// `renderer.water.reflect_pass` (false; roadmap R380; resolve-in-passes.md, "The water's reflection
// in a pass"): the water's reflection rays and the shading of what they meet in a compute pass
// before the resolve, which reads the radiance. Read once, when a renderer is made
// (`SceneRenderer::water_reflect_pass_built`); every later choice of a pipeline is by what it read
// then, since the pass, its buffer and the resolve that reads it are one thing.
bool water_reflect_pass_tunable() noexcept;

// Sets `gfx::k_spec_water_reflect_pass` on `spec` where `on`, and leaves `spec` as it was otherwise:
// a renderer without the pass asks for its pipelines with the words it gave before R380. That the
// driver makes the same programs of the traced water modules, whose SPIR-V holds the new read, is
// expected and yet to be read (resolve-in-passes.md). `on` is the renderer's answer, never the
// tunable's: a resolve that reads planes no pass wrote would draw garbage.
void water_reflect_pass_specialize(gfx::Specialization& spec, bool on) noexcept;
// The same for a class's pipeline: the classes whose pixels may be water, as W373's above.
void water_reflect_pass_specialize_class(gfx::Specialization& spec, bool on,
                                         u32 resolve_class) noexcept;
// The pass's module beside the resolve's of the same scene: the ground's layers and the stochastic
// materials a hit samples are the resolve's modules' own difference, so the pass has it too.
const char* water_reflect_pass_module(bool terrain, bool stochastic) noexcept;

}  // namespace engine::renderer
