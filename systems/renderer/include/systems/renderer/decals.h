#pragma once

// **A scene's projected decals, on the renderer's side** (roadmap R467;
// docs/subsystems/renderer.md, "Projected decals"): what a scene file's `decals` read to, and the
// set a renderer keeps, which writes the frame's block behind the lights. The block's layout is
// domain/gfx/decal.h's and the blend domain/gfx/shaders/decal.slang's.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/decal.h>
#include <domain/gfx/pipeline.h>

#include <string>

namespace engine::renderer {

class GpuScene;
struct SceneData;

// One of the file's `decals` (`engine.scene.Decal`), read and checked. Its place in the list is its
// order: a later one lies over an earlier.
struct DecalDesc {
  std::string name;
  u32 mesh = 0;      // its prop's mesh (`SceneProp::mesh`), whose file holds the material
  u32 material = 0;  // of that file's, in its order
  WorldPos position{};
  Quat turn{};
  Vec3 size{1.0f, 1.0f, 1.0f};  // whole extents, metres
  f32 opacity = 1.0f;
  f32 cos_full = 0.5f;  // the cosines of the file's two fade angles
  f32 cos_none = 0.17f;
};

// The decals of the scene a renderer draws. Empty for a scene with none, when it holds no memory,
// asks for no room and writes nothing.
class SceneDecals {
 public:
  // Takes `data`'s decals over `scene`, which is made: finds each one's row of the material table,
  // and refuses, naming the decal, a material its prop's file does not have.
  bool reset(const SceneData& data, const GpuScene& scene, std::string* error);
  bool any() const noexcept { return !cells_of_.empty(); }
  // The bytes a buffer needs for the block; 0 for none.
  u64 room() const noexcept { return gfx::decal_block_room(cells_of_.size()); }
  // Writes the block for a frame whose origin is `eye` and returns the bytes; 0 for none, when
  // `out` is not touched. The same scene from an eye moved with it by whole cells is the same
  // bytes, since each centre is taken from the eye as an instance's place is (`relative`).
  // Allocates nothing.
  u64 write(const WorldEye& eye, u8* out) noexcept;

 private:
  Vector<WorldCell> cells_of_;       // each decal's centre
  Vector<gfx::DecalPlace> places_;   // its turn and size, and the centre as last written
  Vector<gfx::DecalBox> boxes_;      // the block's boxes, their centres as last written
  Vector<gfx::ResolveLight> reach_;  // each box's sphere, which the grid is built over
  Vector<u32> grid_words_;           // the grid's working words
};

// The bytes from a frame's lights to its decals' block, in every resolve buffer: behind the light
// grid's room.
u32 resolve_decals_offset() noexcept;

// Sets `gfx::k_spec_scene_decals` on `spec` where the scene has a decal, and leaves `spec` as it
// was otherwise: the one rule the resolve's choice, its class folds, the sun's pass and the bounce's
// sampling pass take. The reference path tracer keeps the block in a buffer of its own and sets its
// own distance.
void decals_specialize(gfx::Specialization& spec, bool decals) noexcept;

}  // namespace engine::renderer
