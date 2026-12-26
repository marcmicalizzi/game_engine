#pragma once

// The height of a ground made of triangles (docs/subsystems/mesh_ground.md; roadmap T149): built
// once from positions and indices, then asked "how high is the ground at x, z" from any thread, in
// the form a placement rule takes a ground in (`scene_gen::HeightFn`: whole millimetres from the
// world's origin in, metres out).
//
//     MeshGround ground;
//     std::string error;
//     if (!ground.build(meshes, MeshGroundConfig{}, error)) return refuse(error);
//     f64 y = 0.0;
//     if (ground.height(x_mm, z_mm, y)) ...             // the highest surface there
//     if (ground.height_below(x_mm, z_mm, 4.0, y)) ...  // the highest at or under 4 m
//
// **No seam answers "none"** (mesh_ground.md, "The edge rule"). The corners are laid on one grid of
// steps for the whole ground, a power of two to the metre, and a query decides which side of an
// edge its point is on in whole numbers, with no rounding at all; an edge is one step wide, so two
// triangles whose corners meant one line and were rounded apart still meet.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>

#include <span>
#include <string>

namespace engine::mesh_ground {

// One mesh of the ground: a triangle list in its own frame, and where that frame stands. The spans
// are read by `build` and not kept.
struct GroundMesh {
  std::span<const Vec3> positions;  // metres, the mesh's own frame
  std::span<const u32> indices;     // three a triangle; either winding
  WorldPos translation;             // where the mesh's origin stands in the world
  Mat3 linear;                      // its rotation and scale, columns
};

// The fewest cells a ground may be held to: its cells are counted from an origin near its middle,
// so one that straddles it needs two each way.
inline constexpr u32 k_least_cells = 4;
inline constexpr u32 k_most_cells = 1u << 30;
// The most triangles one ground holds (9.7 GB of them): its references are counted in u32.
inline constexpr u32 k_most_triangles = 1u << 28;
// How far a ground reaches from its middle in x or z, metres. There its step is 1/128 m; a wider
// one is refused with a sentence, and is several grounds.
inline constexpr f64 k_most_reach_m = 131072.0;

struct MeshGroundConfig {
  // The most cells the index has, `k_least_cells` to `k_most_cells`. A ground asks for no more than
  // two a triangle whatever this is, so its memory follows its triangles and never its area.
  u32 max_cells = 1u << 20;
};

// A triangle as the query reads it: 36 bytes (tests/size_table.cpp). Metres from the ground's
// origin; x and z are whole numbers of the ground's steps, which a float32 holds exactly, and the
// corners run so that the footprint's doubled area is positive.
struct GroundTriangle {
  f32 x[3];
  f32 z[3];
  f32 y[3];
};

class MeshGround {
 public:
  // Builds the ground these meshes make together. False, with a sentence, for an index past a
  // mesh's positions, an index count that is not three a triangle, a position or transform that is
  // not finite, or a ground too wide or of too many triangles for one grid; the ground is then as
  // it was. No triangles at all is a ground that answers nowhere. The order of the meshes and of
  // their triangles changes no answer.
  bool build(std::span<const GroundMesh> meshes, const MeshGroundConfig& config,
             std::string& error);

  // The highest surface over or under the point, metres from the world's origin; false, and nothing
  // written, where there is no triangle. Allocates nothing; any number of threads at once.
  bool height(i64 x_mm, i64 z_mm, f64& out) const noexcept;
  // The highest at or under `below_y` metres: the ground beneath a bridge, asked from beneath it.
  bool height_below(i64 x_mm, i64 z_mm, f64 below_y, f64& out) const noexcept;

  bool empty() const noexcept { return triangles_.empty(); }
  u32 triangles() const noexcept { return triangles_.size(); }
  // The triangles left out because they have no footprint: walls, and what is thinner than a step.
  u32 upright() const noexcept { return upright_; }
  // The index: its cells' side, millimetres; how many each way; the triangles they list in all.
  i64 cell_mm() const noexcept { return cell_mm_; }
  u32 cells_x() const noexcept { return cells_x_; }
  u32 cells_z() const noexcept { return cells_z_; }
  u32 references() const noexcept { return references_.size(); }
  // The grid the corners are laid on, steps to the metre: a power of two.
  u32 steps_per_metre() const noexcept { return steps_per_metre_; }
  // Where the ground's own frame stands: whole metres, near its middle.
  WorldPos origin() const noexcept { return origin_; }
  // Everything it holds, this object included.
  u64 bytes() const noexcept;

 private:
  Vector<GroundTriangle> triangles_;
  Vector<u32> offsets_;     // cell c lists references_ from offsets_[c] to before offsets_[c + 1]
  Vector<u32> references_;  // triangles, ascending within a cell
  WorldPos origin_;
  i64 origin_x_mm_ = 0;
  i64 origin_z_mm_ = 0;
  // The world's millimetres a triangle can be met at, both ends included: empty until built.
  i64 low_x_mm_ = 1;
  i64 high_x_mm_ = 0;
  i64 low_z_mm_ = 1;
  i64 high_z_mm_ = 0;
  i64 cell_mm_ = 1;
  i64 first_cell_x_ = 0;  // the grid's first cell, counted from the origin: as a rule, negative
  i64 first_cell_z_ = 0;
  u32 cells_x_ = 0;
  u32 cells_z_ = 0;
  u32 steps_per_metre_ = 1;
  u32 upright_ = 0;
};

// `scene_gen::HeightFn`, spelled here so this module needs nothing of scene_gen's: the same type,
// so either is given where the other is taken.
using HeightFn = f64 (*)(const void* context, i64 x_mm, i64 z_mm) noexcept;

// **A ground as a `HeightFn`**, which must answer everywhere: the mesh ground where it has a
// triangle and a fallback where it has none, either another ground (the terrain a city's tiles lie
// on) or, with no function, a constant height. What it points at outlives it. Whoever needs to know
// that there is no ground asks `MeshGround::height` instead.
//
//     GroundHeight answer{&ground, terrain.surface_fn, terrain.context, 0.0};
//     scene_gen::Ground g;
//     g.surface_fn = &GroundHeight::at;
//     g.context = &answer;
struct GroundHeight {
  const MeshGround* ground = nullptr;
  HeightFn fallback = nullptr;
  const void* fallback_context = nullptr;
  f64 fallback_y = 0.0;  // metres, where there is no `fallback` either
  // `context` is a `GroundHeight`.
  static f64 at(const void* context, i64 x_mm, i64 z_mm) noexcept;
};

}  // namespace engine::mesh_ground
