// What the texture residency's frames may use, held as arithmetic (roadmap W169; docs/subsystems/
// texture.md, "Stage 3: the bytes go back to the device", item 7; src/texture_bound_reserve.h).
// Made-up textures and no device: the bounds are what gpu_scene_texture_bound.cpp reserves by, and
// a list reserved to one never grows, so a frame that swaps textures allocates nothing. The same
// rule with real images is texture_tests.cpp's and engine-view's flight's
// (`engine_view.frame_loop_ceiling`). What a tile's admission adds under a ceiling (W385, item 8)
// is held at the end: its bounds, the ring it shares with the swaps, and the lists of who names a
// held texture; with real meshes it is mesh_texture_tests.cpp's.
#include "../src/texture_bound_names.h"
#include "../src/texture_bound_reserve.h"

#include <core/containers/vector.h>
#include <core/memory/memory.h>

#include <doctest/doctest.h>

#include <algorithm>

using namespace engine;
using namespace engine::renderer;

namespace {

// A fixed sequence, the same on every run and compiler.
struct Draws {
  u64 state = 0x9e3779b97f4a7c15ull;
  u32 below(u32 n) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return static_cast<u32>((state >> 32) % n);
  }
};

}  // namespace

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

TEST_CASE("texture reserve: a tile's admission is bounded by the rooms it takes from") {
  // Five streams of the clusters, two the ray tracing chain reads, and the clusters' materials with
  // the records: a copy more in `admit_mesh` is one more here.
  CHECK(k_mesh_copies == 5 + 2 + 2);
  CHECK(mesh_arrival_copies(4096, 100000) == 4096 * k_mesh_copies);
  CHECK(mesh_arrival_copies(4096, 300) == 300 * k_mesh_copies);  // a mesh has a cluster at least
  CHECK(mesh_arrival_copies(0, 300) == 0);
  CHECK(texture_arrival_uploads(1024) == 2048);
  CHECK(k_mesh_textures_a_material == 5);
  // The ring: the swaps' alone with no arrivals, none with no held texture, and otherwise twice
  // the largest swap and the arrivals together.
  CHECK(texture_shared_ring_bytes(1000, 0) == texture_ring_bytes(1000));
  CHECK(texture_shared_ring_bytes(0, 4096) == 0);
  CHECK(texture_shared_ring_bytes(1000, 4096) == 2 * (1000 + 4096));
}

// The ring shared with arrivals (W385): swaps of every size up to the largest, each asking for its
// bytes and the arrivals' together as the residency does, between arrivals in pieces of every size
// that come to no more than their part over the frames that can be in flight. No arrival is ever
// refused, so none makes a buffer of its own; a swap may wait, and swaps still go through. The same
// run with swaps that ask for their own bytes alone, on the ring that is twice the largest, does
// refuse an arrival, which is what the part is for.
TEST_CASE("texture reserve: arrivals beside swaps always find room in the shared ring") {
  constexpr u64 k_step = 16;
  constexpr u32 k_in_flight = 4;                // frames whose bytes the ring still holds
  constexpr u32 k_arrival_steps = 16;           // a frame's arrivals, at the most
  constexpr u32 k_largest_steps = 96;
  constexpr u64 k_arrivals = k_in_flight * k_arrival_steps * k_step;
  constexpr u64 k_largest = k_largest_steps * k_step;
  struct Told {
    u32 arrivals = 0;
    u32 refused = 0;
    u32 swaps = 0;
    u32 waited = 0;
  };
  const auto run = [&](u64 ring, u64 beside) {
    Told told;
    Draws draws;
    u64 head = 0;
    u64 tail = 0;
    u64 ends[k_in_flight] = {};
    const auto take = [&](u64 bytes) {
      if (!staging_ring_fits(ring, head, tail, bytes)) return false;
      const u64 at = head % ring;
      if (at + bytes > ring) head += ring - at;
      head += bytes;
      return true;
    };
    for (u32 frame = 0; frame < 20000; ++frame) {
      // The frame that last had this place is done, and every one before it.
      tail = std::max(tail, ends[frame % k_in_flight]);
      u32 left = draws.below(4) == 0 ? 0u : draws.below(k_arrival_steps + 1);
      while (left != 0) {
        const u32 piece = 1 + draws.below(left);
        left -= piece;
        ++told.arrivals;
        told.refused += take(piece * k_step) ? 0u : 1u;
      }
      for (u32 s = draws.below(3); s != 0; --s) {
        const u64 bytes = (1 + draws.below(k_largest_steps)) * k_step;
        if (staging_ring_fits(ring, head, tail, bytes + beside) && take(bytes)) {
          ++told.swaps;
        } else {
          ++told.waited;
        }
      }
      ends[frame % k_in_flight] = head;
    }
    return told;
  };
  const Told shared = run(texture_shared_ring_bytes(k_largest, k_arrivals), k_arrivals);
  MESSAGE("shared: " << shared.arrivals << " arrivals, " << shared.refused << " refused; "
                     << shared.swaps << " swaps, " << shared.waited << " waited");
  CHECK(shared.arrivals > 10000);
  CHECK(shared.refused == 0);
  CHECK(shared.swaps > 1000);
  const Told alone = run(texture_ring_bytes(k_largest), 0);
  MESSAGE("the swaps' ring alone: " << alone.refused << " of " << alone.arrivals << " refused");
  CHECK(alone.refused > 0);
}

