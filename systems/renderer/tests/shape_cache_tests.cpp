// **Which morphed instances hold a static shape cache** (shape_cache.h; renderer.md, "The caches
// follow the eye"; roadmap R25). No device: the table alone, against a model of the buffer that a
// recording's rebuilds write and of the deform table last frame's readers still hold.

#include <core/containers/vector.h>
#include <systems/renderer/shape_cache.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr f32 k_margin = 1.25f;

// A shape's key names its size, as the renderer's hash covers the mesh.
u64 key_of(u32 vertices, u32 shape) { return (u64{vertices} << 32) | (shape + 1u); }

// The buffer as the card has it, a key a vertex, and each entry's block in the table of the last
// recording the queue accepted, which the next one's second pool write reads.
struct Card {
  Vector<u64> buffer;
  Vector<u32> table;
  Vector<u64> keys;
  Vector<u32> vertices;

  Card(u32 entries, u32 capacity) {
    buffer.assign(capacity, u64{0});
    table.assign(entries, ShapeCache::k_none);
    keys.assign(entries, u64{0});
    vertices.assign(entries, 0u);
  }
};

struct Faults {
  u32 stale = 0;        // an entry whose block does not hold its shape
  u32 overwritten = 0;  // a rebuild over vertices the last accepted table still names
  u32 overlapping = 0;  // two blocks that share a vertex, or one past the buffer
  u32 miscounted = 0;
};

// One recording: the plan, its rebuilds, and what every cached entry then reads. Refused, the card
// is as it was.
void record(ShapeCache& cache, Card& card, u32 moves, bool accepted, Faults& faults) {
  const u32 entries = card.table.size();
  (void)cache.plan(k_margin, moves);
  Vector<u64> after(card.buffer.size(), u64{0});
  for (u32 v = 0; v < after.size(); ++v)
    after[v] = card.buffer[v];
  cache.owed([&](u32 e) {
    const u32 at = cache.offset(e);
    REQUIRE(at != ShapeCache::k_none);
    REQUIRE(at + card.vertices[e] <= after.size());
    for (u32 other = 0; other < entries; ++other) {
      const u32 held = card.table[other];
      if (held == ShapeCache::k_none) continue;
      const bool apart = held >= at + card.vertices[e] || at >= held + card.vertices[other];
      // Its own block, or one it still shares, rewritten in place: the shape changed for both.
      if (!apart && cache.offset(other) != at) ++faults.overwritten;
    }
    for (u32 v = 0; v < card.vertices[e]; ++v)
      after[at + v] = card.keys[e];
  });
  u32 cached = 0;
  u32 waiting = 0;
  for (u32 e = 0; e < entries; ++e) {
    const u32 at = cache.offset(e);
    if (at == ShapeCache::k_none) {
      if (card.vertices[e] > 0) ++waiting;
      continue;
    }
    ++cached;
    if (at + card.vertices[e] > after.size()) {
      ++faults.overlapping;
      continue;
    }
    for (u32 v = 0; v < card.vertices[e]; ++v)
      if (after[at + v] != card.keys[e]) ++faults.stale;
    for (u32 other = 0; other < e; ++other) {
      const u32 there = cache.offset(other);
      if (there == ShapeCache::k_none || there == at) continue;
      if (there < at + card.vertices[e] && at < there + card.vertices[other]) ++faults.overlapping;
    }
  }
  const ShapeCache::Counts counts = cache.counts();
  if (counts.cached != cached || counts.uncached != waiting) ++faults.miscounted;
  if (!accepted) return;
  for (u32 v = 0; v < after.size(); ++v)
    card.buffer[v] = after[v];
  for (u32 e = 0; e < entries; ++e)
    card.table[e] = cache.offset(e);
  cache.committed();
}

void shape(ShapeCache& cache, Card& card, u32 entry, u32 vertices, u32 kind) {
  card.vertices[entry] = vertices;
  card.keys[entry] = key_of(vertices, kind);
  cache.room(entry, vertices);
  cache.want(entry, card.keys[entry]);
}

void check_clean(const Faults& faults) {
  CHECK(faults.stale == 0u);
  CHECK(faults.overwritten == 0u);
  CHECK(faults.overlapping == 0u);
  CHECK(faults.miscounted == 0u);
}

}  // namespace

