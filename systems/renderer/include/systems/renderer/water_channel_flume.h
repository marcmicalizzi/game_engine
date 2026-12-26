#pragma once

// **A baked stream's stationary wave held to a flume's table, on the renderer's side** (roadmap
// W387; docs/subsystems/water.md, "The surface over the clasts"): the switch and the specialization
// constant it sets on the water modules' pipelines. The laws are water.slang's, their double mirror
// systems/water/channel.h's, their sources docs/experiments/stream-stationary-wave.md's.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>

namespace engine::renderer {

// `renderer.water.channel_flume` (false). Read when the resolve's pipelines are chosen, so a switch
// turned after a scene is loaded changes nothing until its pipelines are made again.
bool water_channel_flume_tunable() noexcept;

// Sets `gfx::k_spec_water_channel_flume` on `spec` where `water` and the switch is on, and leaves
// `spec` as it was otherwise, so with the switch off every pipeline's word is the one before W387.
void water_channel_flume_specialize(gfx::Specialization& spec, bool water) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_channel_flume_specialize_class(gfx::Specialization& spec, u32 resolve_class) noexcept;

}  // namespace engine::renderer
