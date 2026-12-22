#pragma once

// A scene's marked meshes as its ground (schema `Mesh.ground`; roadmap T410; renderer.md, "A mesh
// that is ground"): the finest level's triangles of every mesh the file marks, once for each
// instance the file places of it, read and built into one `mesh_ground::MeshGround` while the scene
// file is read, because what stands on the ground is placed there.
//
// `mesh_ground` answers for the triangles alone. The rule between them and the terrain is here,
// with the scene that has both: the highest surface of either at or under the reader's height plus
// its step, and for a reader with no height of its own the higher of the two.

#include <core/base/types.h>
#include <core/math/math.h>
#include <domain/mesh_ground/mesh_ground.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>

#include <schemas/scene.h>
#include <string>

namespace engine::renderer {

// A mesh's fit (`MeshFit`) as the load places it: the uniform scale, and the point of the mesh that
// goes to the origin.
struct FitParts {
  f32 scale = 1.0f;
  Vec3 anchor{};
};
// The fit from the box of the mesh's surface, whichever way the box was found: scene.cpp's
// `fit_parts` finds it from level 0's clusters, the ground below from the triangles it reads. One
// function, so a street stands where its picture does.
FitParts fit_to_box(const MeshFit& fit, Vec3 lo, Vec3 hi) noexcept;

// The marked meshes and the terrain as one ground. Both outlive it.
struct SceneGroundHeights {
  const mesh_ground::MeshGround* meshes = nullptr;
  scene_gen::Ground terrain;                    // absent: a scene with no terrain
  const scene_gen::Exclusion* holes = nullptr;  // the terrain's holes; null: none

  // For a reader with no height of its own: the higher of the two. False, and nothing written,
  // where there is neither.
  bool highest(i64 x_mm, i64 z_mm, f64& out) const noexcept;
  // For a reader at a height: the highest surface of either at or under `below_y` metres, the
  // reader's height plus its step. Where every surface is over that, the terrain's where there is
  // one (what a scene with no marked mesh answers a thing buried in it) and else the meshes'
  // highest. False, and nothing written, where there is no ground at all.
  bool under(i64 x_mm, i64 z_mm, f64 below_y, f64& out) const noexcept;

  // Whether the place is in one of the terrain's holes with no marked mesh at or under `below_y`:
  // the two above answer the terrain's height there, as the checks and the placing always did, and
  // seating, which leaves a hole out, asks this first.
  bool open_hole(i64 x_mm, i64 z_mm, f64 below_y) const noexcept;

  // Both as a `scene_gen::Ground`, for readers that take one: 0 where there is no ground at all, as
  // a scene with no terrain answers. It points here, so this outlives it. It has no floor of its
  // own and no masks: seating and a water body read the surface.
  scene_gen::Ground view() const noexcept;

 private:
  bool terrain_here(i64 x_mm, i64 z_mm) const noexcept;
};

// Whether the file marks any of the meshes read so far, which is what switches all of this on.
bool marks_ground(const SceneDesc& scene) noexcept;

// Builds `scene.marked_ground` from the instances the file has placed of its marked meshes
// (`scene.instances` from `authored_first`, `authored_count` of them), or from one of each at the
// origin when `unplaced`, the file placing nothing at all. False with a sentence that names the
// mesh: one with a content class of its own or an instance's raise, before any mesh's triangles are
// read; one an image of which declares a class, before its own triangles are kept; one that bends,
// one a generator makes, one that cannot be read, or a ground too large for one `MeshGround`.
bool build_marked_ground(const std::string& path, bool unplaced, SceneDesc& scene,
                         std::string& error);

// Stands what the file asks to stand on the ground on the higher of the two, where the terrain
// alone had placed it: its instances and scatters with `ground: true`, and its grounded fires and
// lamps. What a terrain that does not move still holds up keeps its height to the bit (the
// provider's `surface_mm` is then the `height_mm` the first placing asked), and a marked mesh is
// not moved: it is the ground. False, naming the instance or scatter, where nothing is under one.
bool stand_on_marked_ground(const scene::Scene& file, const std::string& path,
                            const SceneGroundHeights& ground, SceneDesc& scene,
                            std::string& error);

}  // namespace engine::renderer
