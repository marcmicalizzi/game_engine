#pragma once

// **A frame's geometry copies, one command for each pair of buffers** (R440; renderer.md, "What a
// frame waits for"). What was staged since the last frame — a rebuild's tiles, a tile's mesh, the
// material records a texture swap rewrites — is a list of copies in the order it was staged, a copy
// a stream a tile (`GpuScene::TerrainUpdate::geometry`). The "terrain upload" pass used to record a
// command for each; it records one for each (source, destination) pair now, the pair's regions
// handed over together, as the "record upload" pass beside it always has. The regions are the
// copies' own or neighbours joined, so the same bytes land.
//
// **Why the order may change.** The copies of one pass have no barrier between them, so they never
// had an order the device was held to, and two copies into the same bytes were never sure which
// won. The texture bound is written round that (gpu_scene_texture_bound.cpp: a swap's record takes
// an earlier copy's place, or is patched into the staged bytes of the block that covers it), and
// the slots and arena ranges that tiles and meshes are staged into are disjoint for as long as they
// are held. What nothing prevents is a range **given back and taken again between two frames** (a
// mesh admitted, retired, and another admitted into its room before a frame is drawn): its two
// copies were unordered before this too. So a pair's regions keep the order they were staged in,
// which leaves that case as it was on a card that happens to copy in order; it is not made right
// here.
//
// Nothing here makes a command list or a device: `each_geometry_run` hands the runs to its caller,
// which is how the case with no device reads them (geometry_copies_tests.cpp).

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/commands.h>
#include <domain/gfx/rhi.h>
#include <systems/renderer/gpu_scene.h>

#include <span>

namespace engine::renderer {

using GeometryCopy = GpuScene::TerrainUpdate::GeometryCopy;

// Room for `copies` copies in the two kept lists. Called every frame with the staged list's
// capacity, straight after the frame takes that list, so the lists grow in the frame the staged
// list itself grew in and in no other (renderer.md, "The frame loop allocates nothing").
void reserve_geometry_copies(u32 copies, Vector<u32>& order, Vector<gfx::BufferCopy>& regions);

// `order`: the copies' indices by source, then destination, then the order they were staged in.
// The indices are sorted and not the copies: a copy is 40 bytes, and its index is what keeps a
// pair's order without a stable sort, which allocates.
void order_geometry_copies(const Vector<GeometryCopy>& copies, Vector<u32>& order);

// True unless the pair of flights' old side is on: a command a copy, a tile staged by itself.
bool geometry_copy_runs() noexcept;

// Calls `emit(source, destination, regions)` once for each pair of buffers `copies` names, with
// every region of that pair, a copy that goes on where the one before it ended joined to it (tiles
// staged stream by stream into neighbouring ranges, chunk_batch.h). `regions` is one run's at a
// time.
template <class Emit>
void each_geometry_run(const Vector<GeometryCopy>& copies, Vector<u32>& order,
                       Vector<gfx::BufferCopy>& regions, const Emit& emit) {
  order_geometry_copies(copies, order);
  for (u32 at = 0; at < order.size();) {
    const GeometryCopy& first = copies[order[at]];
    regions.clear();
    for (; at < order.size(); ++at) {
      const GeometryCopy& copy = copies[order[at]];
      if (copy.src != first.src || copy.dst != first.dst) break;
      if (!regions.empty()) {
        gfx::BufferCopy& last = regions[regions.size() - 1];
        if (last.src_offset + last.size == copy.region.src_offset &&
            last.dst_offset + last.size == copy.region.dst_offset) {
          last.size += copy.region.size;
          continue;
        }
      }
      regions.push_back(copy.region);
    }
    emit(first.src, first.dst, std::span<const gfx::BufferCopy>(regions.data(), regions.size()));
  }
}

// The "terrain upload" pass's geometry: a command a run, or a command a copy while
// `renderer.flight_only.geometry_copy_runs` is off.
void record_geometry_copies(gfx::CommandList cb, const Vector<GeometryCopy>& copies,
                            Vector<u32>& order, Vector<gfx::BufferCopy>& regions);

}  // namespace engine::renderer
