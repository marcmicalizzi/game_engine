// R440 (renderer.md, "What a frame waits for"): a frame's geometry copies as one command a pair of
// buffers, with no device. A frame's list as the scene stages it — a rebuild's tiles, a tile's mesh
// with its materials, a texture swap's records, out of the staging ring and out of buffers of their
// own — is shuffled, and its runs, carried out on bytes here, leave every destination as the copies
// one by one leave it: each pair of buffers in one run, each copy in it once. The handles are made
// from bits, which only a test with no device may do: nothing here reaches a backend.

#include "../src/geometry_copies.h"

#include <core/memory/memory.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/chunk_batch.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <random>
#include <span>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// The buffers a frame copies between: two sources, then a destination a stream.
enum CopyBuffer : u32 {
  k_ring,
  k_own,
  k_clusters,
  k_lods,
  k_quantized,
  k_attributes,
  k_triangles,
  k_vertices,
  k_indices8,
  k_cluster_materials,
  k_materials,
  k_buffers
};

// Out of the enumerators' order, so that a sort by bits is not the order they are staged in.
gfx::BufferHandle handle_of(u32 buffer) {
  return gfx::BufferHandle{u64{0x1000} + (buffer * 7u) % 31u};
}

u32 buffer_of(gfx::BufferHandle handle) {
  for (u32 b = 0; b < k_buffers; ++b)
    if (handle_of(b) == handle) return b;
  return k_buffers;
}

// The device's memory, as bytes.
struct Memory {
  std::vector<u8> bytes[k_buffers];

  void copy(gfx::BufferHandle src, gfx::BufferHandle dst, const gfx::BufferCopy& r) {
    const u32 from = buffer_of(src);
    const u32 to = buffer_of(dst);
    REQUIRE(from < k_buffers);
    REQUIRE(to < k_buffers);
    REQUIRE(r.size > 0);  // a copy command may not name an empty region
    REQUIRE(r.src_offset + r.size <= bytes[from].size());
    REQUIRE(r.dst_offset + r.size <= bytes[to].size());
    std::memcpy(bytes[to].data() + r.dst_offset, bytes[from].data() + r.src_offset, r.size);
  }
};

// Stages as the scene does: a stream after another at 16-byte offsets into a source, and in each
// destination the next bytes nobody has taken, or a slot's when the stream is laid out by slots.
struct Stager {
  Vector<GeometryCopy> copies;
  u64 taken[k_buffers] = {};

  void add(u32 src, u32 dst, u64 size, u64 stride = 0) {
    if (size == 0) return;
    copies.push_back(GeometryCopy{handle_of(src), handle_of(dst),
                                  gfx::BufferCopy{taken[src], taken[dst], size}});
    taken[src] = (taken[src] + size + 15) & ~u64{15};
    taken[dst] += std::max(size, stride);
  }

  void streams(u32 src, u64 clusters, u64 vertices, u64 triangles, u64 slot_clusters) {
    add(src, k_clusters, clusters * sizeof(geometry::ClusterDesc),
        slot_clusters * sizeof(geometry::ClusterDesc));
    add(src, k_lods, clusters * sizeof(geometry::ClusterLodDesc),
        slot_clusters * sizeof(geometry::ClusterLodDesc));
    add(src, k_quantized, vertices * 6);
    add(src, k_attributes, vertices * sizeof(geometry::VertexAttributes));
    add(src, k_triangles, triangles * sizeof(u32));
    add(src, k_vertices, vertices * sizeof(Vec3));
    add(src, k_indices8, triangles * 3);
  }

  Memory memory(std::mt19937& rng) const {
    Memory m;
    for (u32 b = 0; b < k_buffers; ++b) {
      m.bytes[b].assign(static_cast<usize>(taken[b]), u8{0});
      if (b > k_own) continue;
      for (u8& byte : m.bytes[b])
        byte = static_cast<u8>(rng() & 0xffu);
    }
    return m;
  }
};

