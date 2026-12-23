#pragma once

// **A live body's flow, drawn, on the renderer's side** (roadmap R274; docs/subsystems/water.md,
// "The flow's own surface"): the switch and the specialization constant it sets on the water
// modules' pipelines. What is drawn is water_live_detail.slang's.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.water.live_detail` (false). Read when the resolve's pipelines are chosen
// (`resolve_pipeline_choice`), as W365's switch is, so it is set before the renderer is made; a
// host whose grids hold a stand-in of the live state's planes reads it too, before it makes them.
bool water_live_detail_tunable() noexcept;

// Sets `gfx::k_spec_water_live_detail` on `spec` where the switch is on, the scene has `water` and
// `diagnose`, the word its resolve is made with, says it holds a live body
// (`gfx::k_resolve_diagnose_water_live`); leaves `spec` as it was otherwise, so with the switch off
// every pipeline's word is the one before R274.
void water_live_detail_specialize(gfx::Specialization& spec, bool water, u32 diagnose) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_live_detail_specialize_class(gfx::Specialization& spec, u32 diagnose,
                                        u32 resolve_class) noexcept;

}  // namespace engine::renderer