TEST_CASE("shape cache: entries of one shape read one block and pay for one rebuild") {
  ShapeCache cache;
  Card card(6, 40);
  cache.reset(6);
  cache.open(40);
  for (u32 e = 0; e < 6; ++e)
    shape(cache, card, e, 10, e % 2);  // two shapes over six entries
  Faults faults;
  record(cache, card, 6, true, faults);
  CHECK(cache.counts().cached == 6u);
  CHECK(cache.counts().blocks == 2u);
  CHECK(cache.counts().handed == 2u);
  CHECK(cache.offset(0) == cache.offset(2));
  CHECK(cache.offset(0) != cache.offset(1));
  CHECK(cache.settled());
  u32 rebuilds = 0;
  cache.owed([&](u32) { ++rebuilds; });
  CHECK(rebuilds == 0u);  // and a still scene rebuilds nothing
  // One of three changes: the two keep the block, and it takes another.
  shape(cache, card, 2, 10, 7);
  record(cache, card, 6, true, faults);
  CHECK(cache.offset(0) == cache.offset(4));
  CHECK(cache.offset(2) != cache.offset(0));
  CHECK(cache.offset(2) != ShapeCache::k_none);
  // It alone reads that one, so its next change is written where it stands.
  const u32 at = cache.offset(2);
  shape(cache, card, 2, 10, 8);
  CHECK(cache.offset(2) == at);
  record(cache, card, 6, true, faults);
  CHECK(cache.offset(2) == at);
  // And back to a shape that is held: read there.
  shape(cache, card, 2, 10, 0);
  record(cache, card, 6, true, faults);
  CHECK(cache.offset(2) == cache.offset(0));
  CHECK(cache.counts().blocks == 2u);
  check_clean(faults);
}

// Ten shapes in a buffer for four. The eye crosses to the other end: the four nearest there come to
// hold the caches, a few a recording, and then nothing moves.
TEST_CASE("shape cache: the caches follow the eye and then rest") {
  ShapeCache cache;
  Card card(10, 40);
  cache.reset(10);
  cache.open(40);
  for (u32 e = 0; e < 10; ++e)
    shape(cache, card, e, 10, e);
  Faults faults;
  record(cache, card, 10, true, faults);  // no eye yet: the first four of the scene
  for (u32 e = 0; e < 10; ++e)
    CHECK((cache.offset(e) != ShapeCache::k_none) == (e < 4));
  CHECK(cache.counts().uncached == 6u);
  f32 away = 1.0f;
  for (u32 e = 10; e-- > 0; away *= 1.5f)
    cache.distances()[e] = away;
  for (u32 k = 0; k < 12; ++k)
    record(cache, card, 2, true, faults);
  for (u32 e = 0; e < 10; ++e)
    CHECK((cache.offset(e) != ShapeCache::k_none) == (e >= 6));
  CHECK(cache.counts().dropped == 4u);  // each of the four once
  CHECK(cache.counts().handed == 8u);
  record(cache, card, 2, true, faults);
  CHECK(cache.counts().handed == 8u);
  check_clean(faults);
}

TEST_CASE("shape cache: two entries at one distance do not trade a block") {
  ShapeCache cache;
  Card card(2, 10);
  cache.reset(2);
  cache.open(10);
  shape(cache, card, 0, 10, 0);
  shape(cache, card, 1, 10, 1);
  Faults faults;
  for (u32 k = 0; k < 16; ++k) {
    // Each nearer than the other by turns, inside the margin.
    cache.distances()[0] = k % 2 == 0 ? 10.0f : 12.0f;
    cache.distances()[1] = k % 2 == 0 ? 12.0f : 10.0f;
    record(cache, card, 4, true, faults);
  }
  CHECK(cache.counts().handed == 1u);
  CHECK(cache.counts().dropped == 0u);
  cache.distances()[0] = 13.0f;  // past it
  record(cache, card, 4, true, faults);
  CHECK(cache.offset(0) == ShapeCache::k_none);
  CHECK(cache.offset(1) == ShapeCache::k_none);  // the block rests a recording
  record(cache, card, 4, true, faults);
  CHECK(cache.offset(1) == 0u);
  check_clean(faults);
}

