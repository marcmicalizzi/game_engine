// R440 (renderer.md, "A frame's geometry copies, one command a pair of buffers"): the runs, with no
// device. A frame's list as the scene stages it — a rebuild's tiles, a tile's mesh with its
// materials, a texture swap's records, out of the staging ring and out of buffers of their own — is
// shuffled, and its runs, carried out on bytes here, leave every destination as the copies one by
// one leave it: each pair of buffers in one run, each copy in it once. A list with two copies into
// the same bytes is not put into runs at all, and the runs are off by default. The handles are made
// from bits, which only a test with no device may do: nothing here reaches a backend.

#include "../src/geometry_copies.h"

#include <core/memory/memory.h>
#include <domain/geometry/cluster.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/tunables/tunables.h>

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
    s.streams(k_ring, clusters, between(100, 900), between(100, 1'500), clusters);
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
    u32 copied = 0;
    std::vector<std::pair<u64, u64>> met;
    each_geometry_run(staged.copies, order, regions,
                      [&](gfx::BufferHandle src, gfx::BufferHandle dst,
                          std::span<const gfx::BufferCopy> run) {
                        ++commands;
                        copied += static_cast<u32>(run.size());
                        const std::pair<u64, u64> pair{src.bits(), dst.bits()};
                        CHECK(std::find(met.begin(), met.end(), pair) == met.end());
                        met.push_back(pair);
                        for (const gfx::BufferCopy& r : run)
                          by_runs.copy(src, dst, r);
                      });
    // Nine destinations out of the ring and seven out of a buffer of a tile's own.
    CHECK(pairs.size() == 16);
    CHECK(commands == pairs.size());
    CHECK(copied == staged.copies.size());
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

// Two copies that share bytes, the stale one staged first. No walk of the scene is known to stage
// such a list, since a range given back takes its pending copies with it (pending_copies.h); this
// holds the guard. The list is recorded as it was staged, a command a copy, so the later one is
// still the last.
TEST_CASE("geometry copies: two copies into the same bytes leave the list as it was staged") {
  struct Overlap {
    u32 stale;  // the source of the copy staged first
    u32 later;
    u64 stale_at;  // where each lands, 32 bytes long
    u64 later_at;
  };
  // Either source first, since a sort by buffers gets one of the two right; then one source, the
  // later copy sharing only its last bytes with the stale one.
  const Overlap overlaps[] = {
      {k_own, k_ring, 64, 64}, {k_ring, k_own, 64, 64}, {k_ring, k_ring, 64, 40}};
  std::mt19937 rng(442);
  for (const Overlap& o : overlaps) {
    Vector<GeometryCopy> copies;
    copies.push_back({handle_of(k_ring), handle_of(k_lods), gfx::BufferCopy{0, 0, 16}});
    copies.push_back(
        {handle_of(o.stale), handle_of(k_clusters), gfx::BufferCopy{32, o.stale_at, 32}});
    copies.push_back({handle_of(k_ring), handle_of(k_lods), gfx::BufferCopy{16, 16, 16}});
    copies.push_back(
        {handle_of(o.later), handle_of(k_clusters), gfx::BufferCopy{128, o.later_at, 32}});
    Memory one_by_one;
    for (u32 b = 0; b < k_buffers; ++b) {
      one_by_one.bytes[b].assign(256, u8{0});
      if (b > k_own) continue;
      for (u8& byte : one_by_one.bytes[b])
        byte = static_cast<u8>(rng() & 0xffu);
    }
    Memory by_runs = one_by_one;
    for (const GeometryCopy& c : copies)
      one_by_one.copy(c.src, c.dst, c.region);
    Vector<u32> order;
    Vector<gfx::BufferCopy> regions;
    u32 commands = 0;
    each_geometry_run(copies, order, regions,
                      [&](gfx::BufferHandle src, gfx::BufferHandle dst,
                          std::span<const gfx::BufferCopy> run) {
                        REQUIRE(commands < copies.size());
                        const GeometryCopy& staged = copies[commands++];
                        CHECK(src.bits() == staged.src.bits());
                        CHECK(dst.bits() == staged.dst.bits());
                        REQUIRE(run.size() == 1);
                        CHECK(run[0].src_offset == staged.region.src_offset);
                        CHECK(run[0].dst_offset == staged.region.dst_offset);
                        by_runs.copy(src, dst, run[0]);
                      });
    CHECK(commands == copies.size());
    CHECK(by_runs.bytes[k_clusters] == one_by_one.bytes[k_clusters]);
    CHECK(by_runs.bytes[k_lods] == one_by_one.bytes[k_lods]);
  }
}

// Off is the pass as it was: a command a copy, and not even the two lists held.
TEST_CASE("geometry copies: the runs are off by default and then hold no list") {
  tunables::Tunable* const runs = tunables::find("renderer.flight_only.geometry_copy_runs");
  REQUIRE(runs != nullptr);
  REQUIRE(runs->kind() == tunables::Kind::Bool);
  CHECK_FALSE(static_cast<const tunables::Bool*>(runs)->default_value());
  struct Restore {
    tunables::Tunable* tunable;
    ~Restore() { tunable->reset(); }
  } const restore{runs};
  runs->reset();
  Vector<u32> order;
  Vector<gfx::BufferCopy> regions;
  ready_geometry_copies(600, order, regions);
  CHECK(order.capacity() == 0);
  CHECK(regions.capacity() == 0);
  REQUIRE(tunables::apply_overrides("renderer.flight_only.geometry_copy_runs=true"));
  ready_geometry_copies(600, order, regions);
  CHECK(order.capacity() >= 600);
  CHECK(regions.capacity() >= 600);
}

TEST_CASE("geometry copies: with room for the staged list, a frame's runs allocate nothing") {
  std::mt19937 rng(441);
  const Stager staged = a_frame(rng);
  Vector<u32> order;
  Vector<gfx::BufferCopy> regions;
  reserve_geometry_copies(staged.copies.capacity(), order, regions);
  u32 copied = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 frame = 0; frame < 3; ++frame) {
    reserve_geometry_copies(staged.copies.capacity(), order, regions);
    each_geometry_run(staged.copies, order, regions,
                      [&copied](gfx::BufferHandle, gfx::BufferHandle,
                                std::span<const gfx::BufferCopy> run) {
                        copied += static_cast<u32>(run.size());
                      });
  }
  const u64 made = mem::allocations_on_thread() - before;
  CHECK(made == 0);
  CHECK(copied == 3 * staged.copies.size());

  // And an empty list is no command.
  const Vector<GeometryCopy> none;
  u32 commands = 0;
  each_geometry_run(none, order, regions,
                    [&commands](gfx::BufferHandle, gfx::BufferHandle,
                                std::span<const gfx::BufferCopy>) { ++commands; });
  CHECK(commands == 0);
}
