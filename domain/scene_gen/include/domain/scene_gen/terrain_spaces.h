#pragma once

// **The spaces under a terrain** (`engine.scene.Terrain`'s `spaces`; docs/subsystems/terrain.md,
// "Spaces under the ground"; roadmap W323): the prisms a scene declares inside which the terrain's
// heightfield is not the ground — a station, a cellar, a tunnel's bore, a dry dock. A footprint (a
// simple polygon in plan), a floor and a roof, both world heights. It draws nothing, cuts nothing
// and enters no key: it is only what a reader that holds a **point** asks before it takes the
// heightfield for that point's ground.
//
// **Why here, in the registry's module**, beside the holes (terrain_holes.h): a space is part of
// the terrain *entry*, whatever provider answers its heights, and the renderer, the collision, the
// walker and the water all read it and none may depend on another for it.
//
// **The arithmetic** is whole millimetres in i64: the footprint, the floor, the roof and the point
// are each rounded once to the nearest one, and every test after that is exact — products compared
// with products, never a division or libm — so a point is inside on every toolchain or on none.
// Inside is **strictly** inside the footprint (a point on an edge or a corner is outside, whichever
// way the polygon winds) with the height from the floor to the roof, both included. So two spaces
// that only share an edge leave the edge in neither: the ones a walker passes between overlap.
//
// **The index.** Each footprint's bounds are binned on the world's 64 m cells (`k_world_cell_m`):
// one hash map from a cell to a run of space indices in one array. A question costs a test against
// the set's own bounds, one lookup, and a polygon for each space over that cell whose heights and
// bounds hold the point. A space wide enough to fill more than `k_most_cells` cells (a mine under
// a district) is kept in a list every question reads instead, so no size is refused for the
// index's sake. Built once, when the scene is read; a question reads it and allocates nothing.
//
// **A scene with none** has an empty set, and a reader tests `empty()` once and does what it did.

#include <core/base/types.h>
#include <core/containers/hash_map.h>
#include <core/containers/vector.h>
#include <core/math/world.h>

#include <schemas/scene.h>
#include <span>
#include <string>
#include <string_view>

namespace engine::scene_gen {

class TerrainSpaces {
 public:
  static constexpr u32 k_none = ~u32{0};
  // The most 64 m cells a space may have in the bins, a square of 4 km; a wider one is `wide_`.
  static constexpr i64 k_most_cells = 4096;
  // The widest footprint, metres a side: past it a product of two differences leaves an i64.
  static constexpr f64 k_most_side_m = 2.0e6;

  // Compiles `spaces`, the names in each one's `water` looked up in `water` (the scene's bodies).
  // False, with a sentence naming the space and an empty set, for a footprint that is not a simple
  // polygon of three points or more, is wider than `k_most_side_m` or is under two millimetres
  // across in x or in z (no whole millimetre is strictly inside it), a coordinate or a height that
  // is not a number in the world, a floor at or over the roof, a body the scene does not have, and
  // a body whose circle or polygon does not reach the footprint. An open body, a filled one and a
  // live one are not held to that last: their shore is found from the ground, after this is read.
  bool build(std::span<const scene::TerrainSpace> spaces, std::span<const scene::WaterBody> water,
             std::string* error = nullptr);

  bool empty() const noexcept { return prisms_.empty(); }
  u32 count() const noexcept { return prisms_.size(); }
  // Space `index`'s name as the scene gives it (empty when it gives none), in the scene's order.
  std::string_view name(u32 index) const noexcept { return names_[index]; }

  // The first space, in the scene's order, that holds `at`; `k_none` for none. `bins`, when given,
  // is counted up by one for a question that reached the bins: an empty set, and a point outside
  // every space's bounds, leave it.
  u32 find(WorldPos at, u32* bins = nullptr) const noexcept;
  bool contains(WorldPos at, u32* bins = nullptr) const noexcept {
    return find(at, bins) != k_none;
  }

  // Whether some space holding `at` names the water body `body`. Spaces may overlap, and a body one
  // of them names is water in what they share.
  bool names_body(WorldPos at, std::string_view body) const noexcept;

  // Whether a thing whose centre stands over (x, z) and whose top is at `top_y` is under some
  // space's roof with its centre in that space's footprint: what the wind's boxes ask. Its base is
  // not asked, since a wall's foot or a slab reaches below the floor a scene declares.
  bool roofs(f64 x, f64 z, f64 top_y) const noexcept;

 private:
  struct PointMm {
    i64 x = 0;
    i64 z = 0;
  };
  struct Prism {
    i64 x0 = 0, x1 = 0, z0 = 0, z1 = 0;  // the footprint's bounds, millimetres
    i64 floor = 0, roof = 0;
    u32 first = 0;  // its corners, `points_[first, first + corners)`
    u32 corners = 0;
  };
  struct Run {
    u32 first = 0;
    u32 count = 0;
  };

  void clear() noexcept;
  bool inside(const Prism& p, i64 x, i64 z) const noexcept;
  // Every space whose heights `admits` and whose footprint holds (x, z), handed to `take`.
  template <typename Admits, typename Take>
  void over(f64 x, f64 z, u32* bins, Admits&& admits, Take&& take) const noexcept;

  Vector<Prism> prisms_;
  Vector<PointMm> points_;
  Vector<std::string> names_;
  Vector<Vector<std::string>> water_;  // the bodies each names
  Vector<u32> wide_;                   // the spaces no bin holds
  Vector<u32> binned_;                 // the bins' space indices, a run a cell
  HashMap<u64, Run> bins_;
  // The set's bounds in metres, a metre wide of the spaces', which a point that is not a number
  // fails: what keeps the rounding to an i64 to numbers that fit one.
  f64 x0_ = 0.0, x1_ = 0.0, y0_ = 0.0, y1_ = 0.0, z0_ = 0.0, z1_ = 0.0;
};

}  // namespace engine::scene_gen
