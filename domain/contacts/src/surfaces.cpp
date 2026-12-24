#include <domain/contacts/surfaces.h>

#include <cmath>
#include <schemas/scene.h>

namespace engine::contacts {

void layer_kinds(const scene::TerrainMaterials& materials, const CompiledTable& table,
                 Vector<SurfaceKind>& out) {
  out.clear();
  out.reserve(materials.layers.size());
  for (const scene::TerrainMaterialLayer& layer : materials.layers) {
    SurfaceKind kind = table.surface(layer.name);
    if (kind == SurfaceKind::Unknown) {
      if (layer.response == scene::TerrainResponse::Sand) kind = SurfaceKind::Sand;
      if (layer.response == scene::TerrainResponse::Snow) kind = SurfaceKind::Snow;
    }
    out.push_back(kind);
  }
}

bool GroundSurfaces::init(const scene_gen::GroundMasks& masks, std::span<const SurfaceKind> kinds,
                          SurfaceKind base) {
  *this = GroundSurfaces{};
  base_ = base;
  if (!masks.valid()) return true;
  scene_gen::GroundMaskInfo info;
  if (!masks.ops->info(masks.state, info)) return false;
  if (info.cells == 0 || info.spacing_mm <= 0) return false;
  masks_ = masks;
  info_ = info;
  kinds_.append(kinds);
  tile_size_ = scene_gen::mask_tile_words(info.cells);
  words_.resize(tile_size_ * k_tiles);
  return true;
}

std::span<const u32> GroundSurfaces::tile_words(i32 tx, i32 tz) {
  ++asks_;
  u32 oldest = 0;
  for (u32 i = 0; i < k_tiles; ++i) {
    Tile& tile = tiles_[i];
    if (tile.used != 0 && tile.tx == tx && tile.tz == tz) {
      tile.used = asks_;
      if (!tile.present) return {};
      return {words_.data() + static_cast<usize>(i) * tile_size_, tile_size_};
    }
    if (tile.used < tiles_[oldest].used) oldest = i;
  }
  Tile& tile = tiles_[oldest];
  const std::span<u32> words{words_.data() + static_cast<usize>(oldest) * tile_size_, tile_size_};
  tile.tx = tx;
  tile.tz = tz;
  tile.used = asks_;
  tile.present = masks_.ops->tile(masks_.state, tx, tz, words);
  if (!tile.present) return {};
  return words;
}

GroundSurface GroundSurfaces::at(const WorldPos& position) {
  GroundSurface out;
  out.kind = base_;
  if (!masks_.valid()) return out;
  // The millimetres below are cast to an i64, so the place is bounded whatever spacing and range
  // the level's file states: this is far inside what the integer holds, and a NaN fails it too.
  constexpr f64 k_reach_m = 1.0e12;
  if (!(std::abs(position.x) < k_reach_m) || !(std::abs(position.z) < k_reach_m)) return out;

  const f64 x = position.x * 1000.0;
  const f64 z = position.z * 1000.0;
  const f64 whole_x = std::floor(x);
  const f64 whole_z = std::floor(z);
  const i64 x_mm = static_cast<i64>(whole_x);
  const i64 z_mm = static_cast<i64>(whole_z);
  // The tile in 64 bits, before `mask_tile_of` narrows it to 32: a place 2^32 tiles away would name
  // a tile of the level, with a cell far outside it.
  const i64 tile_x =
      scene_gen::mask_floor_div(scene_gen::mask_floor_div(x_mm, info_.spacing_mm), info_.cells);
  const i64 tile_z =
      scene_gen::mask_floor_div(scene_gen::mask_floor_div(z_mm, info_.spacing_mm), info_.cells);
  if (tile_x < info_.tile_min_x || tile_x > info_.tile_max_x || tile_z < info_.tile_min_z ||
      tile_z > info_.tile_max_z)
    return out;
  const scene_gen::MaskTileRef ref =
      scene_gen::mask_tile_of(info_, x_mm, x - whole_x, z_mm, z - whole_z);
  if (ref.tx < info_.tile_min_x || ref.tx > info_.tile_max_x || ref.tz < info_.tile_min_z ||
      ref.tz > info_.tile_max_z)
    return out;
  const std::span<const u32> words = tile_words(ref.tx, ref.tz);
  if (words.empty()) return out;
  const scene_gen::MaskSample sample = scene_gen::mask_sample(info_, words, ref, 0.0f);
  out.wetness = sample.wetness;

  // The table's four channels in palette order, so neither the sums nor the ties read the order the
  // tile happened to name its layers in.
  struct Channel {
    u32 layer = scene_gen::k_mask_no_layer;
    f32 weight = 0.0f;
  };
  Channel channels[scene_gen::k_mask_channels];
  u32 count = 0;
  for (u32 c = 0; c < scene_gen::k_mask_channels; ++c) {
    const u32 layer = (words[0] >> (8u * c)) & 0xFFu;
    if (layer == scene_gen::k_mask_no_layer || !(sample.weight[c] > 0.0f)) continue;
    u32 place = count++;
    while (place > 0 && channels[place - 1].layer > layer) {
      channels[place] = channels[place - 1];
      --place;
    }
    channels[place].layer = layer;
    channels[place].weight = sample.weight[c];
  }

  struct Sum {
    f32 weight = 0.0f;
    f32 heaviest = 0.0f;
    u32 layer = scene_gen::k_mask_no_layer;
  };
  Sum sums[k_surface_kinds];
  for (u32 c = 0; c < count; ++c) {
    const u32 layer = channels[c].layer;
    const SurfaceKind kind = layer < kinds_.size() ? kinds_[layer] : SurfaceKind::Unknown;
    Sum& sum = sums[static_cast<u32>(kind)];
    sum.weight += channels[c].weight;
    if (channels[c].weight > sum.heaviest) {
      sum.heaviest = channels[c].weight;
      sum.layer = layer;
    }
  }
  bool found = false;
  Sum best;
  for (u32 k = 0; k < k_surface_kinds; ++k) {
    const Sum& sum = sums[k];
    if (sum.layer == scene_gen::k_mask_no_layer) continue;
    const bool heavier = sum.weight > best.weight;
    const bool tied = sum.weight == best.weight && sum.layer < best.layer;
    if (found && !heavier && !tied) continue;
    found = true;
    best = sum;
    out.kind = static_cast<SurfaceKind>(k);
  }
  if (found) {
    out.layer = static_cast<u8>(best.layer);
    out.weight = best.weight;
  }
  return out;
}

}  // namespace engine::contacts
