#pragma once

// A mesh's own hand-off band, by size (G246; docs/experiments/sward-band-by-leaf-width.md;
// renderer.md, "A band of a mesh's own"). A patch placed as its near form and its far form hands
// one to the other across a band of distance (G136), which every such patch took from the session's
// two tunables. A mesh may instead declare the size one pixel is to cover at the band's centre
// (`scene_gen::HandoffBand`): under a projection `proj_scale` (`LodView::proj_scale`,
// cot(fov_y / 2) * height / 2) a width `w` at distance `d` covers `w * proj_scale / d` pixels, so
// the centre is at `pixel_m * proj_scale` metres. These functions turn that into the instance
// record's band word. Pure arithmetic in IEEE f32, no tunable read, no device.
//
// **A band of its own never ends past the session's.** What follows the near forms round the eye
// (the world's hand-off cells, the inner ring a scene's author sized) is sized by the session's
// band, so a mesh may hand over nearer than the session says and never farther.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/scene_gen/scene_gen.h>

#include <span>

namespace engine::renderer {

struct SceneMeshInfo;

// The band word (`gfx::pack_handoff_band`) `declared` gives under `proj_scale`: its centre at
// `pixel_m * proj_scale` metres and its width `fade` of that, `fade` held to [0, 1]. 0, which is no
// band, for a mesh that declares none, for a projection that is not positive, and for a centre past
// what the word holds (655.35 m).
u32 declared_handoff_band(const scene_gen::HandoffBand& declared, f32 proj_scale) noexcept;

// Every mesh's word, by mesh, into `out`; `out` is left empty when no mesh declares a band, which
// is what every scene pays that uses none: one test of a float a mesh, at the load.
void mesh_handoff_bands(std::span<const SceneMeshInfo> info, f32 proj_scale, Vector<u32>& out);

// The band an instance of `mesh` carries: the mesh's own word where `bands` has one that ends short
// of `session`'s end, else `session` to the bit.
u32 mesh_handoff_band(std::span<const u32> bands, u32 mesh, u32 session) noexcept;

}  // namespace engine::renderer
