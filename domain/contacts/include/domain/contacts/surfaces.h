#pragma once

// What the ground is at a place (docs/subsystems/contacts.md, "What a surface is"): the kinds of a
// ground's material layers, and the query that reads the mask level's weights on the CPU. A mesh
// needs no query of its own: a part's material role goes through `CompiledTable::surface`.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <domain/contacts/table.h>
#include <domain/scene_gen/ground_masks.h>

#include <span>

namespace engine::scene {
struct TerrainMaterials;
}

namespace engine::contacts {

/// The kind of each of a ground's layers, in the layers' order, which is the mask palette's: the
/// table's kind for the layer's name; where the table has none, sand for a layer whose response is
/// `Sand` and snow for one whose response is `Snow`; else `Unknown`.
void layer_kinds(const scene::TerrainMaterials& materials, const CompiledTable& table,
                 Vector<SurfaceKind>& out);

struct GroundSurface {
  SurfaceKind kind = SurfaceKind::Unknown;
  u8 layer = 0xFFu;    // the heaviest palette layer of that kind; 0xFF when the base answered
  f32 weight = 0.0f;   // the kind's layers together, of 1
  f32 wetness = 0.0f;  // the mask's, [0, 1]: read with the weights, and no row reads it yet
};

// The ground's surface from its mask level. Nothing is read back from a GPU: a tile's words come
// from the provider, and the last few tiles asked are kept, because a walker's steps fall in one.
// One thread's at a time.
class GroundSurfaces {
 public:
  static constexpr u32 k_tiles = 4;

  /// `kinds` is `layer_kinds`' answer. `base` is what the ground is where no layer is authored,
  /// and everywhere when `masks` is not valid. Allocates the tiles kept, only for valid masks.
  /// False when the level's info cannot be read; every place is then `base`.
  bool init(const scene_gen::GroundMasks& masks, std::span<const SurfaceKind> kinds,
            SurfaceKind base);

  /// **The heaviest kind**: the weights at the place summed by kind, the largest sum. At a tie the
  /// kind whose heaviest layer comes first in the palette. The place's height is not read.
  GroundSurface at(const WorldPos& position);

 private:
  struct Tile {
    i32 tx = 0;
    i32 tz = 0;
    u64 used = 0;  // the ask it was last read at; 0 for a slot never filled
    bool present = false;
  };
  std::span<const u32> tile_words(i32 tx, i32 tz);

  scene_gen::GroundMasks masks_;
  scene_gen::GroundMaskInfo info_;
  Vector<SurfaceKind> kinds_;
  Vector<u32> words_;  // `k_tiles` tiles, back to back
  Tile tiles_[k_tiles];
  u64 asks_ = 0;
  u32 tile_size_ = 0;
  SurfaceKind base_ = SurfaceKind::Unknown;
};

}  // namespace engine::contacts