// A dropped block's vertices are the last table's until the recording that dropped it is accepted:
// a refused one frees nothing, however often.
TEST_CASE("shape cache: a block dropped by a refused recording is not handed on") {
  ShapeCache cache;
  Card card(2, 10);
  cache.reset(2);
  cache.open(10);
  shape(cache, card, 0, 10, 0);
  shape(cache, card, 1, 10, 1);
  Faults faults;
  cache.distances()[0] = 1.0f;
  cache.distances()[1] = 9.0f;
  record(cache, card, 4, true, faults);
  REQUIRE(cache.offset(0) == 0u);
  cache.distances()[0] = 9.0f;
  cache.distances()[1] = 1.0f;
  for (u32 k = 0; k < 5; ++k) {
    record(cache, card, 4, false, faults);
    CHECK(cache.offset(1) == ShapeCache::k_none);
  }
  record(cache, card, 4, true, faults);
  CHECK(cache.offset(1) == ShapeCache::k_none);
  record(cache, card, 4, true, faults);
  CHECK(cache.offset(1) == 0u);
  check_clean(faults);
}

// A mesh of three units over blocks of one: the run it displaces is whole or not at all, and a mesh
// the buffer cannot hold is counted and displaces nobody.
TEST_CASE("shape cache: nothing is dropped in vain") {
  ShapeCache cache;
  Card card(6, 40);
  cache.reset(6);
  cache.open(40);
  for (u32 e = 0; e < 4; ++e)
    shape(cache, card, e, 10, e);
  Faults faults;
  for (u32 e = 0; e < 6; ++e)
    cache.distances()[e] = 1.0f;
  record(cache, card, 6, true, faults);
  REQUIRE(cache.counts().cached == 4u);
  shape(cache, card, 4, 30, 4);
  shape(cache, card, 5, 50, 5);  // over the whole buffer
  cache.distances()[0] = 100.0f;
  cache.distances()[1] = 2.0f;  // too near to displace, and in every run of three
  cache.distances()[2] = 100.0f;
  cache.distances()[3] = 100.0f;
  cache.distances()[4] = 10.0f;
  cache.distances()[5] = 0.5f;
  for (u32 k = 0; k < 4; ++k)
    record(cache, card, 6, true, faults);
  CHECK(cache.counts().dropped == 0u);
  CHECK(cache.counts().cached == 4u);
  CHECK(cache.counts().uncached == 2u);
  // The near one walks off: the run is there, and three go for the one.
  cache.distances()[1] = 100.0f;
  cache.distances()[0] = 2.0f;
  record(cache, card, 6, true, faults);
  record(cache, card, 6, true, faults);
  CHECK(cache.counts().dropped == 3u);
  CHECK(cache.offset(4) == 10u);
  CHECK(cache.offset(0) == 0u);
  CHECK(cache.offset(5) == ShapeCache::k_none);
  check_clean(faults);
}

// The sequence the random case below found (2026-12-24), a step at a time and with no chance in it.
// An entry alone in a block an accepted recording wrote changes shape, and the block is rewritten
// where it stands; a second entry of the new shape reads it there; that recording is refused; the
// first changes again and leaves. The table on the card still names the first there, with the shape
// it was last drawn with, so nothing is rebuilt there: the block rests, and the one that joined
// takes a block of its own.
TEST_CASE("shape cache: a block rewritten in place is not rebuilt under the reader that left it") {
  ShapeCache cache;
  Card card(2, 24);
  cache.reset(2);
  cache.open(24);
  cache.distances()[0] = 1.0f;
  cache.distances()[1] = 2.0f;
  Faults faults;
  // One entry, alone, in a block an accepted recording wrote.
  shape(cache, card, 0, 8, 0);
  record(cache, card, 4, true, faults);
  const u32 first = cache.offset(0);
  REQUIRE(first != ShapeCache::k_none);
  REQUIRE(card.table[0] == first);
  // Its shape changes and is written where it stands, and a second entry of that shape joins it.
  shape(cache, card, 0, 8, 1);
  CHECK(cache.offset(0) == first);
  shape(cache, card, 1, 8, 1);
  record(cache, card, 4, false, faults);  // refused: the table on the card is still the first one
  CHECK(cache.offset(0) == first);
  CHECK(cache.offset(1) == first);
  CHECK(card.table[0] == first);
  CHECK(faults.overwritten == 0u);  // its own block, rewritten in place
  // The first changes again and leaves, its rewrite never accepted.
  shape(cache, card, 0, 8, 2);
  CHECK(cache.offset(0) == ShapeCache::k_none);
  record(cache, card, 4, true, faults);
  // No rebuild landed where the table named the first, and each reads a block of its own shape.
  CHECK(faults.overwritten == 0u);
  CHECK(cache.offset(0) != ShapeCache::k_none);
  CHECK(cache.offset(1) != ShapeCache::k_none);
  CHECK(cache.offset(0) != first);
  CHECK(cache.offset(1) != first);
  CHECK(cache.offset(0) != cache.offset(1));
  CHECK(cache.counts().cached == 2u);
  CHECK(cache.counts().uncached == 0u);
  CHECK(cache.counts().handed == 3u);  // the first block, and one each after it
  CHECK(cache.counts().dropped == 0u);  // nobody was displaced for a nearer entry
  // That recording was accepted, so the block at rest is gone and nothing more is owed.
  CHECK(cache.counts().blocks == 2u);
  CHECK(cache.settled());
  u32 rebuilds = 0;
  cache.owed([&](u32) { ++rebuilds; });
  CHECK(rebuilds == 0u);
  check_clean(faults);
}

