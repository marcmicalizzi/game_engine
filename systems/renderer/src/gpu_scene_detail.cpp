// The detail maps' half of the material table (R468; docs/subsystems/renderer.md, "A detail map";
// material_detail.h has the load's half, domain/gfx/shaders/detail_map.slang the shading's).
//
// **One record a description, whatever wears it.** A record holds nothing of the base material, so
// twenty materials of ten meshes that ask for one plaster grain share one table entry and three
// images. It stands after every mesh's own rows, so no row of a scene moves because a detail was
// laid on one.
//
// **A normal map's means come with it**: the mean squared slope of every level, found here off the
// blocks the GPU samples, so that what a level smoothed away is known at the pixel without a read.

#include <core/log/log.h>
#include <domain/geometry/material_sampling.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/texture/texture_build.h>
#include <domain/texture/texture_file.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/material_detail.h>
#include <systems/renderer/scene.h>

#include <algorithm>
#include <renderer_log.h>
#include <span>
#include <string>
#include <utility>

namespace engine::renderer {

// gpu_scene.cpp's, which the load's textures are made by: one definition each.
namespace detail {
gfx::Format built_texture_format(const texture::TextureData& t) noexcept;
bool built_texture_mean_of(const texture::TextureData& t, Vec4& mean, Vector<u8>& rgba);
}  // namespace detail

namespace {

// The mean squared slope of one level of a BC5 normal map, over its texels as the block decoder
// gives them (`gfx::detail_map_slope_square`, the shader's own slope), at a strength of 1.
bool mean_slope_square(const texture::TextureData& t, u32 level, f64& mean) {
  Vector<u8> rgba;
  if (level >= t.levels.size() ||
      !texture::decode_level(t.format, t.level_bytes(level), t.levels[level].width,
                             t.levels[level].height, rgba))
    return false;
  const u32 texels = rgba.size() / 4u;  // `Vector`'s own index type
  if (texels == 0) return false;
  f64 sum = 0.0;
  for (u32 i = 0; i < texels; ++i) {
    const f64 x = static_cast<f64>(rgba[i * 4u]) / 255.0 * 2.0 - 1.0;
    const f64 y = static_cast<f64>(rgba[i * 4u + 1u]) / 255.0 * 2.0 - 1.0;
    sum += gfx::detail_map_slope_square(x, y);
  }
  mean = sum / static_cast<f64>(texels);
  return true;
}

}  // namespace

const char* GpuScene::upload_detail_image(const std::string& ddc, u64 key, DetailImage& out) {
  for (const DetailImage& held : detail_images_) {
    if (held.key != key) continue;
    out = held;
    return nullptr;
  }
  texture::TextureData t;
  std::string error;
  if (!texture::read_texture_file(texture::texture_cache_path(ddc, key), t, &error) ||
      t.levels.empty())
    return "its built texture cannot be read";
  if (t.build_key != key) return "its built texture was built from other bytes or options";
  const gfx::Format format = detail::built_texture_format(t);
  if (format == gfx::Format::Undefined) return "a texture of a format the upload does not take";
  if (t.format != texture::TextureFormat::rgba8 && !device_->features().texture_compression_bc)
    return "the device has no textureCompressionBC";
  DetailImage made;
  made.key = key;
  made.normal_rg = t.format == texture::TextureFormat::bc5;
  made.side = std::max(t.width, t.height);
  if (made.normal_rg) {
    for (u32 l = 0; l <= gfx::k_detail_map_levels; ++l) {
      if (l != 0 && l >= t.levels.size())
        made.level_square[l] = made.level_square[l - 1];  // past its last, the sampler reads that
      else if (!mean_slope_square(t, l, made.level_square[l]))
        return "its slopes cannot be read";
    }
  } else {
    Vector<u8> rgba;  // the level's decoded texels, this load's own
    if (!detail::built_texture_mean_of(t, made.mean, rgba)) return "its mean cannot be read";
  }
  Vector<gfx::ImageLevelData> levels;
  for (u32 l = 0; l < t.levels.size(); ++l) {
    const std::span<const u8> bytes = t.level_bytes(l);
    levels.push_back(gfx::ImageLevelData{bytes.data(), bytes.size()});
  }
  gfx::ImageResource image;
  gfx::ImageViewHandle view;
  if (!gfx::upload_image_2d_levels(
          *device_, t.width, t.height, format,
          std::span<const gfx::ImageLevelData>(levels.data(), levels.size()), image, &error,
          nullptr))
    return "the device made no image for it";
  if (!gfx::create_image_view(*device_, image, view, &error)) {
    gfx::destroy_image(*device_, image);
    return "the device made no view of it";
  }
  // The scene's from here on, freed with its other textures.
  textures_.push_back(image);
  texture_views_.push_back(view);
  texture_bytes_ += image.bytes;
  made.slot = bindless_.add_sampled_image(view, gfx::ImageLayout::ShaderReadOnly);
  if (made.slot == gfx::BindlessSet::k_invalid_slot) return "the bindless set is full";
  load_texture_records_.push_back(TextureRecord{made.slot, image.format, image.width, image.height,
                                                image.levels, image.bytes, false, 0u});
  detail_images_.push_back(made);
  out = made;
  return nullptr;
}

const char* GpuScene::fill_detail_record(const SceneDetailMap& map, gfx::DetailMapRecord& record) {
  if (!map.ready) return "its images were not built";
  const MaterialDetail& asked = map.asked;
  std::string error;
  // Repeating and trilinear, a built texture's default: what a tiled set is read with.
  if (!material_sampler_slot(geometry::TextureSampler{}, true, record.sampler, &error))
    return "the device made no sampler";
  Vec4 inverse{1.0f, 1.0f, 1.0f, 1.0f};
  if (map.normal_key != 0) {
    DetailImage image;
    if (const char* refused = upload_detail_image(map.ddc, map.normal_key, image)) return refused;
    if (!image.normal_rg) return "its normal map was not built as one";
    record.normal_texture = image.slot;
    record.normal_texels = static_cast<f32>(image.side);
    record.normal_scale = asked.normal_scale;
    const f64 square = static_cast<f64>(asked.normal_scale) * static_cast<f64>(asked.normal_scale);
    record.slope_square = static_cast<f32>(image.level_square[0] * square);
    for (u32 l = 0; l < gfx::k_detail_map_levels; ++l)
      record.level_square[l] = static_cast<f32>(image.level_square[l + 1] * square);
  }
  if (map.base_color_key != 0) {
    DetailImage image;
    if (const char* refused = upload_detail_image(map.ddc, map.base_color_key, image))
      return refused;
    if (image.normal_rg) return "its colour map was built as a normal map";
    record.colour_texture = image.slot;
    record.colour_texels = static_cast<f32>(image.side);
    record.colour_strength = asked.colour_strength;
    inverse.x = gfx::detail_map_inverse_mean(image.mean.x);
    inverse.y = gfx::detail_map_inverse_mean(image.mean.y);
    inverse.z = gfx::detail_map_inverse_mean(image.mean.z);
  }
  if (map.roughness_key != 0) {
    DetailImage image;
    if (const char* refused = upload_detail_image(map.ddc, map.roughness_key, image))
      return refused;
    if (image.normal_rg) return "its roughness map was built as a normal map";
    record.roughness_texture = image.slot;
    record.roughness_texels = static_cast<f32>(image.side);
    record.roughness_strength = asked.roughness_strength;
    // The roughness in G, as a metallic-roughness map's.
    inverse.w = gfx::detail_map_inverse_mean(image.mean.y);
  }
  record.inverse_mean = inverse;
  record.repeats = asked.repeats;
  record.fade_start = asked.fade_start;
  record.fade_end = asked.fade_end;
  return nullptr;
}

void GpuScene::upload_detail_maps(const Vector<u32>& mesh_base, Vector<gfx::ResolveMaterial>& table,
                                  Vector<u8>& table_material) {
  has_detail_maps_ = false;
  detail_images_.clear();
  if (data_->detail_maps.empty()) return;
  u32 drawn = 0;
  for (u32 d = 0; d < data_->detail_maps.size(); ++d) {
    const SceneDetailMap& map = data_->detail_maps[d];
    // The rows that name it and can wear it; one refused draws without it, and says so.
    Vector<u32> rows;
    for (u32 m = 0; m < data_->sources.size() && m < mesh_base.size(); ++m) {
      const Vector<u32>& wanted = data_->sources[m].material_detail;
      for (u32 k = 0; k < wanted.size(); ++k) {
        const u32 row = mesh_base[m] + k;
        if (wanted[k] != d || row >= table.size() || table_material[row] == 0) continue;
        gfx::ResolveMaterial trial = table[row];
        if (const char* refused = gfx::set_detail_map(trial, 0u, map.asked.repeats)) {
          ENGINE_LOG_WARN(log_renderer, "detail map refused; the material draws without it",
                          log::field("mesh", m), log::field("material", k),
                          log::field("reason", refused));
          continue;
        }
        rows.push_back(row);
      }
    }
    if (rows.empty()) continue;
    gfx::DetailMapRecord record;
    if (const char* refused = fill_detail_record(map, record)) {
      ENGINE_LOG_WARN(log_renderer, "a detail map is not drawn", log::field("detail", d),
                      log::field("materials", rows.size()), log::field("reason", refused));
      continue;
    }
    const u32 index = table.size();
    for (const u32 row : rows)
      (void)gfx::set_detail_map(table[row], index, map.asked.repeats);
    table.push_back(gfx::pack_detail_map_record(record));
    table_material.push_back(u8{0});  // a record, not a material
    drawn += rows.size();
  }
  has_detail_maps_ = drawn != 0;
  if (drawn != 0)
    ENGINE_LOG_INFO(log_renderer, "materials with a detail map", log::field("materials", drawn),
                    log::field("images", detail_images_.size()));
}

}  // namespace engine::renderer
