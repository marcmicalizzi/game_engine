// What the texture residency's frames may use, held as arithmetic (roadmap W169; docs/subsystems/
// texture.md, "Stage 3: the bytes go back to the device", item 7; src/texture_bound_reserve.h).
// Made-up textures and no device: the bounds are what gpu_scene_texture_bound.cpp reserves by, and
// a list reserved to one never grows, so a frame that swaps textures allocates nothing. The same
// rule with real images is texture_tests.cpp's and engine-view's flight's
// (`engine_view.frame_loop_ceiling`).
#include "../src/texture_bound_reserve.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>

#include <doctest/doctest.h>

#include <algorithm>

using namespace engine;
using namespace engine::renderer;

TEST_CASE("texture reserve: the bounds are what the scene holds and no more") {
  // A scene of 200 textures with every one placed: 264 pairs, 64 of them free.
  constexpr u32 k_textures = 200;
  constexpr u32 k_pairs = k_textures + k_spare_pairs;
  CHECK(texture_live_images(k_pairs) == 528);
  CHECK(texture_swap_uploads(k_pairs - k_textures) == 128);
  CHECK(texture_swap_copies(900, 0) == 900);      // no mesh room: the load's records alone
  CHECK(texture_swap_copies(900, 8192) == 9092);  // and with one, each record of its arena
  CHECK(texture_read_slots(k_textures) == 600);
  CHECK(texture_read_slots(1) == 64);
}

// The claim the residency's waiting rests on: a swap of the largest size, or any smaller, finds
// room in an empty ring of `texture_ring_bytes`, wherever the ring's head stands; and one byte
// over half the ring does not always, which is why the ring is twice the largest and not once.
TEST_CASE("texture reserve: a swap always fits a ring twice its size once the ring has emptied") {
  constexpr u64 k_step = 16;  // what a staging is rounded up to
  constexpr u64 k_largest = 64 * k_step;
  constexpr u64 k_ring = texture_ring_bytes(k_largest);
  u32 refused = 0;
  u32 larger_refused = 0;
  for (u64 head = 0; head < 2 * k_ring; head += k_step) {
    for (u64 bytes = k_step; bytes <= k_largest; bytes += k_step)
      refused += staging_ring_fits(k_ring, head, head, bytes) ? 0u : 1u;
    larger_refused += staging_ring_fits(k_ring, head, head, k_largest + k_step) ? 0u : 1u;
  }
  CHECK(refused == 0);
  CHECK(larger_refused > 0);
  // Held bytes are never given out twice: with the front half still read, a second swap fits once
  // and a third does not.
  CHECK(staging_ring_fits(k_ring, k_largest, 0, k_largest));
  CHECK_FALSE(staging_ring_fits(k_ring, 2 * k_largest, 0, k_step));
  CHECK_FALSE(staging_ring_fits(k_ring, 0, 0, 0));
  CHECK_FALSE(staging_ring_fits(k_ring, 0, 0, k_ring + k_step));
  CHECK_FALSE(staging_ring_fits(0, 0, 0, k_step));
}

// The residency's reads on made-up textures: every texture asks every frame it has none under way,
// the reader takes the newest first and brings a few, and the frame admits as few as one, so the
// asks run into the bound. No list passes what it was reserved to, nothing is allocated, and once
// the asking stops every read is admitted or dropped and the count is zero again.
TEST_CASE("texture reserve: reads in flight never pass the lists' reserve, and allocate nothing") {
  constexpr u32 k_textures = 40;
  constexpr u32 k_kinds = 4;  // a promotion, a finer one asked behind it, a demotion and a move
  struct Asked {
    u32 texture = 0;
    u32 kind = 0;
  };
  TextureReads reads;
  reads.bound = texture_read_slots(k_textures);
  REQUIRE(reads.bound < k_textures * k_kinds);  // the premise: the asks can pass the bound
  Vector<Asked> queue;
  Vector<Asked> done;
  Vector<Asked> taken;
  queue.reserve(reads.bound);
  done.reserve(reads.bound);
  taken.reserve(reads.bound);
  Vector<u8> under_way(k_textures * k_kinds, u8{0});
  const u32 capacities[3] = {queue.capacity(), done.capacity(), taken.capacity()};
  u32 waited = 0;
  u32 most = 0;
  u32 admitted = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 frame = 0; frame < 4000; ++frame) {
    for (const Asked& read : done)
      taken.push_back(read);
    done.clear();
    if (frame < 2000) {
      for (u32 a = 0; a < k_textures * k_kinds; ++a) {
        if (under_way[a] != 0) continue;
        if (reads.full()) {
          ++waited;
          continue;
        }
        reads.ask();
        under_way[a] = 1;
        queue.push_back(Asked{a / k_kinds, a % k_kinds});
      }
    }
    const u32 admits = std::min(1 + frame % 3, taken.size());
    u32 kept = 0;
    for (u32 r = 0; r < taken.size(); ++r) {
      if (r < admits) {
        under_way[taken[r].texture * k_kinds + taken[r].kind] = 0;
        ++admitted;
      } else {
        taken[kept++] = taken[r];
      }
    }
    reads.settle(taken.size() - kept);
    taken.resize(kept);
    for (u32 r = frame % 5; r > 0 && !queue.empty(); --r) {
      done.push_back(queue.back());
      queue.pop_back();
    }
    most = std::max(most, reads.in_flight);
    if (queue.size() + done.size() + taken.size() != reads.in_flight) break;
  }
  const u64 allocated = mem::allocations_on_thread() - before;
  CHECK(allocated == 0);
  CHECK(queue.size() + done.size() + taken.size() == reads.in_flight);
  CHECK(waited > 0);
  CHECK(most == reads.bound);
  CHECK(admitted > reads.bound);
  CHECK(reads.in_flight == 0);
  CHECK(queue.capacity() == capacities[0]);
  CHECK(done.capacity() == capacities[1]);
  CHECK(taken.capacity() == capacities[2]);
}
