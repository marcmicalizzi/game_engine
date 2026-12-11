#pragma once

// **A tile's live body** (roadmap W335, W254's first stage; ADR-0083 decision 6;
// docs/experiments/water-tile-bodies.md): each tile of a `TiledArea` drawn by a grid body of its
// own, one of the scene's grid bodies (W192) whose grid is the tile's square on the world's grid,
// matched once at the load. A body is drawn while its tile is awake and for no other tile, so it
// appears as the tile wakes and leaves as it retires; nothing is made after `create`, which is
// what keeps a host's frame loop free of allocations while tiles wake. Everything here is the
// host's bookkeeping, on the CPU: which body draws which tile, and the bed and depths a body is
// handed. The GPU scene's records are the scene's, made with it.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/tiles.h>

#include <span>
#include <string>

namespace engine::water_live {

/// A grid body as the scene gave it (`scene::WaterGrid`): its corner in the world (cell (0, 0)'s
/// low corner; y the datum its bed is measured from), its cells along world x and z and their side.
struct TileBodyGrid {
  WorldPos corner;
  u32 nx = 0;
  u32 nz = 0;
  f32 cell_m = 0.0f;
};

/// A tile's square on the world's grid in the area's cells (its low corner outside the area at a
/// partial tile), and the range of levels its baked answer stands at over its wet cells, world
/// heights (none wet: `wet` false and both the datum).
struct TileSquare {
  i64 x0 = 0;
  i64 y0 = 0;
  bool wet = false;
  f64 level_min_m = 0.0;
  f64 level_max_m = 0.0;
};

/// None of these is kept per element of anything the frame walks or mirrored on the card: one per
/// area, on the host, so none has a size-table entry.
class TileBodies {
 public:
  /// Matches every tile of `area` (made from `desc`) to the body of `bodies` whose grid is its
  /// square: `k_tile_cells` cells a side of the area's cell, its corner the square's on the world's
  /// grid and its height the area's datum (within a micrometre). A body that is no tile's square is
  /// left alone; a tile with no body is counted (`unbodied`); two bodies on one square are
  /// refused with a sentence, as is an area with no tile. Holds every list it uses from here on.
  bool create(const TiledArea& area, const DomainDesc& desc, std::span<const TileBodyGrid> bodies,
              std::string* error);

  /// After a tick: a body drawn for each awake tile that has one, and for no other. Counts each
  /// body that appears and each that leaves. Allocates nothing.
  void place(const TiledArea& area) noexcept;

  u32 tiles() const noexcept { return static_cast<u32>(body_of_.size()); }
  /// The tiles that have a body (`tiles() - bodied()` have none).
  u32 bodied() const noexcept { return bodied_; }
  u32 unbodied() const noexcept { return tiles() - bodied_; }
  /// Tile t's body (its index in `create`'s list), or ~0u.
  u32 body_of(u32 tile) const noexcept { return tile < tiles() ? body_of_[tile] : ~0u; }
  /// The tile body b draws, or ~0u for a body that is no tile's square.
  u32 tile_of(u32 body) const noexcept { return body < tile_of_.size() ? tile_of_[body] : ~0u; }
  /// Whether tile t's body is drawn now (false for a tile with none).
  bool drawn(u32 tile) const noexcept { return tile < tiles() && drawn_[tile] != 0; }
  u32 drawn_count() const noexcept { return drawn_count_; }
  u32 most_drawn() const noexcept { return most_drawn_; }
  u64 appeared() const noexcept { return appeared_; }
  u64 left() const noexcept { return left_; }
  /// Tile t's square and its baked answer's levels.
  const TileSquare& square(u32 tile) const noexcept { return squares_[tile]; }

  /// Tile t's body's depths, `k_tile_cells`² in the body's own row-major order (x along world x):
  /// the area's water at each cell (live where the tile is awake, the baked answer where it
  /// sleeps), zero outside the area. `out` holds at least that many.
  void depths(const TiledArea& area, u32 tile, std::span<f32> out) const noexcept;
  /// Tile t's body's bed above the area's datum at each of its cells, zero outside the area.
  void beds(const DomainDesc& desc, u32 tile, std::span<f32> out) const noexcept;

 private:
  u32 nx_ = 0;
  u32 ny_ = 0;
  Vector<TileSquare> squares_;
  Vector<u32> body_of_;
  Vector<u32> tile_of_;
  Vector<u8> drawn_;
  u32 bodied_ = 0;
  u32 drawn_count_ = 0;
  u32 most_drawn_ = 0;
  u64 appeared_ = 0;
  u64 left_ = 0;
};

}  // namespace engine::water_live
