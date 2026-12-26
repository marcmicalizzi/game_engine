#include <core/hash/hash.h>
#include <core/json/json.h>
#include <core/profiling/startup_trace.h>
#include <core/schema/json_reflect.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/terrain_materials.h>

#include <cmath>

namespace engine::renderer {
namespace {

// The layer `root` names, by its place in the palette, or the palette's size for none. The first of
// two with one name, as the masks' reader finds a name.
u32 root_layer_index(const scene::TerrainMaterials& m) noexcept {
  const u32 count = static_cast<u32>(m.layers.size());
  if (m.root.empty()) return count;
  for (u32 i = 0; i < count; ++i)
    if (m.layers[i].name == m.root) return i;
  return count;
}

// W438: why `root` cannot be drawn, empty when it can. A snow layer's colour is its grain's, worked
// out by the shader at the point, and its entry carries no mean of it: baked from the entry it
// would be its image's or white.
std::string root_refusal(const scene::TerrainMaterials& m) {
  if (m.root.empty()) return std::string();
  const u32 at = root_layer_index(m);
  std::string why = "root names \"" + m.root + "\", ";
  if (at < m.layers.size()) {
    if (m.layers[at].response != scene::TerrainResponse::Snow) return std::string();
    why += "a Snow layer, whose colour is its grain's and not a mean the root can be baked from";
  } else {
    why += "which the palette does not have";
  }
  std::string names;
  for (const auto& l : m.layers) {
    if (l.name.empty() || l.response == scene::TerrainResponse::Snow) continue;
    if (!names.empty()) names += ", ";
    names += "\"" + l.name + "\"";
  }
  return why + (names.empty() ? "; no layer of it has a name it could be"
                              : "; it could be one of " + names);
}

}  // namespace

bool validate_terrain_materials(const scene::TerrainMaterials& m, std::string* error, bool masked) {
  const auto fail = [&](const std::string& reason) {
    if (error != nullptr) *error = "terrain.materials: " + reason;
    return false;
  };
  if (m.layers.empty()) return fail("layers must not be empty");
  if (masked) {
    // With masks the layers are a palette and the budget is per tile (renderer.md, "Ground
    // materials by place"): a texel carries four weights.
    if (m.layers.size() > 254) return fail("a palette holds at most 254 layers");
    if (m.layer_budget < 1 || m.layer_budget > 4)
      return fail(
          "layer_budget is the per-tile budget with masks and must be 1 to 4 (a mask texel "
          "carries four weights); set it");
  } else if (m.layer_budget == 0 || m.layers.size() > m.layer_budget) {
    return fail("layers exceed layer_budget");
  }
  if (!(m.detail_near_m >= 0 && std::isfinite(m.detail_near_m) &&
        m.detail_far_m > m.detail_near_m && std::isfinite(m.detail_far_m)))
    return fail("detail distances must be finite, nonnegative and increasing");
  for (const auto& l : m.layers) {
    const f32 pitch_mm = std::round(l.tile_m * 1000.0f);
    if (!(l.tile_m >= 0.001f && std::isfinite(pitch_mm) &&
          static_cast<f64>(pitch_mm) < 9223372036854775808.0))
      return fail(l.name + ": tile_m must form a positive signed-64-bit millimetre pitch");
    if (l.projection != scene::TerrainProjection::Map &&
        l.projection != scene::TerrainProjection::Triplanar)
      return fail(l.name + ": unknown projection");
    if (!(l.weight >= 0 && l.weight <= 1 && l.roughness_factor >= 0 && l.roughness_factor <= 1 &&
          l.normal_scale >= 0 && l.normal_scale <= 4))
      return fail(l.name + ": weight/roughness_factor must be in [0,1], normal_scale in [0,4]");
    const Vec3 tint = l.tint.value_or(Vec3{1, 1, 1});
    for (const f32 c : {tint.x, tint.y, tint.z})
      if (!(c >= 0 && c <= 1)) return fail(l.name + ": tint must be finite in [0,1]");
    if (!(l.porosity >= 0 && l.porosity <= 1)) return fail(l.name + ": porosity must be in [0,1]");
    if (l.sampling != scene::TerrainSampling::Tiled &&
        l.sampling != scene::TerrainSampling::Stochastic)
      return fail(l.name + ": unknown sampling");
    if (l.sampling == scene::TerrainSampling::Stochastic &&
        l.projection != scene::TerrainProjection::Triplanar)
      return fail(l.name + ": stochastic sampling is for a triplanar layer (a Map is a painting)");
    if (!(l.rotation_deg >= 0 && l.rotation_deg <= 180))
      return fail(l.name + ": rotation_deg must be in [0,180]");
    if (l.rotation_deg > 0 && l.sampling != scene::TerrainSampling::Stochastic)
      return fail(l.name + ": rotation_deg turns a stochastic layer's tiles; this layer is tiled");
    // A far colour replaces the mean a tiled layer's detail fades to (G141): a painted (Map) layer
    // never fades, and a stochastic one blends about its own mean, so neither may name one.
    if (l.far_color.has_value()) {
      const Vec3 c = *l.far_color;
      if (!(c.x >= 0 && c.x <= 1 && c.y >= 0 && c.y <= 1 && c.z >= 0 && c.z <= 1))
        return fail(l.name + ": far_color must be linear RGB in [0,1]");
      if (l.projection == scene::TerrainProjection::Map ||
          l.sampling == scene::TerrainSampling::Stochastic)
        return fail(l.name + ": far_color is a tiled triplanar layer's; this layer does not fade");
    }
    for (const auto* path : {&l.base_color, &l.normal, &l.roughness, &l.mask, &l.height}) {
      if (!path->empty() && !io::exists(*path)) return fail(l.name + ": missing image " + *path);
    }
    // The response (R99; renderer.md, "Sand and snow"): its block only beside its own response,
    // and each number inside the range the grounding page gives it.
    if (l.response != scene::TerrainResponse::Default &&
        l.response != scene::TerrainResponse::Sand && l.response != scene::TerrainResponse::Snow)
      return fail(l.name + ": unknown response");
    if (l.sand.has_value() && l.response != scene::TerrainResponse::Sand)
      return fail(l.name + ": a sand block needs \"response\": \"Sand\"");
    if (l.snow.has_value() && l.response != scene::TerrainResponse::Snow)
      return fail(l.name + ": a snow block needs \"response\": \"Snow\"");
    if (l.response == scene::TerrainResponse::Sand) {
      const scene::TerrainSand s = l.sand.value_or(scene::TerrainSand{});
      if (s.kind != scene::TerrainSandKind::Wind && s.kind != scene::TerrainSandKind::Beach)
        return fail(l.name + ": unknown sand kind");
      if (!(s.wet_darkening >= 0 && s.wet_darkening <= 1 && s.glints >= 0 && s.glints <= 1))
        return fail(l.name + ": sand wet_darkening and glints must be in [0,1]");
    }
    if (l.response == scene::TerrainResponse::Snow) {
      const scene::TerrainSnow s = l.snow.value_or(scene::TerrainSnow{});
      if (!(s.grain_mm >= 0.03f && s.grain_mm <= 5.0f))
        return fail(l.name + ": snow grain_mm must be in [0.03,5]");
      if (!(s.lobe >= 1 && s.lobe <= 4)) return fail(l.name + ": snow lobe must be in [1,4]");
      if (!(s.glints >= 0 && s.glints <= 1 && s.thickness >= 0 && s.thickness <= 2))
        return fail(l.name + ": snow glints must be in [0,1] and thickness in [0,2]");
    }
  }
  const std::string root = root_refusal(m);
  return root.empty() || fail(root);
}

bool validate_terrain_formation(const scene::TerrainMaterials& m,
                                const std::optional<scene::Formation>& formation,
                                std::string* error) {
  // W85 (renderer.md, "Formation bands"): the field in its ranges, and a layer that asks to be
  // banded only where the scene has one to band it by.
  if (formation.has_value()) {
    gfx::FormationParams unused;
    return gfx::pack_formation(*formation, unused, error);
  }
  for (const auto& l : m.layers)
    if (l.formation) {
      if (error != nullptr)
        *error =
            "terrain.materials: " + l.name +
            ": \"formation\": true needs the scene's \"formation\"; give one, or drop the flag";
      return false;
    }
  return true;
}

bool terrain_materials_wind_sand(const scene::TerrainMaterials& m) {
  for (const auto& l : m.layers)
    if (l.response == scene::TerrainResponse::Sand &&
        l.sand.value_or(scene::TerrainSand{}).kind == scene::TerrainSandKind::Wind)
      return true;
  return false;
}

gfx::TerrainLayerFields terrain_layer_response(const scene::TerrainMaterialLayer& layer) {
  gfx::TerrainLayerFields f;
  if (layer.response == scene::TerrainResponse::Sand) {
    const scene::TerrainSand s = layer.sand.value_or(scene::TerrainSand{});
    f.response = s.kind == scene::TerrainSandKind::Beach ? gfx::TerrainResponse::BeachSand
                                                         : gfx::TerrainResponse::WindSand;
    f.glints = s.glints;
    f.wet_darkening = s.wet_darkening;
  } else if (layer.response == scene::TerrainResponse::Snow) {
    const scene::TerrainSnow s = layer.snow.value_or(scene::TerrainSnow{});
    f.response = gfx::TerrainResponse::Snow;
    f.glints = s.glints;
    f.grain_mm = s.grain_mm;
    f.lobe = s.lobe;
    f.thickness = s.thickness;
  }
  return f;
}

bool append_terrain_materials(const TerrainDesc& terrain, assets::MeshData& mesh,
                              std::string* error) {
  if (!terrain.materials.has_value()) return true;
  if (!validate_terrain_materials(*terrain.materials, error, terrain.masks.has_value()))
    return false;
  // Embed sources so cached terrain containers retain their exact image bytes. Roughness R
  // becomes glTF G with B=0; normals keep the existing OpenGL convention and BC5 build path.
  const auto add_image = [&](const std::string& path, bool roughness, i32& index, Vec3* mean,
                             const std::string& height = std::string(),
                             f32* height_mean = nullptr) {
    index = -1;
    if (path.empty() && height.empty()) return true;
    image::Image decoded;
    if (!path.empty() && image::read_image(path, decoded, 4, error) != io::Status::Ok) return false;
    if (path.empty()) {
      roughness = false;
      mean = nullptr;
    }
    if (mean != nullptr) {
      f64 sums[3]{};
      for (u32 p = 0; p < decoded.pixels.size(); p += 4) {
        for (u32 c = 0; c < 3; ++c) {
          const f64 v = decoded.pixels[p + (roughness ? 0 : c)] / 255.0;
          sums[c] +=
              roughness ? v : (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
        }
      }
      const f64 count = static_cast<f64>(decoded.width) * decoded.height;
      *mean = Vec3{static_cast<f32>(sums[0] / count), static_cast<f32>(sums[1] / count),
                   static_cast<f32>(sums[2] / count)};
    }
    if (roughness) {
      for (u32 p = 0; p < decoded.pixels.size(); p += 4) {
        decoded.pixels[p + 1] = decoded.pixels[p];
        decoded.pixels[p + 2] = 0;
        decoded.pixels[p + 3] = 255;
      }
    }
    if (!height.empty()) {
      // The palette's height detail rides in the map's B, which a terrain layer never reads as
      // metallic (renderer.md, "Ground materials by place"); without a roughness map G is 1.
      image::Image h;
      if (image::read_image(height, h, 4, error) != io::Status::Ok) return false;
      if (roughness && (h.width != decoded.width || h.height != decoded.height)) {
        if (error != nullptr)
          *error = "terrain.materials: " + height + " must be the size of its layer's roughness";
        return false;
      }
      if (!roughness) {
        decoded = h;
        for (u32 p = 0; p < decoded.pixels.size(); p += 4) {
          decoded.pixels[p] = 255;
          decoded.pixels[p + 1] = 255;
        }
      }
      f64 sum = 0;
      for (u32 p = 0; p < decoded.pixels.size(); p += 4) {
        decoded.pixels[p + 2] = h.pixels[p];
        decoded.pixels[p + 3] = 255;
        sum += h.pixels[p] / 255.0;
      }
      if (height_mean != nullptr)
        *height_mean = static_cast<f32>(sum / (static_cast<f64>(h.width) * h.height));
    }
    assets::ImageRef ref;
    ref.name = height.empty() ? path : path + "+" + height;
    ref.mime_type = "image/png";
    if (!image::encode_png(decoded.width, decoded.height, 4,
                           std::span<const u8>(decoded.pixels.data(), decoded.pixels.size()),
                           ref.bytes)) {
      if (error != nullptr) *error = "terrain.materials: cannot encode " + path;
      return false;
    }
    index = static_cast<i32>(mesh.images.size());
    mesh.images.push_back(std::move(ref));
    return true;
  };
  for (const auto& layer : terrain.materials->layers) {
    assets::Material m;
    m.name = layer.name;
    const Vec3 tint = layer.tint.value_or(Vec3{1, 1, 1});
    m.base_color = Vec4{tint, 1.0f};
    m.metallic = 0;
    m.roughness = layer.roughness_factor;
    m.normal_scale = layer.normal_scale;
    Vec3 colour_mean{1, 1, 1};
    Vec3 roughness_mean{1, 1, 1};
    f32 height_mean = 0.5f;
    if (!add_image(layer.base_color, false, m.base_color_image, &colour_mean) ||
        !add_image(layer.normal, false, m.normal_image, nullptr) ||
        !add_image(layer.roughness, true, m.metallic_roughness_image, &roughness_mean, layer.height,
                   &height_mean) ||
        !add_image(layer.mask, false, m.occlusion_image, nullptr))
      return false;
    // Cold container transport for the two means. GPU upload moves them into uv_transform and
    // clears emissive/metallic before shading; no cluster directly names a layer entry.
    m.emissive = Vec3{colour_mean.x * tint.x, colour_mean.y * tint.y, colour_mean.z * tint.z};
    // A layer's far colour (G141; renderer.md, "A layer's far colour") is what its detail fades to
    // in place of the image's mean; absent, the mean, so every scene before it draws the same.
    if (layer.far_color.has_value()) m.emissive = *layer.far_color;
    m.metallic = roughness_mean.x * layer.roughness_factor;
    // A stochastic layer's height mean (R96), which its variance-preserving blend is taken about,
    // in the alpha cutoff a terrain layer never reads; a tiled layer's material is as it was.
    if (layer.sampling == scene::TerrainSampling::Stochastic) m.alpha_cutoff = height_mean;
    for (u32 slot = 0; slot < geometry::k_material_slots; ++slot) {
      if (slot == geometry::k_slot_occlusion || layer.projection == scene::TerrainProjection::Map) {
        m.sampling[slot].sampler.wrap_s = geometry::TextureWrap::clamp_to_edge;
        m.sampling[slot].sampler.wrap_t = geometry::TextureWrap::clamp_to_edge;
      }
    }
    mesh.materials.push_back(std::move(m));
  }
  // The terrain's record (`gfx::TerrainRecord`), one entry after the layers that no cluster names:
  // upload writes the layers' range, the detail distances, the map frame and the mask level into
  // it.
  assets::Material record;
  record.name = "terrain record";
  mesh.materials.push_back(std::move(record));
  return true;
}

bool terrain_root_surface(const TerrainDesc& terrain, const assets::MeshData& mesh,
                          TerrainSurface& out) {
  if (!terrain.materials.has_value()) return false;
  const u32 layers = static_cast<u32>(terrain.materials->layers.size());
  const u32 at = root_layer_index(*terrain.materials);
  // The layers' entries follow the root's own in the terrain mesh.
  if (at >= layers || mesh.materials.size() < layers + 1u) return false;
  const assets::Material& entry = mesh.materials[1u + at];
  out = TerrainSurface{};
  out.albedo = entry.emissive;
  out.roughness = entry.metallic;  // the transport of the two means (append_terrain_materials)
  return true;
}

u64 terrain_materials_hash(const scene::TerrainMaterials& materials) {
  scene::TerrainMaterials identity = materials;
  bool stochastic = false;
  for (auto& layer : identity.layers) {
    for (auto* path :
         {&layer.base_color, &layer.normal, &layer.roughness, &layer.mask, &layer.height})
      path->clear();
    stochastic = stochastic || layer.sampling == scene::TerrainSampling::Stochastic;
  }
  // The sampling fields (R96) are shading, read at upload, except that a stochastic layer's
  // container carries its height mean: they leave the identity text, so every scene before them
  // keeps its key, and a scene with a stochastic layer is keyed apart below.
  JsonValue json = schema::to_json(identity);
  if (JsonValue* layers = json.find("layers"); layers != nullptr && layers->is_array())
    for (JsonValue& layer : layers->as_array())
      if (layer.is_object()) {
        layer.as_object().erase(std::string("sampling"));
        layer.as_object().erase(std::string("rotation_deg"));
        // The response (R99) is shading read at upload, like the sampling: no container carries
        // it, so no scene's key moves when a layer gains one.
        layer.as_object().erase(std::string("response"));
        layer.as_object().erase(std::string("sand"));
        layer.as_object().erase(std::string("snow"));
        // The formation band (W85) is shading read at upload too.
        layer.as_object().erase(std::string("formation"));
        // A far colour (G141) rides the container's mean, so it keys a layer that names one; an
        // absent one leaves the text, so every scene before the field keeps its key.
        if (const JsonValue* far = layer.find("far_color"); far != nullptr && far->is_null())
          layer.as_object().erase(std::string("far_color"));
      }
  // A named root (W438) is baked into the maps, so it keys the terrain that names one; an empty one
  // leaves the text, so every scene before the field keeps its key.
  if (materials.root.empty() && json.is_object()) json.as_object().erase(std::string("root"));
  const std::string text = write_json(json);
  // 2: the terrain record entry after the layers (2026-10-24), so a container built before it,
  // which has none, is never read for a scene that needs one.
  u64 h = hash_combine(hash_bytes(text.data(), text.size()), 2u);
  if (stochastic) {
    h = hash_combine(h, 0x53544F4348415354ull);  // "STOCHAST"
    for (const auto& layer : materials.layers)
      h = hash_combine(h, layer.sampling == scene::TerrainSampling::Stochastic ? 1u : 0u);
  }
  for (const auto& layer : materials.layers) {
    for (const auto* path :
         {&layer.base_color, &layer.normal, &layer.roughness, &layer.mask, &layer.height}) {
      std::string bytes;
      h = hash_combine(h, !path->empty() && io::read_file(*path, bytes) == io::Status::Ok
                              ? hash_bytes(bytes.data(), bytes.size())
                              : 0u);
    }
  }
  return h;
}
}  // namespace engine::renderer

namespace engine::renderer {
bool check_terrain_mask_resident(const TerrainDesc& terrain, const scene_gen::GroundMasks& masks,
                                 u64& bytes, Vector<u8>* has, std::string* error) {
  bytes = 0;
  const auto fail = [&](const std::string& why) {
    if (error != nullptr) *error = why;
    return false;
  };
  if (!masks.valid()) return true;
  scene_gen::GroundMaskInfo info;
  if (!masks.ops->info(masks.state, info) || info.cells == 0)
    return fail("terrain.masks: the ground provider's mask level has no description");
  // Count the manifest's presence, never payloads, before holding the resident level (W76).
  if (masks.ops->present == nullptr)
    return fail("terrain.masks: the ground provider has no mask presence query");
  const u64 tiles_x = static_cast<u64>(info.tile_max_x - info.tile_min_x + 1);
  const u64 tiles_z = static_cast<u64>(info.tile_max_z - info.tile_min_z + 1);
  const u64 pages = scene_gen::mask_range_tiles(info);
  if (has != nullptr) has->assign(static_cast<u32>(pages), u8{0});
  u64 present = 0;
  for (u64 z = 0; z < tiles_z; ++z)
    for (u64 x = 0; x < tiles_x; ++x)
      if (masks.ops->present(masks.state, info.tile_min_x + static_cast<i32>(x),
                             info.tile_min_z + static_cast<i32>(z))) {
        if (has != nullptr) (*has)[static_cast<u32>(z * tiles_x + x)] = 1;
        ++present;
      }
  bytes = scene_gen::mask_resident_bytes(pages, present, info.cells);
  // The host's figure, from the scene (T127): a terrain whose description carries no block (a
  // provider that answers masks of its own) is held to the block's default.
  const u32 budget =
      terrain.masks.has_value() ? terrain.masks->resident_mib : scene::TerrainMasks{}.resident_mib;
  const std::string refusal = scene_gen::mask_resident_refusal(bytes, present, pages, budget);
  return refusal.empty() || fail(refusal);
}

bool check_terrain_masks(const TerrainDesc& terrain, const scene_gen::GroundProvider& provider,
                         std::string* error) {
  if (!terrain.masks.has_value()) return true;
  ENGINE_STARTUP_STAGE("mask level");  // the load's cook, before the placements (T122)
  scene_gen::GroundMasks masks;
  std::string why;
  if (!provider.masks(masks, &why)) {
    if (error != nullptr) *error = "terrain.masks: " + why;
    return false;
  }
  u64 bytes = 0;
  return check_terrain_mask_resident(terrain, masks, bytes, nullptr, error);
}

bool prepare_terrain_masks(const TerrainDesc& terrain, TerrainMaskUpload& out, std::string* error) {
  ENGINE_STARTUP_STAGE("terrain masks");
  out = TerrainMaskUpload{};
  const auto fail = [&](const std::string& why) {
    if (error != nullptr) *error = "terrain.masks: " + why;
    return false;
  };
  const TerrainSampler sampler(terrain);
  if (!sampler.ok()) return fail(sampler.error());
  scene_gen::GroundMasks masks;
  std::string why;
  if (!sampler.provider().masks(masks, &why)) return fail(why);
  if (!masks.valid()) return true;
  scene_gen::GroundMaskInfo info;
  if (!masks.ops->info(masks.state, info) || info.cells == 0)
    return fail("the ground provider's mask level has no description");
  const u64 tiles_x = static_cast<u64>(info.tile_max_x - info.tile_min_x + 1);
  const u64 tiles_z = static_cast<u64>(info.tile_max_z - info.tile_min_z + 1);
  const u32 words = scene_gen::mask_tile_words(info.cells);
  const u64 pages = tiles_x * tiles_z;
  // Presence counted and the budget held before a payload is read, by the load's own check.
  u64 bytes = 0;
  Vector<u8> has;
  if (!check_terrain_mask_resident(terrain, masks, bytes, &has, error)) return false;
  out.words.assign(static_cast<u32>(bytes / sizeof(u32)), 0u);
  u32 slot = 0;
  for (u64 p = 0; p < pages; ++p) {
    if (has[static_cast<u32>(p)] == 0) {
      out.words[static_cast<u32>(p)] = gfx::k_terrain_no_mask_tile;
      continue;
    }
    const i32 tx = info.tile_min_x + static_cast<i32>(p % tiles_x);
    const i32 tz = info.tile_min_z + static_cast<i32>(p / tiles_x);
    std::span<u32> dst(out.words.data() + pages + static_cast<u64>(slot) * words, words);
    if (!masks.ops->tile(masks.state, tx, tz, dst))
      return fail("the mask tile (" + std::to_string(tx) + ", " + std::to_string(tz) +
                  ") did not read");
    out.words[static_cast<u32>(p)] = slot++;
  }
  out.tiles = slot;
  out.record.flags = gfx::k_terrain_masked;
  out.record.mask_tile_x0 = info.tile_min_x;
  out.record.mask_tile_z0 = info.tile_min_z;
  out.record.mask_tiles_x = static_cast<u32>(tiles_x);
  out.record.mask_tiles_z = static_cast<u32>(tiles_z);
  out.record.mask_spacing_mm = static_cast<u32>(info.spacing_mm);
  out.record.mask_cells = info.cells;
  out.record.mask_words = words;
  out.record.mask_mips = scene_gen::mask_mips(info.cells);
  out.record.wetness = info.wetness;
  out.record.height_blend = info.height_blend;
  return true;
}

bool terrain_mask_cover(const TerrainDesc& terrain, const scene_gen::GroundProvider& provider,
                        Vector<f32>& cover, std::string* error) {
  cover.clear();
  if (!terrain.masks.has_value()) return true;
  scene_gen::GroundMasks masks;
  std::string why;
  if (!provider.masks(masks, &why)) {
    if (error != nullptr) *error = "terrain.masks: " + why;
    return false;
  }
  if (!masks.valid() || masks.ops->present == nullptr || masks.ops->tile == nullptr) return true;
  scene_gen::GroundMaskInfo info;
  if (!masks.ops->info(masks.state, info) || info.cells == 0 || info.palette == 0) return true;
  const u64 tiles_x = static_cast<u64>(info.tile_max_x - info.tile_min_x + 1);
  const u64 range = scene_gen::mask_range_tiles(info);
  if (range == 0) return true;
  const auto tile_at = [&](u64 p, i32& tx, i32& tz) {
    tx = info.tile_min_x + static_cast<i32>(p % tiles_x);
    tz = info.tile_min_z + static_cast<i32>(p / tiles_x);
  };
  u64 present = 0;
  for (u64 p = 0; p < range; ++p) {
    i32 tx, tz;
    tile_at(p, tx, tz);
    present += masks.ops->present(masks.state, tx, tz) ? 1u : 0u;
  }
  const u32 palette = info.palette;
  // Sums over the read tiles' points, a layer's share and last the root's; an edge point is half
  // its tile's and a corner a quarter, since its neighbour holds it too.
  Vector<f64> sums(palette + 1u, 0.0);
  f64 points = 0.0;
  u64 read = 0;
  if (present > 0) {
    const u64 stride = (present + k_mask_cover_tiles - 1u) / k_mask_cover_tiles;
    Vector<u32> words(scene_gen::mask_tile_words(info.cells), 0u);
    const u32 side = info.cells + 1u;
    u64 seen = 0;
    for (u64 p = 0; p < range; ++p) {
      i32 tx, tz;
      tile_at(p, tx, tz);
      if (!masks.ops->present(masks.state, tx, tz) || seen++ % stride != 0) continue;
      if (!masks.ops->tile(masks.state, tx, tz, std::span<u32>(words.data(), words.size())))
        continue;
      ++read;
      const u32 table = words[0];
      for (u32 z = 0; z < side; ++z) {
        const f64 wz = z == 0 || z + 1 == side ? 0.5 : 1.0;
        for (u32 x = 0; x < side; ++x) {
          const f64 wq = wz * (x == 0 || x + 1 == side ? 0.5 : 1.0);
          const u32 w = words[1u + z * side + x];
          f64 weight[scene_gen::k_mask_channels];
          u32 index[scene_gen::k_mask_channels];
          f64 total = 0.0;
          for (u32 c = 0; c < scene_gen::k_mask_channels; ++c) {
            index[c] = (table >> (8u * c)) & 0xFFu;
            weight[c] = index[c] == scene_gen::k_mask_no_layer || index[c] >= palette
                            ? 0.0
                            : static_cast<f64>((w >> (8u * c)) & 0xFFu) / 255.0;
            total += weight[c];
          }
          const f64 covered = total < 1.0 ? total : 1.0;
          for (u32 c = 0; c < scene_gen::k_mask_channels; ++c)
            if (weight[c] > 0.0) sums[index[c]] += wq * covered * weight[c] / total;
          sums[palette] += wq * (1.0 - covered);
          points += wq;
        }
      }
    }
  }
  // The present tiles' mean stands for every present tile; an absent one is the root's.
  const f64 present_share = static_cast<f64>(present) / static_cast<f64>(range);
  cover.assign(palette + 1u, 0.0f);
  if (read > 0 && points > 0.0) {
    for (u32 i = 0; i <= palette; ++i)
      cover[i] = static_cast<f32>(sums[i] / points * present_share);
  }
  cover[palette] += static_cast<f32>(read > 0 ? 1.0 - present_share : 1.0);
  return true;
}

Vec3 terrain_ground_albedo(const TerrainDesc& terrain, const assets::MeshData* source) {
  TerrainSurface named;
  const bool has_named = source != nullptr && terrain_root_surface(terrain, *source, named);
  const Vec3 root = terrain_surface_mean_albedo(terrain, has_named ? &named : nullptr);
  if (!terrain.materials.has_value() || source == nullptr) return root;
  const auto& layers = terrain.materials->layers;
  const u32 n = static_cast<u32>(layers.size());
  // The layers' entries follow the root's in the terrain mesh (`append_terrain_materials`).
  if (n == 0 || source->materials.size() < n + 1u) return root;
  const auto mean = [&](u32 i) { return source->materials[1u + i].emissive; };
  if (terrain.masks.has_value()) {
    if (terrain.mask_cover.size() == n + 1u) {
      Vec3 sum = root * terrain.mask_cover[n];
      for (u32 i = 0; i < n; ++i)
        sum = sum + mean(i) * terrain.mask_cover[i];
      return sum;
    }
    Vec3 sum{0.0f, 0.0f, 0.0f};
    for (u32 i = 0; i < n; ++i)
      sum = sum + mean(i);
    return sum * (1.0f / static_cast<f32>(n));
  }
  // W68's layers over the root in array order, each by its weight times its coverage map's mean
  // (linear, read from R, as `terrain_hit_material` reads it).
  Vec3 albedo = root;
  for (u32 i = 0; i < n; ++i) {
    f32 coverage = layers[i].weight;
    const i32 map = source->materials[1u + i].occlusion_image;
    if (map >= 0 && static_cast<u32>(map) < source->images.size() &&
        !source->images[static_cast<u32>(map)].bytes.empty()) {
      const auto& bytes = source->images[static_cast<u32>(map)].bytes;
      image::Image decoded;
      if (image::decode_image(std::span<const u8>(bytes.data(), bytes.size()), decoded, 4)) {
        f64 sum = 0.0;
        for (u32 p = 0; p < decoded.pixels.size(); p += 4)
          sum += decoded.pixels[p] / 255.0;
        const f64 count = static_cast<f64>(decoded.width) * decoded.height;
        coverage *= count > 0.0 ? static_cast<f32>(sum / count) : 1.0f;
      }
    }
    coverage = coverage < 0.0f ? 0.0f : (coverage > 1.0f ? 1.0f : coverage);
    albedo = albedo + (mean(i) - albedo) * coverage;
  }
  return albedo;
}
}  // namespace engine::renderer
