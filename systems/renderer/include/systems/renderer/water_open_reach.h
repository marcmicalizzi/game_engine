#pragma once

// **An open body kept to where its water can get to, on the renderer's side** (roadmap W325;
// docs/subsystems/water.md, "Where its water can get to"): the flood when a scene is read, the
// mask's buffer when it is uploaded, and the specialization constant the pipelines of a scene that
// holds one carry. The rule is scene_gen/open_reach.h's, the buffer gfx/open_reach.h's, and the
// switch, `water.open_reach` (off), scene_gen's.
//
// **One mask a scene**, on its terrain's exclusion (`TerrainDesc::exclusion.open_reach()`), which
// the placements, the streamed tiles and the collision already hold: the walker's and the live
// water's bodies copy it from there, and the GPU's buffer is made from it.

#include <core/json/json_value.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>

#include <schemas/scene.h>
#include <string>

namespace engine::renderer {

// Floods `ground`, the ground everything of the scene stands on, for the file's open body, sets the
// mask on `out.terrain.exclusion` and says what it did in `out.open_reach` and in the log. Nothing
// with the switch off, with no open body or with no terrain; a body whose reach cannot be found is
// named in a warning and left as it is drawn without the switch.
void hold_scene_open_water(const scene::Scene& file, const scene_gen::Ground& ground,
                           SceneDesc& out);

// The load block's `open_reach` in engine-view's summary: the flood's milliseconds,
// its spacing and nodes, the dry nodes and the rim's, the mask's bytes and the basins, the largest
// by place.
JsonValue open_reach_summary(const OpenReachLoad& load);

// Uploads the scene's mask for the water mesh `mesh` where that is the open body's, and names its
// buffer in the body's optics entry (`gfx::set_open_reach`), `material` being the body's own. True
// with nothing done for any other mesh and for a scene with no mask. False, with the reason, for a
// failed upload and for an entry that is not an open body's optics.
bool upload_water_open_reach(const gfx::Device& device, const SceneData& data, u32 mesh,
                             const gfx::ResolveMaterial& material, gfx::ResolveMaterial& optics,
                             gfx::BufferResource& buffer, std::string* error);

// Sets `gfx::k_spec_water_open_reach` on `spec` where the scene holds a mask, and leaves `spec` as
// it was otherwise. The second is the class fold's: on the classes whose pixels may run the water
// module (`gfx::k_resolve_class_water_mask`).
void water_open_reach_specialize(gfx::Specialization& spec, bool mask) noexcept;
void water_open_reach_specialize_class(gfx::Specialization& spec, bool mask,
                                       u32 resolve_class) noexcept;

}  // namespace engine::renderer
