#pragma once

// Snow on things (roadmap W410; docs/subsystems/renderer.md, "Snow on things"): the scene's side of
// snow_cover.slang. The switch is the ground's own statement (`TerrainMaskPriors.snow_on_things`), so
// there is one place that says where snow lies; a mesh may say how its materials hold it
// (`Mesh.snow`), and nothing else is asked.

#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/snow_cover.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/terrain.h>

#include <schemas/scene.h>
#include <string>

namespace engine::renderer {

// Whether the scene lays its snow on things: a layered ground with masks whose priors ask for it.
// The upload, the pipelines and the early compile's prediction all ask this and nothing else.
bool scene_snow_on(const TerrainDesc& terrain) noexcept;

// `gfx::k_spec_scene_snow` where it does, and `spec` as it was otherwise: the one rule the resolve's
// choice, its class folds, the half and sun passes, the bounce's sampling pass and the reference path
// tracer take.
void scene_snow_specialize(gfx::Specialization& spec, bool snow) noexcept;

// A mesh's `snow` block into `out`: false, with a sentence that begins with `where`, for a material
// under -1, a hold outside 0 to 1, or an angle outside over 0 to 90.
bool read_mesh_snow(const scene::Mesh& mesh, const std::string& where, SceneMeshInfo& out,
                    std::string& error);

// The entries over a mesh's `materials` file materials, in order, a later one over an earlier one for
// the same material, -1 every one: `out` is one statement a material. False, with `error`, for an
// index past them.
bool apply_mesh_snow(const Vector<SceneMeshInfo::MaterialSnow>& asked, u32 materials,
                     Vector<SceneMeshInfo::MaterialSnow>& out, std::string& error);

// Degrees of slope as rise over run, clamped under the vertical at 89.5 as the mask level clamps it
// (tileset's `slope_of_deg`).
f32 snow_slope_of(f32 degrees) noexcept;

// The scene's record from its priors, over a table whose ground begins at `terrain_base` (its root,
// its layers, then its record). False, with a sentence, when the priors' snow names no layer: the
// mask level's own check refuses that scene first where the tile sets are built.
bool pack_scene_snow(const TerrainDesc& terrain, u32 terrain_base, gfx::SnowCover& out,
                     std::string* error);

// One material's statement as the shader reads it: the ground's slopes where it states no angle.
gfx::SnowHold snow_hold_of(const SceneMeshInfo::MaterialSnow& stated, const gfx::SnowCover& cover,
                           f32 slope_blend_deg) noexcept;

// A hold for each of a table's `rows`, a mesh's from its `mesh_material_base`: the ground's own but
// where the mesh states one, and empty where none does. `cover` is packed from `data.terrain`. The
// load refuses an entry past a file's materials, so one met here is a mesh its content policy
// withheld, a proxy box of one material by now: its entries are passed over.
Vector<gfx::SnowHold> lay_snow_holds(const SceneData& data, const Vector<u32>& mesh_material_base,
                                     u32 rows, const gfx::SnowCover& cover);

}  // namespace engine::renderer
