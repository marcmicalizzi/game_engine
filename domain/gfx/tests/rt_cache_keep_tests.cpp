// What a frame short of both its cluster structure cache and its own set keeps (rt_cache_keep.h;
// R190; docs/subsystems/gfx.md, "The keep rule past the cache"): no device. The keyed cache passes
// run the same rule (clas_records_cache_keyed.slang), and rt_cache_keyed_tests.cpp holds the two
// together on a device.

#include <domain/gfx/rt_cache_keep.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <random>
#include <vector>

using namespace engine;
using namespace engine::gfx;

namespace {

// A frame as the rule sees it, and the instance each reference came from, which the rule does not.
struct Frame {
  std::vector<RtCacheReference> references;
  std::vector<u32> instance;  // per reference
  std::vector<u8> classes;    // per structure
  u32 instances = 0;
};

struct Kept {
  std::vector<u8> kept;
  RtCacheKeepResult result;
};

Kept keep(const Frame& f, const RtCacheRoom& room) {
  Kept k;
  k.kept.assign(f.classes.size(), u8{0xcd});
  k.result = rt_cache_keep(f.references, f.classes, room, k.kept);
  return k;
}

// The structures the kept set takes of each class, counted from the answers and not the result.
void count_kept(const Frame& f, const Kept& k, u32 (&out)[2]) {
  out[0] = out[1] = 0;
  for (usize s = 0; s < f.classes.size(); ++s)
    out[f.classes[s]] += k.kept[s];
}

u32 past(const u32 (&n)[2], const RtCacheRoom& room) {
  u32 p = 0;
  for (u32 c = 0; c < 2; ++c)
    p += n[c] > room.slots[c] ? n[c] - room.slots[c] : 0u;
  return p;
}

// Instances of a few meshes, each instance some of its mesh's structures, drawn and caster forms
// (even and odd) ranked apart; ranks from a small range, so many are equal. A mesh no instance
// takes leaves structures that nothing references.
Frame random_frame(u32 instances, u32 meshes, bool two_classes, u32 seed) {
  std::mt19937 rng(seed);
  const auto below = [&rng](u32 bound) { return static_cast<u32>(rng() % bound); };
  Frame f;
  f.instances = instances;
  std::vector<u32> first(meshes + 1, 0u);
  for (u32 m = 0; m < meshes; ++m)
    first[m + 1] = first[m] + 2 * (4 + below(40));
  f.classes.resize(first[meshes]);
  for (u8& c : f.classes)
    c = two_classes && below(3) == 0 ? u8{1} : u8{0};
  for (u32 i = 0; i < instances; ++i) {
    const u32 mesh = below(meshes);
    const u32 q = below(200);
    const RtKeepKey key{q, below(65536)};
    for (u32 s = first[mesh]; s < first[mesh + 1]; ++s) {
      if (below(3) == 0) continue;
      f.references.push_back({s, rt_cache_rank(key, s % 2 != 0, true, true)});
      f.instance.push_back(i);
    }
  }
  return f;
}

}  // namespace

