#pragma once

// **A frame's geometry copies, one command for each pair of buffers** (R440; renderer.md, "A
// frame's geometry copies, one command a pair of buffers"). What was staged since the last frame —
// a rebuild's tiles, a tile's mesh, the material records a texture swap rewrites — is a list of
// copies in the order it was staged, a copy a stream a tile (`GpuScene::TerrainUpdate::geometry`).
// The "terrain upload" pass records a command for each. With
// `renderer.flight_only.geometry_copy_runs`, off until a pair of flights has shown a saving, it
// records one for each (source, destination) pair, the pair's regions handed over together, as the
// "record upload" pass beside it always has. The regions are the copies' own.
//
// **When the order may change: when no two copies write the same byte**, which is checked and not
// assumed. The ranges that tiles and meshes hold are disjoint, a range given back takes its pending
// copies with it (pending_copies.h), and the texture bound never adds a second copy of a record
// (gpu_scene_texture_bound.cpp), so no walk of the scene is known to stage such a pair. Were one
// staged, nothing would order the two on the device, and a sort by buffers could put the stale one
// last (the two have different sources when the ring filled up between them). So a list with such a
// pair is recorded as it was staged, a command a copy: what the pass does with the runs off.
//
// Nothing here makes a command list or a device: `each_geometry_run` hands the runs to its caller,
// which is how the cases with no device read them (geometry_copies_tests.cpp).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/rhi.h>
#include <systems/renderer/gpu_scene.h>

#include <span>

namespace engine::renderer {

using GeometryCopy = GpuScene::TerrainUpdate::GeometryCopy;

// Room for `copies` copies in the two kept lists, where runs are recorded; with them off the lists
// hold nothing and stay as they are. Called every frame with the staged list's capacity, straight
// after the frame takes that list, so the lists grow in the frame the staged list itself grew in
// and in no other (renderer.md, "The frame loop allocates nothing").
void ready_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions);
// The same whatever the tunable says.
void reserve_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions);

// `order`: the copies' indices by destination, then source, then offset in the destination. False,
// and `order` is of no use, when two of the copies write the same byte. No copy is empty (whoever
// stages one leaves those out). The indices are sorted and not the copies, which are 40 bytes.
[[nodiscard]] bool order_geometry_copies(const Vector<GeometryCopy>& copies, Vector<u32>& order);

// Calls `emit(source, destination, regions)` once for each pair of buffers `copies` names, with
// every region of that pair; or, when two of them write the same byte, once for each copy in the
// order they were staged. `regions` is one run's at a time.
template <class Emit>
void each_geometry_run(const Vector<GeometryCopy>& copies, Vector<u32>& order,
                       Vector<gfx::BufferCopy>& regions, const Emit& emit) {
  if (!order_geometry_copies(copies, order)) {
    for (const GeometryCopy& copy : copies)
      emit(copy.src, copy.dst, std::span<const gfx::BufferCopy>(&copy.region, 1));
    return;
  }
  for (u32 at = 0; at < order.size();) {
    const GeometryCopy& first = copies[order[at]];
    regions.clear();
    for (; at < order.size(); ++at) {
      const GeometryCopy& copy = copies[order[at]];
      if (copy.src != first.src || copy.dst != first.dst) break;
      regions.push_back(copy.region);
    }
    emit(first.src, first.dst, std::span<const gfx::BufferCopy>(regions.data(), regions.size()));
  }
}

// The "terrain upload" pass's geometry: a command a run, or a command a copy while
// `renderer.flight_only.geometry_copy_runs` is off. Nothing for an empty list.
void record_geometry_copies(gfx::CommandList cb, const Vector<GeometryCopy>& copies,
                            Vector<u32>& order, Vector<gfx::BufferCopy>& regions);

}  // namespace engine::renderer
