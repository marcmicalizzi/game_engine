#include "renderer_log.h"

#include <core/base/assert.h>
#include <core/math/world.h>
#include <systems/renderer/surface_reflect.h>
#include <systems/renderer/wet_surfaces.h>

#include <algorithm>
#include <bit>

namespace engine::renderer {

namespace {

// The highest band a file may ask for: past it a number is a unit mistaken, not a wall. The highest
// the grounding page read is 0.32 m.
constexpr f32 k_wall_wet_max_m = 10.0f;

// A mesh of the scene that says how it takes water, and a body that states a band.
bool any_wetting(const Vector<SceneMeshInfo>& infos) noexcept {
  return std::any_of(infos.begin(), infos.end(),
                     [](const SceneMeshInfo& info) { return !info.wetting.empty(); });
}
bool states_band(const SceneMeshInfo& info) noexcept {
  return info.water.has_value() && !info.water->channel &&
         info.water->body.wall_wet_m.value_or(0.0f) > 0.0f;
}
bool any_band(const Vector<SceneMeshInfo>& infos) noexcept {
  return std::any_of(infos.begin(), infos.end(), states_band);
}

// The box of a body's outline in x and z, in the world: a circle's and a polygon's own, and a
// fill's as its depth map's square, whose corner is metres from the body's one instance. False for
// a body with none of them.
bool outline_box(const SceneData& data, u32 mesh, WorldPos& lo, WorldPos& hi) noexcept {
  const SceneWater& water = *data.mesh_info[mesh].water;
  const f64 level = water.body.level_m;
  if (water.body.shape.circle.has_value()) {
    const WorldPos c = water.body.shape.circle->center;
    const f64 r = static_cast<f64>(water.body.shape.circle->radius_m);
    lo = WorldPos{c.x - r, level, c.z - r};
    hi = WorldPos{c.x + r, level, c.z + r};
    return true;
  }
  if (!water.body.shape.polygon.empty()) {
    lo = hi = water.body.shape.polygon[0];
    for (const WorldPos& p : water.body.shape.polygon) {
      lo.x = std::min(lo.x, p.x);
      lo.z = std::min(lo.z, p.z);
      hi.x = std::max(hi.x, p.x);
      hi.z = std::max(hi.z, p.z);
    }
    lo.y = hi.y = level;
    return true;
  }
  if (water.depth.size < 2) return false;
  for (const gfx::InstanceDesc& instance : data.instances) {
    if (instance.mesh != mesh) continue;
    const f64 x = static_cast<f64>(instance.cell.x) * k_world_cell_m +
                  static_cast<f64>(instance.rows[0].w) + static_cast<f64>(water.depth.origin.x);
    const f64 z = static_cast<f64>(instance.cell.z) * k_world_cell_m +
                  static_cast<f64>(instance.rows[2].w) + static_cast<f64>(water.depth.origin.y);
    const f64 span =
        static_cast<f64>(water.depth.size - 1) * static_cast<f64>(water.depth.texel_m);
    lo = WorldPos{x, level, z};
    hi = WorldPos{x + span, level, z + span};
    return true;
  }
  return false;
}

}  // namespace

f32 wet_kind_porosity(scene::WetKind kind) noexcept {
  switch (kind) {
    case scene::WetKind::Stated:
    case scene::WetKind::Sealed:
      return 0.0f;
    case scene::WetKind::Brick:
      return 0.326f;
    case scene::WetKind::Sandstone:
      return 0.29f;
    case scene::WetKind::Limestone:
      return 0.352f;
    case scene::WetKind::Travertine:
      return 0.0391f;
    case scene::WetKind::Granite:
      return 0.017f;
    case scene::WetKind::Softwood:
      return 0.714f;
    case scene::WetKind::Hardwood:
      return 0.547f;
    case scene::WetKind::Cotton:
      return 0.63f;
  }
  return 0.0f;
}

bool read_mesh_wetting(std::span<const scene::MeshMaterialWetting> entries,
                       const std::string& where, Vector<SceneMeshInfo::MaterialWetting>& out,
                       std::string& error) {
  for (const scene::MeshMaterialWetting& entry : entries) {
    if (entry.material < -1) {
      error = where + ": wetting.material must be -1 (every material) or an index";
      return false;
    }
    const bool stated = entry.kind == scene::WetKind::Stated;
    if (stated != entry.porosity.has_value()) {
      error = where + (stated ? ": wetting needs a porosity or a kind"
                              : ": wetting.porosity is given beside a kind, which has its own");
      return false;
    }
    const f32 porosity = stated ? *entry.porosity : wet_kind_porosity(entry.kind);
    if (!(porosity >= 0.0f && porosity <= 1.0f)) {  // a NaN too
      error = where + ": wetting.porosity must be within [0, 1]";
      return false;
    }
    out.push_back({entry.material, porosity});
  }
  return true;
}

bool read_wet_surfaces(const scene::Scene& file, const std::string& path, SceneDesc& out,
                       std::string& error) {
  if (file.sky.has_value()) {
    if (!(file.sky->surface_wetness >= 0.0f && file.sky->surface_wetness <= 1.0f)) {
      error = path + ": sky.surface_wetness must be within [0, 1]";
      return false;
    }
    out.surface_wetness = file.sky->surface_wetness;
  }
  for (const scene::WaterBody& body : file.water) {
    if (!body.wall_wet_m.has_value()) continue;
    const std::string where = path + ": water \"" + body.name + "\": wall_wet_m ";
    if (!(*body.wall_wet_m > 0.0f && *body.wall_wet_m <= k_wall_wet_max_m)) {
      error = where + "must be more than 0 and at most 10 metres";
      return false;
    }
    // The band is laid once, at the level the file states.
    if (body.shape.grid.has_value() || body.tide_m > 0.0f) {
      error = where + "is for still water: this body's level moves (its " +
              (body.shape.grid.has_value() ? "live grid" : "tide_m") + ")";
      return false;
    }
  }
  return true;
}

bool apply_mesh_wetting(std::span<const SceneMeshInfo::MaterialWetting> asked,
                        Vector<f32>& porosity, std::string& error) {
  for (const SceneMeshInfo::MaterialWetting& entry : asked) {
    if (entry.material < -1 ||
        (entry.material >= 0 && static_cast<u32>(entry.material) >= porosity.size())) {
      error = "wetting names material " + std::to_string(entry.material) + " of " +
              std::to_string(porosity.size());
      return false;
    }
  }
  for (const SceneMeshInfo::MaterialWetting& entry : asked)
    for (u32 k = 0; k < porosity.size(); ++k)
      if (entry.material < 0 || static_cast<u32>(entry.material) == k) porosity[k] = entry.porosity;
  return true;
}

bool wet_surfaces_held(const SceneDesc& desc) noexcept {
  return any_wetting(desc.mesh_info) && (desc.surface_wetness > 0.0f || any_band(desc.mesh_info));
}

bool wet_surfaces_held(const SceneData& data) noexcept {
  // The procedural heightfield's table is its own three rows and is laid by none of this.
  return !data.heightfield && any_wetting(data.mesh_info) &&
         (data.surface_wetness > 0.0f || any_band(data.mesh_info));
}

void scene_wet_specialize(gfx::Specialization& spec, bool held) noexcept {
  if (held) spec.set(gfx::k_spec_scene_wet, 1u);
}

void seat_wet_surfaces(const SceneData& data, Vector<gfx::ResolveMaterial>& table,
                       Vector<u8>& marks) {
  if (!wet_surfaces_held(data)) return;
  ENGINE_ASSERT(table.empty() && marks.empty(), "the wet record is entry 0");
  table.push_back(std::bit_cast<gfx::ResolveMaterial>(gfx::WetSurfaceRecord{}));
  marks.push_back(u8{0});
}

void fill_wet_surfaces(const SceneData& data, const Vector<u32>& mesh_base,
                       Vector<gfx::ResolveMaterial>& table, Vector<u8>& marks) {
  if (!wet_surfaces_held(data)) return;
  const u32 rows = table.size();
  const bool band = any_band(data.mesh_info);
  const f32 most = band ? 1.0f : data.surface_wetness;
  Vector<f32> words;
  words.resize(rows, 0.0f);
  u32 worded = 0, refused = 0, reflect = 0;
  const u32 meshes =
      std::min({data.mesh_info.size(), data.sources.size(), mesh_base.size()});
  for (u32 m = 0; m < meshes; ++m) {
    if (data.mesh_info[m].wetting.empty()) continue;
    const SourceMesh& source = data.sources[m];
    Vector<f32> porosity;
    porosity.resize(std::min<u32>(source.file_materials, source.data.materials.size()), -1.0f);
    std::string why;  // the load refused what this could (scene.cpp); a mesh not read has no rows
    if (!apply_mesh_wetting(data.mesh_info[m].wetting, porosity, why)) continue;
    for (u32 k = 0; k < porosity.size(); ++k) {
      const u32 row = mesh_base[m] + k;
      if (porosity[k] < 0.0f || row >= rows) continue;
      gfx::ResolveMaterial& material = table[row];
      if (marks[row] == 0 || !gfx::material_surface_class(material.flags)) {
        ++refused;
        continue;
      }
      words[row] = gfx::wet_surface_word(porosity[k]);
      ++worded;
      if (gfx::material_reflects(material)) continue;
      // The least its dry roughness can be: the factor, or, under a map, the bound the upload just
      // found it not to be under (`gfx::set_may_reflect`), else it would carry the bit.
      const f32 end = surface_reflect_roughness_end();  // R456: the mirror's, or the glossy band's
      const f32 least = material.metallic_roughness_texture == gfx::k_no_texture
                            ? material.albedo.w
                            : end;
      if (gfx::wet_surface_roughness(least, most, porosity[k]) < end) {
        material.flags |= gfx::k_material_may_reflect;
        ++reflect;
      }
    }
  }
  gfx::WetSurfaceRecord record;
  record.wetness = data.surface_wetness;
  record.first_word = table.size();
  record.word_count = rows;
  for (u32 first = 0; first < rows; first += gfx::k_wet_surface_words) {
    gfx::WetSurfaceWords entry;
    for (u32 k = 0; k < gfx::k_wet_surface_words && first + k < rows; ++k)
      entry.word[k] = words[first + k];
    table.push_back(std::bit_cast<gfx::ResolveMaterial>(entry));
    marks.push_back(u8{0});
  }
  record.first_band = table.size();
  for (u32 m = 0; band && m < data.mesh_info.size(); ++m) {
    if (!states_band(data.mesh_info[m])) continue;
    WorldPos lo, hi;
    if (!outline_box(data, m, lo, hi)) {
      ENGINE_LOG_WARN(log_renderer, "a wall's wet band not drawn: its water has no outline here",
                      log::field("mesh", m));
      continue;
    }
    const WorldCell corner = to_cell(lo);
    gfx::WetSurfaceBand entry;
    entry.cell = corner.cell;
    entry.level = corner.local.y;
    entry.lo = Vec2{corner.local.x, corner.local.z};
    entry.hi = Vec2{static_cast<f32>(hi.x - static_cast<f64>(corner.cell.x) * k_world_cell_m),
                    static_cast<f32>(hi.z - static_cast<f64>(corner.cell.z) * k_world_cell_m)};
    entry.height = *data.mesh_info[m].water->body.wall_wet_m;
    table.push_back(std::bit_cast<gfx::ResolveMaterial>(entry));
    marks.push_back(u8{0});
    ++record.band_count;
  }
  table[0] = std::bit_cast<gfx::ResolveMaterial>(record);
  ENGINE_LOG_INFO(log_renderer, "wet surfaces", log::field("wetness", record.wetness),
                  log::field("materials", worded), log::field("other_class", refused),
                  log::field("may_reflect", reflect), log::field("bands", record.band_count));
}

}  // namespace engine::renderer