// The other way round: the one that joined is the one that leaves. The table names the first in
// the block still and the first still reads it, so its rewrite stands and it keeps its block.
TEST_CASE("shape cache: a block rewritten in place stays its first reader's when a joiner leaves") {
  ShapeCache cache;
  Card card(2, 24);
  cache.reset(2);
  cache.open(24);
  cache.distances()[0] = 1.0f;
  cache.distances()[1] = 2.0f;
  Faults faults;
  shape(cache, card, 0, 8, 0);
  record(cache, card, 4, true, faults);
  const u32 first = cache.offset(0);
  REQUIRE(first != ShapeCache::k_none);
  shape(cache, card, 0, 8, 1);
  shape(cache, card, 1, 8, 1);
  record(cache, card, 4, false, faults);
  CHECK(cache.offset(1) == first);
  // The joiner changes and leaves; the first is where it was, its rewrite still owed.
  shape(cache, card, 1, 8, 2);
  CHECK(cache.offset(1) == ShapeCache::k_none);
  CHECK(cache.offset(0) == first);
  record(cache, card, 4, true, faults);
  CHECK(cache.offset(0) == first);
  CHECK(cache.offset(1) != ShapeCache::k_none);
  CHECK(cache.offset(1) != first);
  CHECK(cache.counts().cached == 2u);
  CHECK(cache.counts().handed == 2u);  // the first block, and the joiner's own
  CHECK(cache.settled());
  check_clean(faults);
}

// Shapes changed, instances moved, recordings refused, at random: every cached entry reads its own
// shape in every recording, no rebuild lands on vertices the last accepted table still names, and
// the counts are the table's.
TEST_CASE("shape cache: no recording reads another shape or writes under the last one") {
  constexpr u32 k_entries = 24;
  constexpr u32 k_capacity = 96;
  u32 state = 0x9e3779b9u;
  const auto roll = [&state](u32 n) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state % n;
  };
  Faults faults;
  u64 handed = 0;
  u64 dropped = 0;
  u32 refused = 0;
  for (u32 run = 0; run < 40; ++run) {
    ShapeCache cache;
    Card card(k_entries, k_capacity);
    cache.reset(k_entries);
    cache.open(k_capacity);
    for (u32 e = 0; e < k_entries; ++e)
      shape(cache, card, e, 8u + 4u * (e % 4u), roll(6));
    for (u32 frame = 0; frame < 120; ++frame) {
      for (u32 e = 0; e < k_entries; ++e)
        if (frame == 0 || roll(8) == 0) cache.distances()[e] = 1.0f + static_cast<f32>(roll(100));
      for (u32 changes = roll(4); changes > 0; --changes) {
        const u32 e = roll(k_entries);
        shape(cache, card, e, card.vertices[e], roll(6));
      }
      const bool accepted = roll(5) != 0;
      if (!accepted) ++refused;
      record(cache, card, 1u + roll(6), accepted, faults);
    }
    handed += cache.counts().handed;
    dropped += cache.counts().dropped;
  }
  CHECK(handed > 200u);  // it was busy, or the zeros below say nothing
  CHECK(dropped > 50u);
  CHECK(refused > 500u);
  check_clean(faults);
}