// Who names each held texture (W385), against the same kept the plain way: records take a texture
// in some of their slots, a texture in two of them once, and give them up again, their places
// reused. The walks and the counts agree after every step, and once the records are reserved
// nothing is allocated.
TEST_CASE("texture reserve: the lists of who names a texture hold what was named, reserved once") {
  constexpr u32 k_textures = 7;
  constexpr u32 k_records = 40;
  TextureNames names;
  names.create(k_textures);
  names.reserve(k_records);
  u32 slots[k_records][TextureNames::k_slots];
  bool in[k_records] = {};
  for (u32 r = 0; r < k_records; ++r)
    for (u32 k = 0; k < TextureNames::k_slots; ++k)
      slots[r][k] = TextureNames::k_none;
  Draws draws;
  u32 wrong = 0;
  u32 twice = 0;
  const u64 before = mem::allocations_on_thread();
  for (u32 round = 0; round < 4000; ++round) {
    const u32 r = draws.below(k_records);
    if (in[r]) {
      names.forget(r);
      for (u32 k = 0; k < TextureNames::k_slots; ++k)
        slots[r][k] = TextureNames::k_none;
      in[r] = false;
    } else {
      for (u32 k = 0; k < TextureNames::k_slots; ++k) {
        if (draws.below(2) == 0) continue;
        slots[r][k] = draws.below(k_textures);
        for (u32 other = 0; other < k; ++other)
          twice += slots[r][other] == slots[r][k] ? 1u : 0u;
        names.name(slots[r][k], r, k);
      }
      in[r] = true;
    }
    for (u32 t = 0; t < k_textures; ++t) {
      bool walked[k_records] = {};
      u32 steps = 0;
      for (u32 n = names.first(t); n != TextureNames::k_none && steps <= k_records;
           n = names.next(n)) {
        const u32 record = TextureNames::record_of(n);
        wrong += record >= k_records || walked[record] ? 1u : 0u;
        if (record < k_records) walked[record] = true;
        ++steps;
      }
      wrong += steps == names.count(t) ? 0u : 1u;
      for (u32 record = 0; record < k_records; ++record) {
        bool named = false;
        for (u32 k = 0; k < TextureNames::k_slots; ++k)
          named = named || slots[record][k] == t;
        wrong += named == walked[record] ? 0u : 1u;
      }
    }
  }
  const u64 allocated = mem::allocations_on_thread() - before;
  CHECK(wrong == 0);
  CHECK(twice > 0);  // the premise: some record named one texture in two slots
  CHECK(allocated == 0);
}