TEST_CASE("rt cache keep: the kept set is the longest prefix of the ranks that has a place") {
  u32 short_frames = 0;
  for (const bool two_classes : {false, true}) {
    for (u32 seed = 0; seed < 12; ++seed) {
      const Frame f = random_frame(60 + 10 * seed, 9, two_classes, 190u + seed);
      std::vector<u32> ranks(f.classes.size(), 0xffffffffu);
      for (const RtCacheReference& r : f.references)
        ranks[r.structure] = std::min(ranks[r.structure], r.rank);
      u32 wanted[2] = {0, 0};
      for (usize s = 0; s < ranks.size(); ++s)
        wanted[f.classes[s]] += ranks[s] != 0xffffffffu ? 1u : 0u;
      for (u32 step = 0; step <= 12; ++step) {
        RtCacheRoom room;
        room.slots[0] = wanted[0] * (step % 5) / 5;
        room.slots[1] = wanted[1] * (step % 4) / 3;
        room.room = (wanted[0] + wanted[1]) * step / 12;
        const Kept k = keep(f, room);
        CHECK(k.result.wanted[0] == wanted[0]);
        CHECK(k.result.wanted[1] == wanted[1]);
        CHECK(k.result.is_short == (past(wanted, room) > room.room));
        u32 most_kept = 0;
        u32 least_dropped = 0xffffffffu;
        for (usize s = 0; s < ranks.size(); ++s) {
          if (ranks[s] == 0xffffffffu) {
            CHECK(k.kept[s] == 0);
          } else if (k.kept[s] != 0) {
            most_kept = std::max(most_kept, ranks[s] + 1);
          } else {
            least_dropped = std::min(least_dropped, ranks[s]);
          }
        }
        // A prefix, equal ranks together: every kept one ranked below every dropped one.
        CHECK(most_kept <= least_dropped);
        // What is kept has a place, and with the next rank it would not.
        u32 kept[2] = {};
        count_kept(f, k, kept);
        CHECK(past(kept, room) <= room.room);
        if (k.result.is_short) {
          ++short_frames;
          CHECK(k.result.cut == least_dropped);
          u32 with[2] = {kept[0], kept[1]};
          for (usize s = 0; s < ranks.size(); ++s)
            with[f.classes[s]] += ranks[s] == least_dropped ? 1u : 0u;
          CHECK(past(with, room) > room.room);
        } else {
          CHECK(least_dropped == 0xffffffffu);
          CHECK(k.result.cut == k_rt_cache_ranks);
        }
        // The words, from the counts.
        CHECK(k.result.kept[0] == kept[0]);
        CHECK(k.result.kept[1] == kept[1]);
        CHECK(k.result.unbuilt == wanted[0] + wanted[1] - kept[0] - kept[1]);
        CHECK(k.result.placed == past(kept, room));
        u32 unslotted = 0;  // every structure wanted, less the kept ones a slot takes
        for (u32 c = 0; c < 2; ++c)
          unslotted += wanted[c] - std::min(kept[c], room.slots[c]);
        CHECK(k.result.overflow == unslotted);
      }
    }
  }
  CHECK(short_frames > 100);  // or the case proves nothing
}

TEST_CASE("rt cache keep: an instance ranked below the cut is whole") {
  const Frame f = random_frame(150, 14, true, 77u);
  const Kept all = keep(f, {{100000, 100000}, 0});
  REQUIRE_FALSE(all.result.is_short);
  const u32 wanted = all.result.wanted[0] + all.result.wanted[1];
  u32 whole = 0;
  u32 partial = 0;
  for (u32 step = 1; step < 8; ++step) {
    const Kept k = keep(f, {{wanted / 8, wanted / 16}, wanted * step / 10});
    REQUIRE(k.result.is_short);
    // Per instance: its least important rank, and how many of its references have a structure.
    std::vector<u32> last(f.instances, 0u), references(f.instances, 0u), served(f.instances, 0u);
    for (usize r = 0; r < f.references.size(); ++r) {
      const u32 i = f.instance[r];
      last[i] = std::max(last[i], f.references[r].rank);
      ++references[i];
      served[i] += k.kept[f.references[r].structure];
    }
    for (u32 i = 0; i < f.instances; ++i) {
      if (references[i] == 0) continue;
      if (last[i] < k.result.cut) {
        CHECK(served[i] == references[i]);
        ++whole;
      } else if (served[i] != 0 && served[i] != references[i]) {
        ++partial;  // it keeps what it shares with a kept one, or its drawn half alone
      }
    }
  }
  CHECK(whole > 0);
  CHECK(partial > 0);
}

TEST_CASE("rt cache keep: the order of the references does not change what is kept") {
  Frame f = random_frame(200, 12, true, 5u);
  const Kept all = keep(f, {{100000, 100000}, 0});
  const u32 wanted = all.result.wanted[0] + all.result.wanted[1];
  const RtCacheRoom room{{wanted / 4, wanted / 12}, wanted / 5};
  const Kept base = keep(f, room);
  REQUIRE(base.result.is_short);
  std::mt19937 rng(9u);
  for (u32 order = 0; order < 8; ++order) {
    std::shuffle(f.references.begin(), f.references.end(), rng);
    const Kept other = keep(f, room);
    CHECK(other.kept == base.kept);
    CHECK(other.result.cut == base.result.cut);
    CHECK(other.result.overflow == base.result.overflow);
  }
}