// A frame's worth: 81 tiles through the ring (an ordinary rebuild on the endless desert), three
// more that did not fit it, two meshes with their materials, and a swap's records.
Stager a_frame(std::mt19937& rng) {
  Stager s;
  const auto between = [&rng](u32 least, u32 most) {
    return u64{least + static_cast<u32>(rng()) % (most - least + 1u)};
  };
  for (u32 tile = 0; tile < 84; ++tile)
    s.streams(tile < 81 ? k_ring : k_own, between(1, 9), between(9, 300), between(1, 500), 12);
  for (u32 mesh = 0; mesh < 2; ++mesh) {
    const u64 clusters = between(4, 20);
    s.streams(k_ring, clusters,between(100, 900), between(100, 1'500), clusters);
    s.add(k_ring, k_cluster_materials, clusters * sizeof(u32));
    s.add(k_ring, k_materials, between(1, 4) * sizeof(gfx::ResolveMaterial));
  }
  for (u32 record = 0; record < 5; ++record)
    s.add(k_ring, k_materials, sizeof(gfx::ResolveMaterial));
  return s;
}

}  // namespace

TEST_CASE("geometry copies: a shuffled frame's runs land the bytes its copies land") {
  std::mt19937 rng(440);
  Stager staged = a_frame(rng);
  for (u32 round = 0; round < 8; ++round) {
    if (round > 0) std::shuffle(staged.copies.begin(), staged.copies.end(), rng);
    Memory one_by_one = staged.memory(rng);
    Memory by_runs = one_by_one;
    std::vector<std::pair<u64, u64>> pairs;  // the pairs of buffers the copies name
    for (const GeometryCopy& c : staged.copies) {
      one_by_one.copy(c.src, c.dst, c.region);
      const std::pair<u64, u64> pair{c.src.bits(), c.dst.bits()};
      if (std::find(pairs.begin(), pairs.end(), pair) == pairs.end()) pairs.push_back(pair);
    }
    Vector<u32> order;
    Vector<gfx::BufferCopy> regions;
    u32 commands = 0;
    u32 handed = 0;  // regions, never more than the copies: the swap's records join one another
    u64 copied = 0;
    std::vector<std::pair<u64, u64>> met;
    each_geometry_run(staged.copies, order, regions,
                      [&](gfx::BufferHandle src, gfx::BufferHandle dst,
                          std::span<const gfx::BufferCopy> run) {
                        ++commands;
                        handed += static_cast<u32>(run.size());
                        const std::pair<u64, u64> pair{src.bits(), dst.bits()};
                        CHECK(std::find(met.begin(), met.end(), pair) == met.end());
                        met.push_back(pair);
                        for (const gfx::BufferCopy& r : run) {
                          by_runs.copy(src, dst, r);
                          copied += r.size;
                        }
                      });
    // Nine destinations out of the ring and seven out of a buffer of a tile's own.
    CHECK(pairs.size() == 16);
    CHECK(commands == pairs.size());
    CHECK(handed <= staged.copies.size());
    u64 named = 0;
    for (const GeometryCopy& c : staged.copies)
      named += c.region.size;
    CHECK(copied == named);
    for (u32 b = 0; b < k_buffers; ++b) {
      REQUIRE(by_runs.bytes[b].size() == one_by_one.bytes[b].size());
      CHECK_MESSAGE(by_runs.bytes[b] == one_by_one.bytes[b], "buffer " << b);
    }
    // The premise: something was copied into every destination.
    for (u32 b = k_clusters; b < k_buffers; ++b)
      CHECK_MESSAGE(std::any_of(by_runs.bytes[b].begin(), by_runs.bytes[b].end(),
                                [](u8 byte) { return byte != 0; }),
                    "buffer " << b);
  }
}

// The staging ring wraps, so a later staging may stand before an earlier one in it: a pair's order
// is the list's and not the offsets'.
TEST_CASE("geometry copies: a pair's regions keep the order they were staged in") {
  Vector<GeometryCopy> copies;
  copies.push_back({handle_of(k_ring), handle_of(k_lods), gfx::BufferCopy{900, 0, 16}});
  copies.push_back({handle_of(k_ring), handle_of(k_clusters), gfx::BufferCopy{600, 64, 32}});
  copies.push_back({handle_of(k_own), handle_of(k_clusters), gfx::BufferCopy{0, 512, 32}});
  copies.push_back({handle_of(k_ring), handle_of(k_clusters), gfx::BufferCopy{0, 64, 32}});
  Vector<u32> order;
  Vector<gfx::BufferCopy> regions;
  u32 commands = 0;
  bool met = false;
  each_geometry_run(copies, order, regions,
                    [&](gfx::BufferHandle src, gfx::BufferHandle dst,
                        std::span<const gfx::BufferCopy> run) {
                      ++commands;
                      if (src != handle_of(k_ring) || dst != handle_of(k_clusters)) return;
                      met = true;
                      REQUIRE(run.size() == 2);
                      CHECK(run[0].src_offset == 600);
                      CHECK(run[1].src_offset == 0);
                    });
  CHECK(met);
  CHECK(commands == 3);
}

TEST_CASE("geometry copies: with room for the staged list, a frame's runs allocate nothing") {
  std::mt19937 rng(441);
  const Stager staged = a_frame(rng);
  Vector<u32> order;
  Vector<gfx::BufferCopy> regions;
  reserve_geometry_copies(staged.copies.capacity(), order, regions);
  u32 commands = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 frame = 0; frame < 3; ++frame) {
    reserve_geometry_copies(staged.copies.capacity(), order, regions);
    each_geometry_run(staged.copies, order, regions,
                      [&commands](gfx::BufferHandle, gfx::BufferHandle,
                                  std::span<const gfx::BufferCopy>) { ++commands; });
  }
  const u64 made = mem::allocations_on_thread() - before;
  CHECK(made == 0);
  CHECK(commands == 3 * 16);

  // And an empty list is no command.
  const Vector<GeometryCopy> none;
  commands = 0;
  each_geometry_run(none, order, regions,
                    [&commands](gfx::BufferHandle, gfx::BufferHandle,
                                std::span<const gfx::BufferCopy>) { ++commands; });
  CHECK(commands == 0);
}

