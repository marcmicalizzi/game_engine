// A detail map's way through the load (material_detail.h; renderer.md, "A detail map"; R468).

#include <core/log/log.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/texture/material_textures.h>
#include <domain/texture/texture_build.h>
#include <foundation/content_class/content_class.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/admission.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <renderer_log.h>
#include <string>
#include <utility>

namespace engine::renderer {

namespace {

tunables::Bool material_detail_map{
    "renderer.material.detail_map", false,
    "Draw the detail maps a scene lays on its mesh materials (Mesh.detail): a second normal, colour "
    "and roughness set at its own scale, faded by the pixel's footprint. Read at the scene's load. "
    "Off, or with none declared: no image is read and every pipeline is the one it was"};

// The three maps of a description in the carrier's order.
constexpr u32 k_maps = 3;
const std::string& map_path(const MaterialDetail& detail, u32 map) noexcept {
  return map == 0 ? detail.base_color : (map == 1 ? detail.normal : detail.roughness);
}

// What each map is built as: the slot of a material it stands beside, so its format and its colour
// space are that slot's, and its edges repeat, since a detail is only ever tiled.
u32 map_options(u32 map) noexcept {
  constexpr u32 k_roles[k_maps] = {texture::k_role_base_color, texture::k_role_normal,
                                   texture::k_role_metallic_roughness};
  texture::TextureBuildOptions options = texture::options_for_roles(k_roles[map]);
  options.edge_x = texture::EdgeMode::repeat;
  options.edge_y = texture::EdgeMode::repeat;
  return texture::pack_texture_options(options);
}

// Which of the scene's detail maps a mesh still names.
Vector<u8> named_maps(const SceneData& data) {
  Vector<u8> named(data.detail_maps.size(), u8{0});
  for (const SourceMesh& source : data.sources)
    for (const u32 map : source.material_detail)
      if (map < named.size()) named[map] = 1;
  return named;
}

}  // namespace

bool detail_map_tunable() noexcept { return material_detail_map.get(); }

const char* check_material_detail(const MaterialDetail& detail) noexcept {
  if (detail.material < -1) return "material must be -1 (every material) or an index";
  if (detail.base_color.empty() && detail.normal.empty() && detail.roughness.empty())
    return "base_color, normal, roughness: at least one names an image";
  if (!(detail.repeats > 0.0f && detail.repeats <= k_detail_map_most_repeats))
    return "repeats must be above 0 and at most 1024 (in one repeat of the material's own maps)";
  if (!(detail.normal_scale >= 0.0f && detail.normal_scale <= 8.0f))
    return "normal_scale must be in [0, 8]";
  if (!(detail.colour_strength >= 0.0f && detail.colour_strength <= 1.0f))
    return "colour_strength must be in [0, 1]";
  if (!(detail.roughness_strength >= 0.0f && detail.roughness_strength <= 1.0f))
    return "roughness_strength must be in [0, 1]";
  if (!(detail.fade_start >= 0.0f && detail.fade_start < detail.fade_end &&
        detail.fade_end <= gfx::k_detail_map_most_footprint))
    return "fade_start and fade_end must be 0 <= start < end <= 1 (repeats of the detail a pixel)";
  return nullptr;
}

bool apply_mesh_detail(const Vector<MaterialDetail>& asked, u32 materials, Vector<u32>& entry_of,
                       std::string& error) {
  for (const MaterialDetail& entry : asked) {
    if (entry.material < -1 || entry.material >= static_cast<i64>(materials)) {
      error = "detail names material " + std::to_string(entry.material) + " of " +
              std::to_string(materials) + " (-1 is every material)";
      return false;
    }
  }
  entry_of.assign(materials, ~0u);
  for (u32 e = 0; e < asked.size(); ++e) {
    for (u32 k = 0; k < materials; ++k) {
      if (asked[e].material >= 0 && static_cast<u32>(asked[e].material) != k) continue;
      entry_of[k] = e;
    }
  }
  return true;
}

bool assign_detail_maps(const Vector<MaterialDetail>& asked, SourceMesh& source, SceneData& data,
                        std::string& error) {
  if (asked.empty()) return true;
  // The file's own materials, as the scene's sampling and projection bound theirs.
  const u32 own = std::min<u32>(source.file_materials, source.data.materials.size());
  Vector<u32> entry_of;
  if (!apply_mesh_detail(asked, own, entry_of, error)) return false;
  if (!detail_map_tunable()) return true;
  source.material_detail.assign(own, ~0u);
  for (u32 k = 0; k < own; ++k) {
    if (entry_of[k] == ~0u) continue;
    MaterialDetail wanted = asked[entry_of[k]];
    wanted.material = -1;
    u32 map = 0;
    while (map < data.detail_maps.size() && !(data.detail_maps[map].asked == wanted))
      ++map;
    if (map == data.detail_maps.size()) {
      SceneDetailMap made;
      made.asked = std::move(wanted);
      data.detail_maps.push_back(std::move(made));
    }
    source.material_detail[k] = map;
  }
  return true;
}

void detail_map_carrier(const SceneDesc& desc, const SceneData& data, Vector<SourceMesh>& carrier) {
  if (data.detail_maps.empty()) return;
  if (!desc.cache || desc.ddc.empty()) {
    ENGINE_LOG_WARN(log_renderer, "detail maps not drawn; the load has no derived data",
                    log::field("detail_maps", data.detail_maps.size()));
    return;
  }
  const Vector<u8> named = named_maps(data);
  SourceMesh mesh;
  mesh.texture_ddc = desc.ddc;
  bool any = false;
  for (u32 d = 0; d < data.detail_maps.size(); ++d) {
    const MaterialDetail& asked = data.detail_maps[d].asked;
    bool wanted = named[d] != 0;
    for (u32 map = 0; map < k_maps && wanted; ++map) {
      const std::string& path = map_path(asked, map);
      if (path.empty()) continue;
      const ReadClass read = read_sidecar_class(path, data.categories);
      if (!read.unreadable && content_class::is_none(read.classes)) continue;
      ENGINE_LOG_WARN(log_renderer, "a detail map's image has a content class; not drawn",
                      log::field("image", path));
      wanted = false;
    }
    for (u32 map = 0; map < k_maps; ++map) {
      assets::ImageRef image;
      geometry::ClusterFileTexture record;
      if (wanted && !map_path(asked, map).empty()) {
        image.uri = map_path(asked, map);
        record.options = map_options(map);
        any = true;
      }
      mesh.data.images.push_back(std::move(image));
      mesh.textures.push_back(record);
    }
  }
  if (any) carrier.push_back(std::move(mesh));
}

void finish_detail_maps(const SceneDesc& desc, const Vector<SourceMesh>& carrier, SceneData& data) {
  if (carrier.empty()) return;
  const Vector<geometry::ClusterFileTexture>& textures = carrier[0].textures;
  for (u32 d = 0; d < data.detail_maps.size() && (d + 1u) * k_maps <= textures.size(); ++d) {
    SceneDetailMap& map = data.detail_maps[d];
    map.base_color_key = textures[d * k_maps].key;
    map.normal_key = textures[d * k_maps + 1u].key;
    map.roughness_key = textures[d * k_maps + 2u].key;
    map.ddc = desc.ddc;
    map.ready = (map.asked.base_color.empty() || map.base_color_key != 0) &&
                (map.asked.normal.empty() || map.normal_key != 0) &&
                (map.asked.roughness.empty() || map.roughness_key != 0);
  }
}

void detail_map_specialize(gfx::Specialization& spec, bool held) noexcept {
  if (held) spec.set(gfx::k_spec_scene_detail_map, 1u);
}

}  // namespace engine::renderer
