// Snow on things (snow_cover.h; docs/subsystems/renderer.md, "Snow on things"; roadmap W410).
#include <systems/renderer/snow_cover.h>

#include <core/math/world.h>

#include <algorithm>
#include <cmath>

namespace engine::renderer {

bool scene_snow_on(const TerrainDesc& terrain) noexcept {
  return terrain.enabled && terrain.materials.has_value() && terrain.masks.has_value() &&
         terrain.masks->priors.has_value() && terrain.masks->priors->snow_on_things;
}

void scene_snow_specialize(gfx::Specialization& spec, bool snow) noexcept {
  if (snow) spec.set(gfx::k_spec_scene_snow, 1u);
}

bool read_mesh_snow(const scene::Mesh& mesh, const std::string& where, SceneMeshInfo& out,
                    std::string& error) {
  for (const scene::MeshMaterialSnow& entry : mesh.snow) {
    if (entry.material < -1) {
      error = where + ": snow.material must be -1 (every material) or an index";
      return false;
    }
    if (!(entry.hold >= 0.0f && entry.hold <= 1.0f)) {
      error = where + ": snow.hold must be 0 (never keeps snow) to 1 (what the ground keeps)";
      return false;
    }
    if (entry.slide_deg.has_value() && !(*entry.slide_deg > 0.0f && *entry.slide_deg <= 90.0f)) {
      error = where + ": snow.slide_deg must be over 0 and at most 90 degrees";
      return false;
    }
    out.snow.push_back({entry.material, entry.hold, entry.slide_deg});
  }
  return true;
}

bool apply_mesh_snow(const Vector<SceneMeshInfo::MaterialSnow>& asked, u32 materials,
                     Vector<SceneMeshInfo::MaterialSnow>& out, std::string& error) {
  out.clear();
  out.resize(materials);
  for (const SceneMeshInfo::MaterialSnow& entry : asked) {
    if (entry.material < -1 ||
        (entry.material >= 0 && static_cast<u32>(entry.material) >= materials)) {
      error = "snow names material " + std::to_string(entry.material) + " and the file has " +
              std::to_string(materials);
      return false;
    }
    for (u32 k = 0; k < materials; ++k)
      if (entry.material == -1 || static_cast<u32>(entry.material) == k) out[k] = entry;
  }
  return true;
}

f32 snow_slope_of(f32 degrees) noexcept {
  const f64 clamped = std::clamp(static_cast<f64>(degrees), 0.0, 89.5);
  return static_cast<f32>(std::tan(clamped * 3.14159265358979323846 / 180.0));
}

bool pack_scene_snow(const TerrainDesc& terrain, u32 terrain_base, gfx::SnowCover& out,
                     std::string* error) {
  out = gfx::SnowCover{};
  if (!scene_snow_on(terrain)) {
    if (error != nullptr) *error = "snow on things: the scene's ground does not ask for it";
    return false;
  }
  const scene::TerrainMaskPriors& p = *terrain.masks->priors;
  const u32 layers = terrain.materials->layers.size();
  u32 snow = layers;
  for (u32 i = 0; i < layers && snow == layers; ++i)
    if (!p.snow.empty() && terrain.materials->layers[i].name == p.snow) snow = i;
  if (snow == layers) {
    if (error != nullptr)
      *error = "terrain.masks: priors: snow_on_things needs a palette layer, and \"" + p.snow +
               "\" is none";
    return false;
  }
  out.layer = terrain_base + 1 + snow;
  out.record = terrain_base + layers + 1;
  // The mask level's check holds a snowline under ten million metres and gives it no floor, so a
  // file's -1e30 ("snow everywhere") is brought to one here, where its cell is an i32.
  const f64 line = std::clamp(static_cast<f64>(p.snowline_m), -1.0e7, 1.0e7);
  const f64 cell = std::floor(line / k_world_cell_m);
  out.line_cell = static_cast<i32>(cell);
  out.line_local = static_cast<f32>(line - cell * k_world_cell_m);
  out.blend_m = p.snow_blend_m;
  out.aspect_m = p.snow_aspect_m;
  const f64 px = static_cast<f64>(p.pole_x);
  const f64 pz = static_cast<f64>(p.pole_z);
  const f64 length = std::sqrt(px * px + pz * pz);
  if (length > 0.0) {
    out.pole_x = static_cast<f32>(px / length);
    out.pole_z = static_cast<f32>(pz / length);
  }
  out.sluff_lo = snow_slope_of(p.snow_max_deg - p.slope_blend_deg);
  out.sluff_hi = snow_slope_of(p.snow_max_deg + p.slope_blend_deg);
  return true;
}

gfx::SnowHold snow_hold_of(const SceneMeshInfo::MaterialSnow& stated, const gfx::SnowCover& cover,
                           f32 slope_blend_deg) noexcept {
  gfx::SnowHold out;
  out.hold = stated.hold;
  out.sluff_lo = cover.sluff_lo;
  out.sluff_hi = cover.sluff_hi;
  if (stated.slide_deg.has_value()) {
    out.sluff_lo = snow_slope_of(*stated.slide_deg - slope_blend_deg);
    out.sluff_hi = snow_slope_of(*stated.slide_deg + slope_blend_deg);
  }
  return out;
}

Vector<gfx::SnowHold> lay_snow_holds(const SceneData& data, const Vector<u32>& mesh_material_base,
                                     u32 rows, const gfx::SnowCover& cover) {
  Vector<gfx::SnowHold> holds;
  for (u32 m = 0; m < data.sources.size() && m < data.mesh_info.size(); ++m) {
    if (data.mesh_info[m].snow.empty()) continue;
    const SourceMesh& source = data.sources[m];
    Vector<SceneMeshInfo::MaterialSnow> stated;
    std::string why;  // the load refused what this could (scene.cpp); a withheld mesh is a box
    if (!apply_mesh_snow(data.mesh_info[m].snow,
                         std::min<u32>(source.file_materials, source.data.materials.size()), stated,
                         why))
      continue;
    if (holds.empty()) holds.assign(rows, snow_hold_of({}, cover, 0.0f));
    const f32 blend = data.terrain.masks->priors->slope_blend_deg;
    for (u32 k = 0; k < stated.size() && mesh_material_base[m] + k < rows; ++k)
      holds[mesh_material_base[m] + k] = snow_hold_of(stated[k], cover, blend);
  }
  return holds;
}

}  // namespace engine::renderer