TEST_CASE("rt cache keep: two slot classes share the room and not their slots") {
  // Six structures of each class at ranks 0 to 5, one of each a rank.
  Frame f;
  for (u32 s = 0; s < 12; ++s) {
    f.references.push_back({s, s / 2});
    f.classes.push_back(static_cast<u8>(s % 2));
  }
  SUBCASE("one class's empty slots are no use to the other") {
    const Kept k = keep(f, {{100, 2}, 1});
    CHECK(k.result.is_short);
    // Class 1 has two slots and the room of one: ranks 0, 1 and 2. Rank 3 needs a second place in
    // the room, so class 0's rank 3 goes with it, slots or not: one cut for both.
    CHECK(k.result.cut == 3);
    CHECK(k.result.kept[0] == 3);
    CHECK(k.result.kept[1] == 3);
    CHECK(k.result.placed == 1);
    CHECK(k.result.unbuilt == 6);
    CHECK(k.result.overflow == 7);
  }
  SUBCASE("both classes spend the one room") {
    const Kept k = keep(f, {{2, 2}, 4});
    CHECK(k.result.cut == 4);  // 2 past each class's slots
    CHECK(k.result.placed == 4);
  }
  SUBCASE("one class is a count against the slots and the room together") {
    std::fill(f.classes.begin(), f.classes.end(), u8{0});
    for (u32 slots = 0; slots <= 8; slots += 2) {
      const Kept k = keep(f, {{slots, 0}, 8 - slots});
      CHECK(k.result.cut == 4);
      CHECK(k.result.kept[0] == 8);
      CHECK(k.result.placed == 8 - slots);
    }
  }
}

TEST_CASE("rt cache keep: an instance larger than the slots and the room, first by rank, keeps "
          "nothing") {
  // Ten structures at the best rank and one far instance's at a later one: the prefix stops at the
  // first, and nothing after it is offered what is left (the page says so; the capacity rule does
  // the same).
  Frame f;
  for (u32 s = 0; s < 11; ++s) {
    f.references.push_back({s, s < 10 ? 7u : 900u});
    f.classes.push_back(u8{0});
  }
  const Kept k = keep(f, {{5, 0}, 4});
  CHECK(k.result.is_short);
  CHECK(k.result.cut == 7);
  CHECK(k.kept == std::vector<u8>(11, u8{0}));
  CHECK(k.result.unbuilt == 11);
  CHECK(k.result.placed == 0);
  // With one more place the ten are whole, and the far one goes.
  const Kept fits = keep(f, {{5, 0}, 5});
  CHECK(fits.result.cut == 900);
  CHECK(fits.result.kept[0] == 10);
  CHECK(fits.kept[10] == 0);
}

TEST_CASE("rt cache keep: a rank is the keep key's top half, or the hash's with no spheres") {
  const RtKeepKey near_key{100, 0xffff};
  const RtKeepKey far_key{101, 0};
  for (const bool drawn_first : {false, true}) {
    CHECK(rt_cache_rank(near_key, false, drawn_first, true) ==
          rt_keep_item_key(near_key, false, drawn_first) >> 16);
    CHECK(rt_cache_rank(near_key, true, drawn_first, true) ==
          rt_keep_item_key(near_key, true, drawn_first) >> 16);
    CHECK(rt_cache_rank(near_key, false, drawn_first, true) <
          rt_cache_rank(far_key, false, drawn_first, true));
    // With no spheres the size is not read, and the hash orders.
    CHECK(rt_cache_rank(near_key, false, drawn_first, false) >
          rt_cache_rank(far_key, false, drawn_first, false));
    CHECK(rt_cache_rank({5, 0xffff}, false, drawn_first, false) ==
          rt_cache_rank({6, 0xffff}, false, drawn_first, false));
    // The last rank of all is under the count of ranks.
    CHECK(rt_cache_rank({k_rt_keep_q_max, 0xffff}, true, drawn_first, true) < k_rt_cache_ranks);
    CHECK(rt_cache_rank({k_rt_keep_q_max, 0xffff}, true, drawn_first, false) < k_rt_cache_ranks);
  }
  // The ray path: every drawn structure before any caster.
  CHECK(rt_cache_rank(far_key, false, true, true) < rt_cache_rank(near_key, true, true, true));
  CHECK(rt_cache_rank(far_key, false, false, true) > rt_cache_rank(near_key, true, false, true));
}
