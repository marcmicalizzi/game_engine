#pragma once

// **A live body's lobe by a flume's runs, on the renderer's side** (roadmap W365;
// docs/subsystems/water.md, "The lobe by a flume's runs"): the switch and the specialization
// constant it sets on the water modules' pipelines. The law, its source and the engine's own
// choices round it are water.slang's (`water_live_flume_rms`).

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.water.live_flume_slope` (false). Read when the resolve's pipelines are chosen
// (`resolve_pipeline_choice`), as W369's and W373's switches are, so it is set before the renderer
// is made.
bool water_live_flume_tunable() noexcept;

// Sets `gfx::k_spec_water_live_flume` on `spec` where the switch is on, the scene has `water` and
// `diagnose`, the word its resolve is made with, says it holds a live body
// (`gfx::k_resolve_diagnose_water_live`); leaves `spec` as it was otherwise, so with the switch off
// every pipeline's word is the one before W365.
void water_live_flume_specialize(gfx::Specialization& spec, bool water, u32 diagnose) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_live_flume_specialize_class(gfx::Specialization& spec, u32 diagnose,
                                       u32 resolve_class) noexcept;

}  // namespace engine::renderer
