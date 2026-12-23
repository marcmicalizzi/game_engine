#pragma once

// **Whitecaps and wind streaks on open water, on the renderer's side** (roadmap W133;
// docs/subsystems/water.md, "Whitecaps and wind streaks"): the switch, which bodies carry a record,
// and the specialization constant the record's scene sets on the water modules' pipelines. The
// record itself and every number in it are domain/gfx/water_whitecaps.h's; `water_material_spectrum`
// writes it at the load and `water_wind_frame` with every table it redraws.

#include <core/base/types.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/water_whitecaps.h>
#include <systems/renderer/scene.h>

namespace engine::renderer {

// `renderer.water.whitecaps` (false). Read once when a scene is read, into every body's
// `SceneWater::whitecaps`; the pipelines then follow the bodies (`ScenePipelineFacts::whitecaps`)
// and not the switch, so a switch turned after a load changes nothing until the next one. The early
// compile, which runs before the scene, guesses the fact from the switch, and its key carries the
// guess.
bool water_whitecaps_tunable() noexcept;

// `renderer.water.whitecaps_fresh` (false), read with the switch into `SceneWater::whitecaps_fresh`:
// the whole cover as white as fresh foam. A number in the record and nothing of a pipeline's, kept so
// the two can be looked at side by side (gfx::water_whitecaps_of says what each means).
bool water_whitecaps_fresh_tunable() noexcept;

// Whether the body carries a record: read with the switch on, open, and drawing a wind's table. The
// cover's law is the open sea's, so a pool or a lake, whose waves are their own short fetch's,
// carries none. **Nor does a body drawn from a live state** (`shape.grid`), open or not: its foam is
// the energy that state loses and never a law of the wind (ADR-0080, decision 6).
bool water_whitecaps_on(const SceneWater& water) noexcept;

// Whether any of the scene's bodies does, whatever its wind is now: a sea loaded calm may be blown
// on later, and its pipeline has to be the one that draws it.
bool water_whitecaps_held(const SceneData& data) noexcept;

// Sets `gfx::k_spec_water_whitecaps` on `spec` where the scene holds a record, and leaves `spec` as
// it was otherwise, so with the switch off every pipeline's word is the one before W133.
void water_whitecaps_specialize(gfx::Specialization& spec, bool held) noexcept;

// The same for the class fold's pipeline of `resolve_class`: set on the classes whose pixels may
// run the water module (`gfx::k_resolve_class_water_mask`).
void water_whitecaps_specialize_class(gfx::Specialization& spec, bool held,
                                      u32 resolve_class) noexcept;

}  // namespace engine::renderer
