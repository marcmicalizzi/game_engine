#pragma once

// **Tiles staged together, stream by stream** (R440; docs/subsystems/renderer.md, "What a frame
// waits for"). A tile on its own is staged as one run of the ring, its streams one after another at
// 16-byte offsets, so two tiles' positions never stand side by side there and each is a region of
// its own in the copy. The tiles one frame stages take one run instead, every tile's clusters, then
// every tile's LOD records, and so on: where the arena gave two tiles neighbouring ranges, their
// bytes are neighbours in the ring too, and the copies join into one region
// (src/geometry_copies.h). Five of a tile's seven streams can: the clusters and the LOD records
// stand at a slot's stride, with room between them unless a tile fills its slot.
//
// Offsets and counts alone, so a case with no device holds them (geometry_copies_tests.cpp). The
// scene's half is `GpuScene::terrain_batch_add`, `terrain_batch_begin` and `stage_chunk`.

#include <core/base/types.h>

namespace engine::renderer {

// Where each stream of a staging run starts, in bytes, and the run's length. The last two streams
// are empty without the ray tracing chain.
struct ChunkStreams {
  u64 clusters = 0;
  u64 lods = 0;
  u64 quantized = 0;
  u64 attributes = 0;
  u64 triangles = 0;
  u64 vertices = 0;
  u64 indices = 0;
  u64 total = 0;
};
ChunkStreams chunk_streams(u64 clusters, u64 vertices, u64 triangles, bool traced) noexcept;

// The tiles counted into a run that is not begun yet.
struct ChunkBatch {
  u32 chunks = 0;
  u64 clusters = 0;
  u64 vertices = 0;
  u64 triangles = 0;
  u64 bytes = 0;  // what they count for staged one by one: the frame's upload budget reads this
};

// A run begun: where the next tile's part of each stream goes, and how many tiles are still to come.
struct ChunkRun {
  ChunkStreams at;
  u32 left = 0;

  ChunkStreams take(u64 clusters, u64 vertices, u64 triangles) noexcept;
};

}  // namespace engine::renderer
