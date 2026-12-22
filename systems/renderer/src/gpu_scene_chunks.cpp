// The staging of a terrain level's tiles: where a tile's streams go in the ring, and the tiles of
// one frame staged as one run (R440; chunk_batch.h has why). `GpuScene::stage_chunk` writes them.
#include <core/base/assert.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <systems/renderer/chunk_batch.h>
#include <systems/renderer/gpu_scene.h>

#include <geometry_copies.h>
#include <initializer_list>

namespace engine::renderer {

ChunkStreams chunk_streams(u64 clusters, u64 vertices, u64 triangles, bool traced) noexcept {
  const auto aligned = [](u64 v) { return (v + 15) & ~u64{15}; };
  ChunkStreams out;
  out.lods = aligned(clusters * sizeof(geometry::ClusterDesc));
  out.quantized = aligned(out.lods + clusters * sizeof(geometry::ClusterLodDesc));
  out.attributes = aligned(out.quantized + vertices * 6);
  out.triangles = aligned(out.attributes + vertices * sizeof(geometry::VertexAttributes));
  out.vertices = aligned(out.triangles + triangles * sizeof(u32));
  out.indices = aligned(out.vertices + (traced ? vertices * sizeof(Vec3) : 0));
  out.total = aligned(out.indices + (traced ? triangles * 3 : 0));
  return out;
}

ChunkStreams ChunkRun::take(u64 clusters, u64 vertices, u64 triangles) noexcept {
  ENGINE_ASSERT(left > 0, "a tile staged past the ones its run was begun for");
  const ChunkStreams out = at;
  at.clusters += clusters * sizeof(geometry::ClusterDesc);
  at.lods += clusters * sizeof(geometry::ClusterLodDesc);
  at.quantized += vertices * 6;
  at.attributes += vertices * sizeof(geometry::VertexAttributes);
  at.triangles += triangles * sizeof(u32);
  at.vertices += vertices * sizeof(Vec3);  // not read without the chain, as `indices` is not
  at.indices += triangles * 3;
  --left;
  return out;
}

u64 GpuScene::chunk_staging_bytes(const TerrainChunk& chunk) const noexcept {
  const geometry::ClusterMesh& mesh = chunk.lod.mesh;
  return chunk_streams(mesh.clusters.size(), mesh.vertices.size(), mesh.triangles.size(),
                       ray_tracing_)
      .total;
}

bool GpuScene::terrain_chunk_fits(const TerrainChunk& chunk) const noexcept {
  return ring_fits(chunk_staging_bytes(chunk));
}

bool GpuScene::terrain_batch_add(const TerrainChunk& chunk, ChunkBatch& batch) const noexcept {
  if (!geometry_copy_runs()) return false;  // the pair of flights' old side: a tile a run
  const geometry::ClusterMesh& mesh = chunk.lod.mesh;
  ChunkBatch next = batch;
  ++next.chunks;
  next.clusters += mesh.clusters.size();
  next.vertices += mesh.vertices.size();
  next.triangles += mesh.triangles.size();
  next.bytes += chunk_staging_bytes(chunk);
  if (!ring_fits(chunk_streams(next.clusters, next.vertices, next.triangles, ray_tracing_).total))
    return false;
  batch = next;
  return true;
}

bool GpuScene::terrain_batch_begin(const ChunkBatch& batch) noexcept {
  ENGINE_ASSERT(chunk_run_.left == 0, "a run of tiles begun inside another");
  ChunkStreams at = chunk_streams(batch.clusters, batch.vertices, batch.triangles, ray_tracing_);
  u64 base = 0;
  if (batch.chunks == 0 || !ring_take(at.total, base)) return false;
  for (u64* offset : {&at.clusters, &at.lods, &at.quantized, &at.attributes, &at.triangles,
                      &at.vertices, &at.indices})
    *offset += base;
  chunk_run_ = ChunkRun{at, batch.chunks};
  return true;
}

}  // namespace engine::renderer
