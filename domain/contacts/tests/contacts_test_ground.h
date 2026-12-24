#pragma once

// One mask tile of 8 cells a side at 1 m a cell, from the origin, for the contacts tests.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/scene_gen/ground_masks.h>

#include <algorithm>
#include <array>
#include <span>

namespace engine::contacts::testing {

struct MaskGround {
  static constexpr u32 k_cells = 8;
  using Four = std::array<u32, scene_gen::k_mask_channels>;

  /// `table`: the palette layer of each channel, 0xFF for none.
  explicit MaskGround(const Four& table) {
    info.spacing_mm = 1000;
    info.cells = k_cells;
    info.tile_min_x = 0;
    info.tile_min_z = 0;
    info.tile_max_x = 0;
    info.tile_max_z = 0;
    info.palette = 4;
    info.budget = 4;
    words.resize(scene_gen::mask_tile_words(k_cells));
    words[0] = pack(table);
  }

  static u32 pack(const Four& bytes) {
    return bytes[0] | (bytes[1] << 8u) | (bytes[2] << 16u) | (bytes[3] << 24u);
  }
  /// One set of weights, 0 to 255 a channel, at every point of the nearest level.
  void fill(const Four& weights) {
    for (u32 x = 0; x <= k_cells; ++x)
      column(x, weights);
  }
  /// The weights of the points at `x` cells from the origin, whatever their z.
  void column(u32 x, const Four& weights) {
    const u32 side = scene_gen::mask_mip_side(k_cells, 0);
    for (u32 z = 0; z < side; ++z)
      words[1u + z * side + x] = pack(weights);
  }

  scene_gen::GroundMasks masks() const {
    static const scene_gen::GroundMaskOps k_ops{
        .present = [](const void*, i32, i32) noexcept { return true; },
        .info =
            [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
              out = static_cast<const MaskGround*>(state)->info;
              return true;
            },
        .tile =
            [](const void* state, i32, i32, std::span<u32> out) noexcept {
              const auto* self = static_cast<const MaskGround*>(state);
              ++self->reads;
              std::copy(self->words.begin(), self->words.end(), out.begin());
              return true;
            },
        .point = nullptr,
    };
    scene_gen::GroundMasks out;
    out.ops = &k_ops;
    out.state = this;
    return out;
  }

  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
  mutable u32 reads = 0;
};

}  // namespace engine::contacts::testing