// chunk_batch.h: a frame's tiles in one run of the ring, stream by stream. No two of their parts
// share a byte or leave the run, and where the arenas gave the tiles neighbouring ranges a stream
// is one region; clusters and LOD records, a slot apart, stay a region a tile.
TEST_CASE("geometry copies: tiles staged stream by stream join where their ranges are neighbours") {
  constexpr u32 k_tiles = 81;
  constexpr u64 k_slot_clusters = 12;
  struct Tile {
    u64 clusters = 0;
    u64 vertices = 0;
    u64 triangles = 0;
  };
  std::mt19937 rng(442);
  Tile tiles[k_tiles];
  Tile sum;
  u64 one_by_one = 0;
  for (Tile& t : tiles) {
    // Fewer clusters than a slot holds, so that no two tiles' clusters are neighbours.
    t = Tile{1 + rng() % (k_slot_clusters - 1), 9 + rng() % 300, 1 + rng() % 500};
    sum.clusters += t.clusters;
    sum.vertices += t.vertices;
    sum.triangles += t.triangles;
    one_by_one += chunk_streams(t.clusters, t.vertices, t.triangles, true).total;
  }
  const ChunkStreams streams = chunk_streams(sum.clusters, sum.vertices, sum.triangles, true);
  CHECK(streams.total <= one_by_one);  // what fits a tile at a time fits together
  ChunkRun run{streams, k_tiles};

  std::vector<u8> taken(static_cast<usize>(streams.total), u8{0});
  Vector<GeometryCopy> copies;
  const auto add = [&](u32 dst, u64 at, u64 dst_offset, u64 size) {
    REQUIRE(at + size <= streams.total);
    u32 shared = 0;
    for (u64 b = at; b < at + size; ++b)
      shared += taken[static_cast<usize>(b)]++;
    CHECK_MESSAGE(shared == 0, "destination " << dst << " at " << at);
    copies.push_back(
        GeometryCopy{handle_of(k_ring), handle_of(dst), gfx::BufferCopy{at, dst_offset, size}});
  };
  Tile placed;  // the arenas' next free vertex and triangle
  for (u32 i = 0; i < k_tiles; ++i) {
    const Tile& t = tiles[i];
    const ChunkStreams at = run.take(t.clusters, t.vertices, t.triangles);
    CHECK(run.left == k_tiles - 1 - i);
    const u64 slot = i * k_slot_clusters;
    add(k_clusters, at.clusters, slot * sizeof(geometry::ClusterDesc),
        t.clusters * sizeof(geometry::ClusterDesc));
    add(k_lods, at.lods, slot * sizeof(geometry::ClusterLodDesc),
        t.clusters * sizeof(geometry::ClusterLodDesc));
    add(k_quantized, at.quantized, placed.vertices * 6, t.vertices * 6);
    add(k_attributes, at.attributes, placed.vertices * sizeof(geometry::VertexAttributes),
        t.vertices * sizeof(geometry::VertexAttributes));
    add(k_triangles, at.triangles, placed.triangles * sizeof(u32), t.triangles * sizeof(u32));
    add(k_vertices, at.vertices, placed.vertices * sizeof(Vec3), t.vertices * sizeof(Vec3));
    add(k_indices8, at.indices, placed.triangles * 3, t.triangles * 3);
    placed.vertices += t.vertices;
    placed.triangles += t.triangles;
  }

  Vector<u32> order;
  Vector<gfx::BufferCopy> regions;
  u32 commands = 0;
  each_geometry_run(
      copies, order, regions,
      [&](gfx::BufferHandle, gfx::BufferHandle dst, std::span<const gfx::BufferCopy> joined) {
        ++commands;
        const u32 stream = buffer_of(dst);
        const bool by_slots = stream == k_clusters || stream == k_lods;
        CHECK_MESSAGE(joined.size() == (by_slots ? k_tiles : 1u), "destination " << stream);
      });
  CHECK(commands == 7);

  // Without the chain's two streams a run ends where they would have begun.
  const ChunkStreams untraced = chunk_streams(sum.clusters, sum.vertices, sum.triangles, false);
  CHECK(untraced.vertices == streams.vertices);
  CHECK(untraced.total == streams.vertices);
}
