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

// `renderer.water.wet_reach` (false). Read when a scene's shore records are uploaded, which builds
// the table; the pipelines then follow the table the scene holds (`ScenePipelineFacts::wet_reach`)
// and not the switch, so a switch turned after a load changes nothing until the next one. The early
// compile, which runs before the scene, guesses the fact from the switch, and its key carries the
// guess.
bool water_wet_reach_tunable() noexcept;

// Sets `gfx::k_spec_water_wet_reach` on `spec` where the scene holds a table, and leaves `spec` as
// it was otherwise, so with the switch off every pipeline's word is the one before R330.
void water_wet_reach_specialize(gfx::Specialization& spec, bool table) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_wet_reach_specialize_class(gfx::Specialization& spec, bool table,
                                      u32 resolve_class) noexcept;

// With the switch on, the table over `shores`: its header in `reach`, and in `bytes` the whole
// buffer `gfx::ResolveParams::water_shores` then names, the records, the header and the cells. With
// it off, or where no table can be made (gfx::build_wet_reach), `reach.width` is 0 and `bytes` is
// empty: the records are uploaded from where they stand, and nothing of the table is made or held.
void water_reach_upload(const Vector<gfx::WaterShore>& shores,
                        const Vector<gfx::InstanceDesc>& instances, gfx::WetReach& reach,
                        Vector<u8>& bytes);

// Whether a table holds `mesh`'s instances where they stood at the load, so that none may be moved:
// it is a water body's or a channel's and `reach` is a table. Says so in `error`.
bool water_reach_pins(const gfx::WetReach& reach, const SceneData& data, u32 mesh,
                      std::string* error);

}  // namespace engine::renderer
