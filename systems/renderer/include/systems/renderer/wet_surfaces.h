#pragma once

// **The scene's surfaces wet by the rain, on the renderer's side** (roadmap W408;
// docs/subsystems/materials.md, "A wet surface"): what a scene file says of it, read and checked;
// the kinds' porosities; and the record, the words and the bands laid in the material table
// (domain/gfx/wet_surface.h) for the pipelines given `gfx::k_spec_scene_wet`.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/gfx/wet_surface.h>
#include <systems/renderer/scene.h>

#include <schemas/scene.h>
#include <span>
#include <string>

namespace engine::renderer {

// The open porosity a kind stands for (docs/experiments/wet-surfaces-grounding.md, "What the code
// takes", has each one's source). `Stated` has none of its own: 0, and the reader never asks it.
f32 wet_kind_porosity(scene::WetKind kind) noexcept;

// A mesh's `wetting` as the file gives it into `out`. False, with a sentence that opens with
// `where`, for a material below -1, a porosity out of [0, 1], `Stated` with none, or a kind with one.
bool read_mesh_wetting(std::span<const scene::MeshMaterialWetting> entries,
                       const std::string& where, Vector<SceneMeshInfo::MaterialWetting>& out,
                       std::string& error);

// The sky's `surface_wetness` into `out`, and every body's `wall_wet_m` checked (the body itself
// carries it to the load). False with a sentence naming the field.
bool read_wet_surfaces(const scene::Scene& file, const std::string& path, SceneDesc& out,
                       std::string& error);

// **The one rule of the entries**, `apply_mesh_sampling`'s: `asked` in order over `porosity`, one
// number a material of the file's own, below 0 where nothing is said; -1 names every material and a
// later entry wins. False, with `error`, and `porosity` untouched, for an index past the materials.
bool apply_mesh_wetting(std::span<const SceneMeshInfo::MaterialWetting> asked,
                        Vector<f32>& porosity, std::string& error);

// Whether the scene has a wet surface to draw: a wetness, the rain's or a body's band, and a mesh
// with a material that takes it. **One function of the scene's own data**, so the early compile
// asks it of the description and finds the key the load does. False: no pipeline has the constant
// and no entry is laid.
bool wet_surfaces_held(const SceneDesc& desc) noexcept;
bool wet_surfaces_held(const SceneData& data) noexcept;

// `gfx::k_spec_scene_wet` where the scene holds a wet surface, and `spec` as it was otherwise: the
// one rule the resolve, its class folds, the bounce's sampling pass and the reference take.
void scene_wet_specialize(gfx::Specialization& spec, bool held) noexcept;

// **The record's seat**: entry 0 of `table`, before any mesh's rows, where the scene holds a wet
// surface, and nothing otherwise. `marks` is the table's one byte an entry, 0 for a record.
void seat_wet_surfaces(const SceneData& data, Vector<gfx::ResolveMaterial>& table,
                       Vector<u8>& marks);
// Then, once every mesh's rows are laid (`mesh_base[m]` the first of mesh m's), the words and the
// bands behind them and the record written. **A word is a surface's**: a row of water, of a layered
// ground or of foliage keeps none, counted in the log. A row with a word whose roughness the most
// water the scene can bring takes under `surface_reflect_roughness_end()` is marked one that may
// reflect, or a film would never ask its ray. Nothing where the scene holds none.
void fill_wet_surfaces(const SceneData& data, const Vector<u32>& mesh_base,
                       Vector<gfx::ResolveMaterial>& table, Vector<u8>& marks);

}  // namespace engine::renderer
