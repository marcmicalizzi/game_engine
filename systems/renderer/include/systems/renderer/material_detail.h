#pragma once

// A detail map on a mesh material (R468; docs/subsystems/renderer.md, "A detail map"): a second set
// of maps — a base colour, a normal, a roughness, any of them — tiled over the material's own
// mapping at a scale of its own, faded by the pixel's footprint, its lost slope handed to the
// roughness.
//
// Declared by the scene for any mesh, imported or generated (`Mesh.detail`), by a material's index:
// what a detail is laid on is a word of the scene's, never of what made the mesh. This header is the
// load's half: the declaration, the rule that lays a mesh's entries over its materials, and the
// images' way through the scene's own texture pass. The GPU's half is `GpuScene::upload_detail_maps`
// (gpu_scene_detail.cpp) and domain/gfx/shaders/detail_map.slang.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/pipeline.h>

#include <string>

namespace engine::renderer {

struct SceneDesc;
struct SceneData;
struct SourceMesh;

// One entry of a mesh's `detail`: the schema's `MeshMaterialDetail`, its paths joined to the scene
// file's directory. In order, a later entry over an earlier one for the same material.
struct MaterialDetail {
  i32 material = -1;       // the index in the file's materials; -1 is every one
  std::string base_color;  // an image path, or empty: that map is not in the set
  std::string normal;
  std::string roughness;
  f32 repeats = 8.0f;  // of the detail in one repeat of the base's mapping
  f32 normal_scale = 1.0f;
  f32 colour_strength = 1.0f;
  f32 roughness_strength = 1.0f;
  // Repeats of the detail a pixel: whole up to a 128th of one, gone from a 32nd, where a pattern
  // sixteen of whose features fill a repeat is at its sampling limit.
  f32 fade_start = 0.0078125f;
  f32 fade_end = 0.03125f;
  bool operator==(const MaterialDetail&) const = default;
};
// The most a detail may repeat in one repeat of its base: a bound on a typing error, not a cost. A
// vertex's half-float UV is a two-thousandth of a repeat at best, so the pattern's place on a
// surface is already loose by half a repeat of the detail there.
inline constexpr f32 k_detail_map_most_repeats = 1024.0f;
// Null for an entry the load takes, else what is wrong with it, for a sentence "detail.<that>".
const char* check_material_detail(const MaterialDetail& detail) noexcept;

// **The one rule** (as `apply_mesh_sampling`'s): `asked` laid in order over `materials` materials,
// `entry_of[k]` the index in `asked` of the last entry naming material k, or ~0u. False, with
// `error` and `entry_of` untouched, for an entry naming a material below -1 or past the last.
bool apply_mesh_detail(const Vector<MaterialDetail>& asked, u32 materials, Vector<u32>& entry_of,
                       std::string& error);

// One detail map the scene holds: a description, once however many materials share it, and where the
// texture pass built its images (their `.tex` keys under `ddc`, 0 for a map it has not).
struct SceneDetailMap {
  MaterialDetail asked;  // `material` is -1: which materials take it is `SourceMesh::material_detail`
  u64 base_color_key = 0;
  u64 normal_key = 0;
  u64 roughness_key = 0;
  std::string ddc;
  bool ready = false;  // every map it names is built; a set missing one is not drawn
};

// `renderer.material.detail_map` (false). Read once, when a scene is loaded; everything after
// follows what the scene holds, so a switch turned after a load changes nothing until the next one.
bool detail_map_tunable() noexcept;

// The scene's word over mesh `m`'s materials, after the file's own and before any admission: checks
// the entries against the mesh always, and with the switch on fills `source.material_detail` and
// `data.detail_maps`. With it off, or no entry, nothing is written.
bool assign_detail_maps(const Vector<MaterialDetail>& asked, SourceMesh& source, SceneData& data,
                        std::string& error);
// The images of the detail maps some mesh still names once the scene's policy has decided its
// meshes, as a mesh the texture pass takes: one image a map, `data.detail_maps` in order, base
// colour, normal, roughness. A map whose image has a content class is left out whole and said: a
// class is a mesh's to carry to the door, and a scene's word on a material has no door of its own.
// Empty when there is nothing to build.
void detail_map_carrier(const SceneDesc& desc, const SceneData& data, Vector<SourceMesh>& carrier);
// The keys the pass wrote on the carrier, back into `data.detail_maps`.
void finish_detail_maps(const SceneDesc& desc, const Vector<SourceMesh>& carrier, SceneData& data);

// Sets `gfx::k_spec_scene_detail_map` on `spec` where the scene holds a detail map
// (`GpuScene::has_detail_maps`), and leaves `spec` as it was otherwise: the one rule the resolve's
// pipelines and the reference path tracer's take.
void detail_map_specialize(gfx::Specialization& spec, bool held) noexcept;

}  // namespace engine::renderer
