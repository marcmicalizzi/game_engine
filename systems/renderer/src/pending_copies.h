#pragma once

// **A range given back takes its pending copies with it** (R441; renderer.md, "Meshes that come and
// go"). What a tile or a mesh stages waits in one list for the next recorded frame
// (`GpuScene::pending_geometry_`), and the range it lies in is free the moment the tile or the mesh
// goes. A copy left waiting then writes into bytes whoever takes the range next has staged copies
// for too, and two copies into the same bytes in one pass are not ordered on the device, so the
// stale one may land last. Whoever gives a range back calls one of these as it does.
//
// **The staging the copies read from is left as it is.** What was staged since the last recorded
// frame, in the ring or in a buffer of its own, is handed to the next one and comes back when that
// frame is done, whether a copy still reads it or not: dropping a copy gives nothing back early.
//
// **The search is linear**, over what was staged since the last recorded frame: at most nine copies
// an admitted mesh, seven a tile, and one a material record a texture's swap rewrote. It is paid by
// a give-back and by nothing else. A range with nothing waiting, which is the usual one (it was
// drawn, so its copies are gone), costs a look at each copy's destination and writes nothing.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <systems/renderer/gpu_scene.h>

namespace engine::renderer {

using PendingGeometry = Vector<GpuScene::TerrainUpdate::GeometryCopy>;

// What is given back, as runs of the scene-wide arrays: absolute indices. A run of none is a stream
// the range does not hold.
struct GivenBack {
  struct Run {
    u64 first = 0;
    u64 count = 0;
  };
  Run clusters;   // their descriptors, LOD records and material indices
  Run vertices;   // their 16-bit positions, attributes and float positions
  Run triangles;  // their packed indices, 32-bit and 8-bit
  Run materials;  // entries of the material table
};

// Drops every copy of `pending` that lands in `given`, in place, the rest in the order they were
// staged; how many went. Allocates nothing.
u32 drop_pending_copies(PendingGeometry& pending, const GpuScene& scene,
                        const GivenBack& given) noexcept;

// The same for slot `s` of a terrain ring (`GpuScene::RingSlots`, a private type, hence the
// template), called while the slot still says what it holds.
template <class Ring>
u32 drop_chunk_copies(PendingGeometry& pending, const GpuScene& scene, const Ring& ring,
                      u32 s) noexcept {
  const auto& slot = ring.slots[s];
  GivenBack given;
  given.clusters = {u64{ring.first_cluster} + u64{s} * ring.clusters_per_slot, slot.clusters};
  given.vertices = {slot.vertices.offset, slot.vertices.count};
  given.triangles = {slot.triangles.offset, slot.triangles.count};
  return drop_pending_copies(pending, scene, given);
}

}  // namespace engine::renderer
