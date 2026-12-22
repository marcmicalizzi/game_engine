#pragma once

// **The wet ground's reach table, on the renderer's side** (roadmap R330;
// docs/subsystems/water.md, "The wet ground's reach table"): the switch, the specialization
// constant it sets on the water modules' pipelines, and the bytes the GPU scene uploads its shore
// records as. The table itself, its builder and the reason it changes no byte of the picture are
// domain/gfx/wet_reach.h's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/wet_reach.h>
#include <systems/renderer/scene.h>

#include <string>

namespace engine::renderer {

// `renderer.water.wet_reach` (false). Read twice, each once: when a scene's shore records are
// uploaded, which builds the table, and when the resolve's pipeline is chosen, which reads it. So
// it is set before both; either one alone is the walk (no table: every pixel is told to walk; no
// constant: no pixel asks).
bool water_wet_reach_tunable() noexcept;

// Sets `gfx::k_spec_water_wet_reach` on `spec` where `water` and the switch is on, and leaves
// `spec` as it was otherwise, so with the switch off every pipeline's word is the one before R330.
void water_wet_reach_specialize(gfx::Specialization& spec, bool water) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_wet_reach_specialize_class(gfx::Specialization& spec, u32 resolve_class) noexcept;

// The bytes of the buffer `gfx::ResolveParams::water_shores` names: the records, the table's header
// and its cells. `reach` is the header, `width` 0 with the switch off or where no table can be made
// (gfx::build_wet_reach), and then no cells follow it. `shores` holds a record at least.
void water_reach_upload(const Vector<gfx::WaterShore>& shores,
                        const Vector<gfx::InstanceDesc>& instances, gfx::WetReach& reach,
                        Vector<u8>& bytes);

// Whether a table holds `mesh`'s instances where they stood at the load, so that none may be moved:
// it is a water body's or a channel's and `reach` is a table. Says so in `error`.
bool water_reach_pins(const gfx::WetReach& reach, const SceneData& data, u32 mesh,
                      std::string* error);

}  // namespace engine::renderer
