// Where a streamed world's tiles live in the instance table and the pair space (TileLayout,
// systems/renderer/tile_layout.h; docs/subsystems/renderer.md, "Instances that come and go"). No
// device: the layout is arithmetic, and what the GPU scene does with it — write the slots it names,
// copy them into a table set, expand their pairs — is `dynamic_instances_tests.cpp`'s.
//
// The invariant that matters is the one the cull pass's binary search needs: every instance slot's
// `first_pair` at or above the one before it, every live slot where its block says, and every pair
// a block does not use landing on nothing. `apply_writes` below does what `GpuScene::write_slots`
// does to a table of (key, index, first_pair) and the randomized case checks it after every change.
#include <core/containers/vector.h>
#include <core/memory/memory.h>
#include <systems/renderer/tile_layout.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <random>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

using Request = TileLayout::Request;

Request tile(u64 key, u32 first, u32 instances, u32 pairs, bool same = false) {
  Request r;
  r.key = key;
  r.first = first;
  r.instances = instances;
  r.pairs = pairs;
  r.same = same;
  return r;
}

// One slot of a simulated instance table: which tile's instance it holds (a null one has none) and
// the first pair it would carry.
struct Slot {
  u64 key = 0;
  u32 index = 0;
  u32 first_pair = 0;
  bool live = false;
  u32 pairs = 0;  // a live slot's own pairs, for `number_first_pairs`
};

// Runs of slots a numbering moved (T154), applied to a simulated table: what `pair_shift.slang`
// does to a table set, and what the CPU's table takes when it is read.
void apply_shifts(std::span<const PairShift> runs, Vector<Slot>& table) {
  for (const PairShift& run : runs) {
    for (u32 s = run.begin; s < run.end && s < table.size(); ++s)
      table[s].first_pair = shifted(run, table[s].first_pair);
  }
}

// `GpuScene::number_first_pairs`' first step: the runs over slots the change wrote are taken out.
void drop_written(Vector<PairShift>& runs, std::span<const SlotWrite> writes) {
  Vector<PairShift> scratch;
  for (const SlotWrite& write : writes)
    remove_shift_range(runs, write.inst_begin, write.inst_begin + write.inst_count, scratch);
}

// `GpuScene::write_slots`, with each live instance `pairs_per[instance]` pairs long.
void apply_writes(std::span<const SlotWrite> writes, std::span<const Request> requests,
                  std::span<const Vector<u32>> pairs_of, u32 end, Vector<Slot>& table) {
  table.resize(end);
  for (const SlotWrite& write : writes) {
    u32 pair = write.pair_begin;
    for (u32 k = 0; k < write.inst_count; ++k) {
      Slot& slot = table[write.inst_begin + k];
      if (write.source != ~u32{0} && k < write.live) {
        slot.key = requests[write.source].key;
        slot.index = k;
        slot.live = true;
        slot.first_pair = pair;
        slot.pairs = pairs_of[write.source][k];
        pair += pairs_of[write.source][k];
      } else {
        slot = Slot{};
        slot.first_pair = pair;
      }
    }
  }
}

}  // namespace

TEST_CASE("tile layout: block capacities are a granule, then eight steps an octave") {
  CHECK(block_capacity(0, 16) == 0);
  CHECK(block_capacity(1, 16) == 16);
  CHECK(block_capacity(16, 16) == 16);
  CHECK(block_capacity(17, 16) == 32);
  CHECK(block_capacity(128, 16) == 128);
  CHECK(block_capacity(129, 16) == 144);  // nine granules
  CHECK(block_capacity(161, 16) == 176);
  CHECK(block_capacity(256, 16) == 256);
  CHECK(block_capacity(257, 16) == 288);  // seventeen round to eighteen
  // An ashlar tile in sections and in walls (E35): sections to walls is rewritten in place, since
  // the walls fit the sections' block, and walls to sections moves.
  CHECK(block_capacity(25726, 16) == 26624);
  CHECK(block_capacity(24377, 16) == 24576);
  CHECK(block_capacity(6, 4) == 8);
  // At most an eighth of a large block is slack.
  for (u32 n = 129; n < 200000; n += 97) {
    const u32 c = block_capacity(n, k_block_pair_granularity);
    CHECK(c >= n);
    CHECK(u64{c} * 8 <= u64{n} * 9 + 8 * k_block_pair_granularity);
  }
}

TEST_CASE("tile layout: a block rewritten from its first changed instance keeps the slots before") {
  // G202 (`Request::keep`, `DynamicBlock::changed`): a tile whose caller names the instances that
  // changed is rewritten in place from the first of them; the slots before it, and their pairs,
  // are not written.
  TileLayout layout;
  layout.reset(2, 100);
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  Vector<Request> first = {tile(10, 0, 6, 60)};
  REQUIRE(layout.apply(std::span<const Request>(first.data(), first.size()), 25, false, 1u << 24,
                       writes, change, &error));
  const TileBlock held = *layout.find(10);
  // Instances 3 to 5 change form, ten pairs each to five: the first three and their 30 pairs stay.
  Vector<Request> swapped = {tile(10, 0, 6, 45)};
  swapped[0].keep = 3;
  swapped[0].keep_pairs = 30;
  REQUIRE(layout.apply(std::span<const Request>(swapped.data(), swapped.size()), 25, false,
                       1u << 24, writes, change, &error));
  CHECK(change.rewritten == 1);
  REQUIRE(writes.size() == 1);
  CHECK(writes[0].inst_begin == held.inst_begin + 3);
  CHECK(writes[0].inst_count == held.inst_cap - 3);
  CHECK(writes[0].pair_begin == held.pair_begin + 30);
  CHECK(writes[0].live == 3);
  CHECK(writes[0].skip == 3);
  CHECK(layout.find(10)->pairs == 45);
  CHECK(layout.validate(&error));
}

TEST_CASE("tile layout: tiles are placed in order, kept, rewritten, freed, reused and trimmed") {
  TileLayout layout;
  layout.reset(2, 100);  // the load's own two instances and hundred pairs
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;

  // A first fill lays the tiles out in the order given, each at its class, from the load's end.
  Vector<Request> first = {tile(10, 0, 6, 60), tile(20, 6, 3, 30), tile(30, 9, 5, 200)};
  REQUIRE(layout.apply(std::span<const Request>(first.data(), first.size()), 25, false, 1u << 24,
                       writes, change, &error));
  CHECK(change.appended == 3);
  CHECK(layout.validate(&error));
  const TileBlock* a = layout.find(10);
  const TileBlock* b = layout.find(20);
  const TileBlock* c = layout.find(30);
  REQUIRE(a != nullptr);
  REQUIRE(b != nullptr);
  REQUIRE(c != nullptr);
  CHECK(a->inst_begin == 2);
  CHECK(a->pair_begin == 100);
  CHECK(a->pair_cap == 64);
  CHECK(b->inst_begin == a->inst_end());
  CHECK(b->pair_begin == a->pair_end());
  CHECK(c->pair_begin == b->pair_end());
  CHECK(layout.pair_end() == c->pair_end());
  CHECK(layout.hole_pairs() == layout.pair_end() - 100 - 290);
  // Copied out: a change replaces the blocks the pointers point into.
  const u32 a_end = a->pair_end();
  const u32 c_begin = c->pair_begin;

  // The same tiles again, the same: nothing moves and nothing is written.
  Vector<Request> again = {tile(10, 0, 6, 60, true), tile(20, 6, 3, 30, true),
                           tile(30, 9, 5, 200, true)};
  REQUIRE(layout.apply(std::span<const Request>(again.data(), again.size()), 25, false, 1u << 24,
                       writes, change, &error));
  CHECK(change.kept == 3);
  CHECK(writes.empty());

  // Tile 20 leaves: its block is a hole, and tile 30 keeps its pairs.
  Vector<Request> without_b = {tile(10, 0, 6, 60, true), tile(30, 6, 5, 200, true)};
  REQUIRE(layout.apply(std::span<const Request>(without_b.data(), without_b.size()), 25, false,
                       1u << 24, writes, change, &error));
  CHECK(change.freed == 1);
  CHECK(layout.free_count() == 1);
  CHECK(layout.find(30)->pair_begin == c_begin);
  CHECK(layout.find(30)->tail_first == 6);
  CHECK(layout.validate(&error));

  // A tile that fits the hole takes it; one that does not goes to the end.
  Vector<Request> with_d = {tile(10, 0, 6, 60, true), tile(30, 6, 5, 200, true),
                            tile(40, 11, 2, 20), tile(50, 13, 9, 400)};
  REQUIRE(layout.apply(std::span<const Request>(with_d.data(), with_d.size()), 25, false, 1u << 24,
                       writes, change, &error));
  CHECK(change.reused == 1);
  CHECK(change.appended == 1);
  CHECK(layout.find(40)->pair_begin == a_end);
  CHECK(layout.find(50)->pair_begin == layout.find(30)->pair_end());
  CHECK(layout.validate(&error));

  // Tile 10 changes but still fits its block: rewritten there. Tile 30 grows past its: moved.
  Vector<Request> changed = {tile(10, 0, 5, 50), tile(30, 5, 9, 900), tile(40, 14, 2, 20, true),
                             tile(50, 16, 9, 400, true)};
  REQUIRE(layout.apply(std::span<const Request>(changed.data(), changed.size()), 25, false,
                       1u << 24, writes, change, &error));
  CHECK(change.rewritten == 1);
  CHECK(change.freed == 1);
  CHECK(layout.find(10)->pair_begin == 100);
  CHECK(layout.find(30)->pair_begin != c_begin);
  CHECK(layout.validate(&error));

  // Everything but the first leaves: the end comes back to it.
  Vector<Request> only_a = {tile(10, 0, 5, 50, true)};
  REQUIRE(layout.apply(std::span<const Request>(only_a.data(), only_a.size()), 25, false, 1u << 24,
                       writes, change, &error));
  CHECK(layout.free_count() == 0);
  CHECK(layout.pair_end() == layout.find(10)->pair_end());
  CHECK(layout.validate(&error));

  // And nothing at all: back to the load.
  REQUIRE(layout.apply({}, 25, false, 1u << 24, writes, change, &error));
  CHECK(layout.pair_end() == 100);
  CHECK(layout.instance_end() == 2);
  CHECK(layout.block_count() == 0);
}

TEST_CASE("tile layout: holes past the share compact, and the cap packs tight or refuses") {
  TileLayout layout;
  layout.reset(1, 1000);
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  // Twenty tiles of 1,000 pairs, then every other one leaves: 10,000 pairs of holes in a dispatch
  // of about 22,000, past a quarter.
  Vector<Request> all;
  for (u32 t = 0; t < 20; ++t)
    all.push_back(tile(t + 1, t * 4, 4, 1000));
  REQUIRE(layout.apply(std::span<const Request>(all.data(), all.size()), 90, false, 1u << 24,
                       writes, change, &error));
  Vector<Request> half;
  for (u32 t = 0; t < 20; t += 2)
    half.push_back(tile(t + 1, static_cast<u32>(half.size()) * 4, 4, 1000, true));
  // Under a share of 90 percent nothing compacts...
  REQUIRE(layout.apply(std::span<const Request>(half.data(), half.size()), 90, false, 1u << 24,
                       writes, change, &error));
  CHECK_FALSE(change.compacted);
  CHECK(layout.hole_pairs() >= 9000);
  CHECK(layout.validate(&error));
  // ...and at 25 percent the same change numbers the pairs again where the slots stand (T154;
  // until then it laid every tile out again and wrote every slot): the free runs hold no pairs,
  // every tile keeps its class's, and not one slot is written. What moved is a run a block — each
  // tile after the first hole by its distance — and a set run a free one.
  Vector<PairShift> shifts;
  const u32 slot_of_3 = layout.find(3)->inst_begin;
  REQUIRE(layout.apply(std::span<const Request>(half.data(), half.size()), 25, false, 1u << 24,
                       writes, change, &error, &shifts));
  CHECK_FALSE(change.compacted);
  CHECK(change.tight);
  CHECK(writes.empty());
  CHECK(layout.free_pairs() == 0);
  CHECK(layout.hole_pairs() == 10 * (block_capacity(1000, 16) - 1000));
  CHECK(layout.find(1)->pair_begin == 1000);
  CHECK(layout.find(3)->pair_begin == layout.find(1)->pair_end());
  CHECK(layout.find(3)->inst_begin == slot_of_3);
  CHECK(shifts.size() <= layout.block_count() + layout.free_count());
  CHECK(shifts.size() > 0);
  CHECK(layout.validate(&error));
  // Asked for, it lays everything out again whatever the holes: every tile in the order given.
  REQUIRE(layout.apply(std::span<const Request>(half.data(), half.size()), 100, true, 1u << 24,
                       writes, change, &error, &shifts));
  CHECK(change.compacted);
  CHECK(layout.free_count() == 0);
  CHECK(writes.size() == 10);
  CHECK(shifts.empty());
  CHECK(layout.validate(&error));

  // Past the cap with their classes' slack but not without it: packed tight, exactly the layout a
  // scene loaded with these tiles would have.
  TileLayout tight;
  tight.reset(0, 0);
  Vector<Request> big = {tile(1, 0, 3, 1100), tile(2, 3, 2, 1100)};
  REQUIRE(tight.apply(std::span<const Request>(big.data(), big.size()), 25, false, 2300, writes,
                      change, &error));
  CHECK(change.tight);
  CHECK(tight.pair_end() == 2200);
  CHECK(tight.find(2)->pair_begin == 1100);
  // Past it even tight: refused, and the layout is what it was.
  Vector<Request> bigger = {tile(1, 0, 3, 1100, true), tile(2, 3, 2, 1100, true),
                            tile(3, 5, 1, 300)};
  CHECK_FALSE(tight.apply(std::span<const Request>(bigger.data(), bigger.size()), 25, false, 2300,
                          writes, change, &error));
  CHECK(error.find("past 2300") != std::string::npos);
  CHECK(tight.pair_end() == 2200);
  CHECK(tight.block_count() == 2);
  CHECK(tight.validate(&error));
  // Two blocks under one key are refused the same way.
  Vector<Request> twice = {tile(7, 0, 1, 10), tile(7, 1, 1, 10)};
  CHECK_FALSE(tight.apply(std::span<const Request>(twice.data(), twice.size()), 25, false, 2300,
                          writes, change, &error));
  CHECK(error.find("share the key") != std::string::npos);
  CHECK(tight.block_count() == 2);
}

// T154. The forest staging's tail at its size — 5,000 tiles of 70 slots and 2,870 pairs, 350,000
// slots and 14.35 M pairs, under the 2^24 cap — with every fourth tile leaving: the holes pass a
// quarter of the dispatch. Until T154 that change laid every tile out again and wrote all 262,500
// slots that stayed (59 ms of the frame's thread on the walk, then 20 ms a table set to stage
// them). Now it writes none, numbers the pairs again where the slots stand, and hands on a run a
// block; what that costs the frame's thread is printed (release, beside the machine's load).
TEST_CASE("tile layout: a forest-sized numbering writes no slot and hands on a run a block") {
  constexpr u32 k_tiles = 5000;
  TileLayout layout;
  layout.reset(64, 100000);
  // The numbering alone: a quarter of the slots free is past half the share too, which since T164
  // also moves blocks from the end (the next case's subject, which writes the slots it moves).
  layout.set_move_slots(0);
  Vector<Request> all;
  for (u32 t = 0; t < k_tiles; ++t)
    all.push_back(tile(t + 1, t * 70, 70, 2870));
  Vector<SlotWrite> writes;
  Vector<PairShift> shifts;
  TileLayoutChange change;
  std::string error;
  REQUIRE(layout.apply(std::span<const Request>(all.data(), all.size()), 25, false, 1u << 24,
                       writes, change, &error, &shifts));
  REQUIRE(layout.instance_end() == 64 + k_tiles * 72);  // 70 slots a tile, a class of 72
  Vector<Request> left;
  for (u32 t = 0; t < k_tiles; ++t) {
    if (t % 4 != 1) left.push_back(tile(t + 1, static_cast<u32>(left.size()) * 70, 70, 2870, true));
  }
  // They leave under a share of 90 percent, so nothing is numbered yet; the same tiles again at 25
  // are the numbering alone, as a walk meets it: the holes passing the share on a small change.
  REQUIRE(layout.apply(std::span<const Request>(left.data(), left.size()), 90, false, 1u << 24,
                       writes, change, &error, &shifts));
  REQUIRE_FALSE(change.tight);
  const auto start = std::chrono::steady_clock::now();
  REQUIRE(layout.apply(std::span<const Request>(left.data(), left.size()), 25, false, 1u << 24,
                       writes, change, &error, &shifts));
  const auto laid = std::chrono::steady_clock::now();
  Vector<PairShift> pending;
  Vector<PairShift> scratch;
  compose_shifts(pending, std::span<const PairShift>(shifts.data(), shifts.size()), scratch);
  compose_shifts(pending, std::span<const PairShift>(shifts.data(), shifts.size()), scratch);
  const auto composed = std::chrono::steady_clock::now();
  CHECK(change.tight);
  CHECK_FALSE(change.compacted);
  // Not one slot written.
  u64 written = 0;
  for (const SlotWrite& write : writes)
    written += write.inst_count;
  CHECK(written == 0);
  CHECK(shifts.size() <= layout.block_count() + layout.free_count());
  CHECK(layout.validate(&error));
  MESSAGE("forest-sized numbering: "
          << layout.instance_end() << " slots, " << layout.pair_end() << " pairs, " << written
          << " slots written, " << shifts.size() << " runs covering "
          << shift_slots(std::span<const PairShift>(shifts.data(), shifts.size()))
          << " slots; layout " << std::chrono::duration<double, std::milli>(laid - start).count()
          << " ms, two composes "
          << std::chrono::duration<double, std::milli>(composed - laid).count() << " ms");
}

namespace {

// Every live block's instances where it says, in its order, on its pairs (`per_instance(key)`
// each), nothing live outside a block, and the table sorted by first pair: what the cull's search
// needs. One answer for the whole table, so a forest-sized table costs no assertion a slot.
template <typename PerInstance>
bool table_matches(const TileLayout& layout, const Vector<Slot>& table, u32 static_instances,
                   PerInstance per_instance, std::string& why) {
  for (u32 s = 1; s < layout.instance_end(); ++s) {
    if (table[s].first_pair < table[s - 1].first_pair) {
      why = "the table is not sorted at slot " + std::to_string(s);
      return false;
    }
  }
  u64 live = 0;
  for (const TileBlock& block : layout.blocks()) {
    u32 pair = block.pair_begin;
    for (u32 k = 0; k < block.instances; ++k) {
      const Slot& slot = table[block.inst_begin + k];
      if (!slot.live || slot.key != block.key || slot.index != k || slot.first_pair != pair) {
        why = "block " + std::to_string(block.key) + " instance " + std::to_string(k) +
              " is not where its block says";
        return false;
      }
      pair += per_instance(block.key);
    }
    live += block.instances;
  }
  u64 named = 0;
  for (u32 s = static_instances; s < layout.instance_end(); ++s)
    named += table[s].live ? 1u : 0u;
  if (named != live) {
    why = "slots outside a block hold instances";
    return false;
  }
  return true;
}

// The slots a change wrote with a block's instances (null runs not counted).
u64 live_written(std::span<const SlotWrite> writes) {
  u64 written = 0;
  for (const SlotWrite& write : writes)
    written += write.source != ~u32{0} ? write.inst_count : 0u;
  return written;
}

}  // namespace

// T164. The free slots a walk's tiles leave behind close a few blocks a change: the forest
// staging's tail at its size, every third tile leaving, so a third of the table's slots are free —
// past the share once the pairs are numbered. Until T164 that laid every tile out again (the
// owner's walk of the forest after batch 66: ten such changes of 14,000 to 253,000 slots, up to 60
// ms of the frame's thread and 18 ms a table set). Now each change moves the blocks at the end into
// the holes before them, at most `k_default_move_slots` slots, and numbers the pairs behind them;
// repeated, the table closes, nothing is laid out again, and the table is right after every change.
TEST_CASE("tile layout: free slots close by moving the blocks at the end, a budget a change") {
  constexpr u32 k_tiles = 5000;
  constexpr u32 k_static = 64;
  TileLayout layout;
  layout.reset(k_static, 100000);
  layout.set_move_slots(k_default_move_slots);
  Vector<Request> all;
  Vector<Vector<u32>> pairs_all;
  for (u32 t = 0; t < k_tiles; ++t) {
    all.push_back(tile(t + 1, t * 70, 70, 2870));
    pairs_all.push_back(Vector<u32>(70, 41u));
  }
  Vector<SlotWrite> writes;
  Vector<PairShift> shifts;
  TileLayoutChange change;
  std::string error;
  Vector<Slot> table(k_static);
  for (u32 s = 0; s < k_static; ++s) {
    table[s].first_pair = s * 1000;
    table[s].live = true;
  }
  const auto take = [&](std::span<const Request> requests, std::span<const Vector<u32>> pairs_of) {
    apply_writes(std::span<const SlotWrite>(writes.data(), writes.size()), requests, pairs_of,
                 layout.instance_end(), table);
    drop_written(shifts, std::span<const SlotWrite>(writes.data(), writes.size()));
    apply_shifts(std::span<const PairShift>(shifts.data(), shifts.size()), table);
  };
  REQUIRE(layout.apply(std::span<const Request>(all.data(), all.size()), 25, false, 1u << 24,
                       writes, change, &error, &shifts));
  take(std::span<const Request>(all.data(), all.size()),
       std::span<const Vector<u32>>(pairs_all.data(), pairs_all.size()));
  const u32 full_end = layout.instance_end();
  Vector<Request> left;
  Vector<Vector<u32>> pairs_left;
  for (u32 t = 0; t < k_tiles; ++t) {
    if (t % 3 == 1) continue;
    left.push_back(tile(t + 1, static_cast<u32>(left.size()) * 70, 70, 2870, true));
    pairs_left.push_back(Vector<u32>(70, 41u));
  }
  const std::span<const Request> requests(left.data(), left.size());
  const std::span<const Vector<u32>> pairs_of(pairs_left.data(), pairs_left.size());
  u32 changes = 0;
  u32 moved = 0;
  u64 most_written = 0;
  double first_ms = 0.0;  // the change the tiles leave in: 1,667 blocks freed, then the moves
  double worst_ms = 0.0;  // the changes after it, which only move
  for (; changes < 64; ++changes) {
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(layout.apply(requests, 25, false, 1u << 24, writes, change, &error, &shifts));
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    if (changes == 0) {
      first_ms = ms;
    } else {
      worst_ms = std::max(worst_ms, ms);
    }
    CHECK_FALSE(change.compacted);
    take(requests, pairs_of);
    REQUIRE_MESSAGE(layout.validate(&error), error);
    REQUIRE_MESSAGE(table_matches(layout, table, k_static, [](u64) { return 41u; }, error), error);
    // A change writes the blocks it moved and nothing else: every tile came back the same.
    const u64 written = live_written(std::span<const SlotWrite>(writes.data(), writes.size()));
    REQUIRE(written <= k_default_move_slots);
    REQUIRE(written == u64{change.moved} * 72u);
    most_written = std::max(most_written, written);
    moved += change.moved;
    if (change.moved == 0) break;
    // The tiles that did not move kept their slots: a move is a block given back and placed.
    CHECK(change.tight);
  }
  // Closed: under half the share of free slots, the table shorter by the slots that left, and no
  // change past the budget on the way.
  CHECK(changes > 1);
  CHECK(moved > 0);
  CHECK(u64{layout.free_slots()} * 200 <= 25u * u64{layout.instance_end()});
  CHECK(layout.instance_end() < full_end);
  MESSAGE("forest-sized close: " << changes << " changes moved " << moved << " blocks, at most "
                                 << most_written << " slots written a change (was every one of "
                                 << left.size() * 70 << "), " << layout.free_slots()
                                 << " slots free of " << layout.instance_end()
                                 << "; layout of the leaving change " << first_ms
                                 << " ms, of a change that only moves at most " << worst_ms
                                 << " ms");
  // Off, the same holes lay everything out again, as before T164.
  TileLayout off;
  off.reset(k_static, 100000);
  off.set_move_slots(0);
  REQUIRE(off.apply(std::span<const Request>(all.data(), all.size()), 25, false, 1u << 24, writes,
                    change, &error));
  REQUIRE(off.apply(requests, 25, false, 1u << 24, writes, change, &error));
  CHECK(change.compacted);
  CHECK(change.moved == 0);
}

// T164's moves under a random world of tiles large enough to pass `k_compact_min_free_slots`: the
// table right after every change, a tile that came back the same keeps its slots unless the change
// moved it, and free slots never left past twice the share.
TEST_CASE("tile layout: a random world of large tiles moves blocks and keeps every tile right") {
  std::mt19937 rng(20261116);
  constexpr u32 k_static = 3;
  TileLayout layout;
  layout.reset(k_static, 500);
  layout.set_move_slots(2048);  // small beside the tiles, so a close takes several changes
  constexpr u32 k_tiles = 40;
  struct Tile {
    bool present = false;
    u32 kind = 0;
  };
  Tile tiles[k_tiles];
  const u32 kinds[4][2] = {{300, 1}, {1200, 2}, {2000, 1}, {700, 7}};  // instances, pairs each
  Vector<Slot> table(k_static);
  for (u32 s = 0; s < k_static; ++s) {
    table[s].first_pair = s * 100;
    table[s].live = true;
  }
  Vector<SlotWrite> writes;
  Vector<PairShift> shifts;
  TileLayoutChange change;
  std::string error;
  u32 moved = 0;
  u32 compactions = 0;
  for (u32 step = 0; step < 200; ++step) {
    for (Tile& t : tiles) {
      const u32 roll = rng() % 16;
      if (roll == 0) t.present = !t.present;
      if (roll == 1) t.kind = rng() % 4;
    }
    u32 slot_before[k_tiles];
    for (u32 k = 0; k < k_tiles; ++k) {
      const TileBlock* held = layout.find(k + 1);
      slot_before[k] = held != nullptr ? held->inst_begin : ~u32{0};
    }
    Vector<Request> requests;
    Vector<Vector<u32>> pairs_of;
    u32 first = 0;
    for (u32 k = 0; k < k_tiles; ++k) {
      if (!tiles[k].present) continue;
      const u32 instances = kinds[tiles[k].kind][0];
      const TileBlock* held = layout.find(k + 1);
      const bool same = held != nullptr && held->instances == instances &&
                        held->pairs == instances * kinds[tiles[k].kind][1];
      requests.push_back(tile(k + 1, first, instances, instances * kinds[tiles[k].kind][1], same));
      pairs_of.push_back(Vector<u32>(instances, kinds[tiles[k].kind][1]));
      first += instances;
    }
    REQUIRE_MESSAGE(layout.apply(std::span<const Request>(requests.data(), requests.size()), 25,
                                 false, 1u << 24, writes, change, &error, &shifts),
                    error);
    compactions += change.compacted ? 1u : 0u;
    moved += change.moved;
    REQUIRE_MESSAGE(layout.validate(&error), error);
    // A tile that came back the same keeps its slots, or the change moved it.
    u32 kept_moved = 0;
    for (const Request& request : requests) {
      if (!request.same || change.compacted) continue;
      const TileBlock* held = layout.find(request.key);
      REQUIRE(held != nullptr);
      if (held->inst_begin != slot_before[request.key - 1]) ++kept_moved;
    }
    REQUIRE(kept_moved <= change.moved);
    apply_writes(std::span<const SlotWrite>(writes.data(), writes.size()),
                 std::span<const Request>(requests.data(), requests.size()),
                 std::span<const Vector<u32>>(pairs_of.data(), pairs_of.size()),
                 layout.instance_end(), table);
    drop_written(shifts, std::span<const SlotWrite>(writes.data(), writes.size()));
    apply_shifts(std::span<const PairShift>(shifts.data(), shifts.size()), table);
    REQUIRE_MESSAGE(table_matches(
                        layout, table, k_static,
                        [&tiles, &kinds](u64 key) { return kinds[tiles[key - 1].kind][1]; }, error),
                    error);
    // Never left past twice the share once the pairs are numbered: past it everything is laid out
    // again.
    if (change.tight && layout.free_slots() >= k_compact_min_free_slots)
      REQUIRE(u64{layout.free_slots()} * 100 <= 50u * u64{layout.instance_end()});
  }
  MESSAGE("200 random changes of large tiles: " << moved << " blocks moved, " << compactions
                                                << " laid out again, last " << layout.free_slots()
                                                << " slots free of " << layout.instance_end());
  CHECK(moved > 0);
}

TEST_CASE("pair shifts: composed, cut and found as a table of slots would take them one by one") {
  // Random lists of runs over 200 slots, against a plain array of first pairs (T154).
  std::mt19937 rng(20261115);
  const auto random_runs = [&rng]() {
    Vector<PairShift> runs;
    u32 at = rng() % 8;
    while (at < 200) {
      const u32 length = 1 + rng() % 20;
      const u32 value = rng() % 3 == 0 ? rng() % 1000 : (rng() % 2 == 0 ? 7u : ~u32{4});
      push_shift(runs, PairShift{at, std::min(at + length, 200u), value, rng() % 3 == 0 ? 1u : 0u});
      at += length + rng() % 10;
    }
    return runs;
  };
  Vector<PairShift> scratch;
  for (u32 trial = 0; trial < 200; ++trial) {
    Vector<u32> slow(200);
    for (u32 s = 0; s < 200; ++s)
      slow[s] = s * 3;
    Vector<u32> fast = slow;
    Vector<PairShift> composed;
    for (u32 k = 0; k < 4; ++k) {
      const Vector<PairShift> runs = random_runs();
      for (const PairShift& run : runs) {
        for (u32 s = run.begin; s < run.end; ++s)
          slow[s] = shifted(run, slow[s]);
      }
      compose_shifts(composed, std::span<const PairShift>(runs.data(), runs.size()), scratch);
    }
    // A cut: those slots take none of it.
    const u32 cut = rng() % 200;
    // `std::mt19937::result_type` is 64 bits on GCC's and Clang's library: the sum is narrowed
    // first, so both arguments are `u32` on every toolchain.
    const u32 cut_end = std::min(cut + static_cast<u32>(rng() % 30), 200u);
    Vector<PairShift> kept = composed;
    remove_shift_range(kept, cut, cut_end, scratch);
    for (u32 s = 1; s < composed.size(); ++s)
      REQUIRE(composed[s].begin >= composed[s - 1].end);
    for (u32 s = 0; s < 200; ++s) {
      const PairShift* run =
          find_shift(std::span<const PairShift>(composed.data(), composed.size()), s);
      const u32 once = run != nullptr ? shifted(*run, fast[s]) : fast[s];
      REQUIRE(once == slow[s]);
      const PairShift* left = find_shift(std::span<const PairShift>(kept.data(), kept.size()), s);
      if (s >= cut && s < cut_end) {
        REQUIRE(left == nullptr);
      } else {
        REQUIRE(((left == nullptr) == (run == nullptr)));
      }
    }
  }
}

TEST_CASE("tile layout: a random world keeps the table sorted and every tile where it says") {
  std::mt19937 rng(20260925);
  TileLayout layout;
  layout.reset(3, 500);
  // Forty tiles, each at most present, of one of a few kinds, changing kind now and then.
  constexpr u32 k_tiles = 40;
  struct Tile {
    bool present = false;
    u32 kind = 0;
  };
  Tile tiles[k_tiles];
  const u32 kinds[4][2] = {{3, 1}, {12, 25}, {40, 3}, {7, 700}};  // instances, pairs each
  Vector<Slot> table(3);
  for (u32 s = 0; s < 3; ++s) {
    table[s].first_pair = s * 100;
    table[s].live = true;
  }
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  u32 compactions = 0;
  u32 reused = 0;
  // **Under the cap and at it** (T137). At the cap the world is held to it as a streamed world's
  // pair budget holds it — the last tiles are withheld — so nearly every change finds the classes'
  // slack past the cap: the pairs are numbered again, and no tile that stayed moves a slot.
  u32 cap = 1u << 24;
  SUBCASE("under the cap") {}
  SUBCASE("at the cap") { cap = 12000; }
  u32 tights = 0;
  u32 peak_slots = 0;
  // **A table set that lags** (T154): it is brought up to date every third change, as a set is
  // when a frame next flips to it — the numberings since then composed into runs and applied first,
  // then the slots written since copied whole — and must then be the table, slot for slot.
  Vector<PairShift> shifts;
  Vector<PairShift> lag_shift;
  Vector<PairShift> scratch;
  Vector<Slot> lagging = table;
  Vector<u32> lag_written;  // slot ranges written since the set was last current, begin and end
  u64 shift_runs = 0;
  u64 slots_moved = 0;
  for (u32 step = 0; step < 400; ++step) {
    for (Tile& t : tiles) {
      const u32 roll = rng() % 16;
      if (roll == 0) t.present = !t.present;
      if (roll == 1) t.kind = rng() % 4;
    }
    for (u32 k = k_tiles; k-- > 0;) {
      u64 total = 500;
      for (const Tile& t : tiles)
        total += t.present ? u64{kinds[t.kind][0]} * kinds[t.kind][1] : 0u;
      if (total <= cap) break;
      tiles[k].present = false;
    }
    u32 slot_before[k_tiles];
    for (u32 k = 0; k < k_tiles; ++k) {
      const TileBlock* held = layout.find(k + 1);
      slot_before[k] = held != nullptr ? held->inst_begin : ~u32{0};
    }
    Vector<Request> requests;
    Vector<Vector<u32>> pairs_of;
    u32 first = 0;
    for (u32 k = 0; k < k_tiles; ++k) {
      if (!tiles[k].present) continue;
      const u32 instances = kinds[tiles[k].kind][0];
      const TileBlock* held = layout.find(k + 1);
      Vector<u32> pairs(instances, kinds[tiles[k].kind][1]);
      // The same key with the same kind is the same tile.
      const bool same = held != nullptr && held->instances == instances &&
                        held->pairs == instances * kinds[tiles[k].kind][1];
      requests.push_back(tile(k + 1, first, instances, instances * kinds[tiles[k].kind][1], same));
      pairs_of.push_back(std::move(pairs));
      first += instances;
    }
    REQUIRE_MESSAGE(layout.apply(std::span<const Request>(requests.data(), requests.size()), 25,
                                 false, cap, writes, change, &error, &shifts),
                    error);
    REQUIRE((change.tight || shifts.empty()));
    // What a numbering hands on is runs, never a record a slot: at most one a block or free run.
    REQUIRE(shifts.size() <= layout.block_count() + layout.free_count());
    compactions += change.compacted ? 1u : 0u;
    tights += change.tight ? 1u : 0u;
    reused += change.reused;
    REQUIRE_MESSAGE(layout.validate(&error), error);
    REQUIRE(layout.pair_end() <= cap);
    // A tile that stayed keeps its slots unless everything was laid out again: numbering the
    // pairs again moves none, and writes none of them.
    u32 kept_written = 0;
    for (const Request& request : requests) {
      if (!request.same || change.compacted) continue;
      const TileBlock* held = layout.find(request.key);
      REQUIRE(held != nullptr);
      REQUIRE(held->inst_begin == slot_before[request.key - 1]);
      for (const SlotWrite& write : writes) {
        if (write.inst_begin < held->inst_begin + held->inst_cap &&
            write.inst_begin + write.inst_count > held->inst_begin) {
          ++kept_written;
        }
      }
    }
    REQUIRE(kept_written == 0);
    apply_writes(std::span<const SlotWrite>(writes.data(), writes.size()),
                 std::span<const Request>(requests.data(), requests.size()),
                 std::span<const Vector<u32>>(pairs_of.data(), pairs_of.size()),
                 layout.instance_end(), table);
    // The writes carry their new numbers; the runs move the rest (T154).
    drop_written(shifts, std::span<const SlotWrite>(writes.data(), writes.size()));
    apply_shifts(std::span<const PairShift>(shifts.data(), shifts.size()), table);
    shift_runs += shifts.size();
    slots_moved += shift_slots(std::span<const PairShift>(shifts.data(), shifts.size()));
    compose_shifts(lag_shift, std::span<const PairShift>(shifts.data(), shifts.size()), scratch);
    for (const SlotWrite& write : writes) {
      lag_written.push_back(write.inst_begin);
      lag_written.push_back(write.inst_begin + write.inst_count);
    }
    if (step % 3 == 2) {
      lagging.resize(table.size());
      apply_shifts(std::span<const PairShift>(lag_shift.data(), lag_shift.size()), lagging);
      for (u32 w = 0; w < lag_written.size(); w += 2) {
        for (u32 s = lag_written[w]; s < lag_written[w + 1] && s < table.size(); ++s)
          lagging[s] = table[s];
      }
      lag_shift.clear();
      lag_written.clear();
      for (u32 s = 3; s < layout.instance_end(); ++s)
        REQUIRE(lagging[s].first_pair == table[s].first_pair);
    }
    peak_slots = std::max(peak_slots, layout.live_instances());
    // Sorted by first pair, which is all the binary search asks.
    for (u32 s = 1; s < layout.instance_end(); ++s)
      REQUIRE(table[s].first_pair >= table[s - 1].first_pair);
    // Every live tile's instances where its block says, in its order, on its pairs; and no slot
    // outside a block holds anything.
    u32 live = 0;
    for (const TileBlock& block : layout.blocks()) {
      u32 pair = block.pair_begin;
      for (u32 k = 0; k < block.instances; ++k) {
        const Slot& slot = table[block.inst_begin + k];
        REQUIRE(slot.live);
        REQUIRE(slot.key == block.key);
        REQUIRE(slot.index == k);
        REQUIRE(slot.first_pair == pair);
        pair += kinds[tiles[block.key - 1].kind][1];
      }
      live += block.instances;
    }
    u32 named = 0;
    for (u32 s = 3; s < layout.instance_end(); ++s)
      named += table[s].live ? 1u : 0u;
    REQUIRE(named == live);
    // A pair of the dispatch, found by the search: a block's own pairs lead to its own instance and
    // anything else to nothing (a null slot, or a live one the pair is past the end of).
    for (u32 pair = 500; pair < layout.pair_end(); pair += 7) {
      u32 lo = 0;
      u32 hi = layout.instance_end() - 1;
      while (lo < hi) {
        const u32 mid = (lo + hi + 1) / 2;
        if (table[mid].first_pair <= pair) {
          lo = mid;
        } else {
          hi = mid - 1;
        }
      }
      const Slot& found = table[lo];
      const u32 length = found.live && lo >= 3 ? kinds[tiles[found.key - 1].kind][1] : 0u;
      bool owned = false;
      for (const TileBlock& block : layout.blocks())
        owned = owned || (pair >= block.pair_begin && pair < block.pair_begin + block.pairs);
      REQUIRE((found.live && pair - found.first_pair < length) == owned);
    }
  }
  MESSAGE("400 random changes, cap "
          << cap << ": " << compactions << " compactions, " << tights << " numbered again ("
          << shift_runs << " runs moving " << slots_moved << " slots), " << reused
          << " blocks reused, last " << layout.block_count() << " blocks, " << layout.hole_pairs()
          << " hole pairs of " << layout.pair_end() << ", " << layout.instance_end()
          << " slots for at most " << peak_slots << " live");
  CHECK(reused > 0);
  // Under the cap as at it the holes are answered by numbering, not by laying out again (T154;
  // under the cap T137's run laid everything out again 70 times, each a write of every slot): the
  // loop held every numbering to no slot moved and none written, and the lagging set to the table.
  // What can still lay everything out is free slots past the share, which these 40 tiles of 3 to 40
  // instances never come near `k_compact_min_free_slots` of; the table stays within the classes'
  // slack and the free share of what was ever live.
  CHECK(tights > 0);
  CHECK(compactions == 0);
  CHECK(layout.instance_end() <= 3 + 2 * peak_slots + k_compact_min_free_slots);
}

namespace {

// What `shift_lists_drive` saw.
struct ShiftDrive {
  u64 allocations = 0;     // in the second flight's changes that did not grow the capacity
  u32 growths = 0;         // changes past the slot capacity, where the lists are reserved again
  u32 first_peak = 0;      // the CPU's list's most runs in the first flight
  u32 second_peak = 0;     // and in the second
  u32 pieces_peak = 0;     // the layout's blocks and free runs at most
  u32 numberings[2] = {};  // changes that numbered the pairs again, by flight
};

// A model of `GpuScene`'s lists of runs (T154) — its own CPU list, two table sets and scratch,
// built from the same `pair_shift.h` calls, not `GpuScene` itself — through two flights of a
// streamed world of small tiles held to a pair cap, so nearly every change numbers the pairs again:
// a change's runs with the slots it wrote taken out, composed into the CPU's list and two table
// sets' (one taken by each frame in turn), the CPU's list cut where a change wrote and past the
// table's end, as `write_slots` and `number_first_pairs` do. In the second flight a few slots a
// change are also settled alone, as a set's copy settles a slot a sway or a still form's lean
// marked (`settle_first_pairs`), which cuts the CPU's list inside its blocks. `reserved`: every
// list given `reserve_shift_runs`' room for the tail's slot capacity whenever that capacity is set,
// as `GpuScene::reserve_shift_lists` does.
ShiftDrive shift_lists_drive(bool reserved) {
  std::mt19937 rng(20261123);
  TileLayout layout;
  constexpr u32 k_static = 3;
  layout.reset(k_static, 500);
  constexpr u32 k_tiles = 160;
  bool present[k_tiles] = {};
  u32 kind[k_tiles] = {};
  for (u32 k = 0; k < k_tiles; ++k) {  // the world at its cap from the start
    present[k] = rng() % 2 == 0;
    kind[k] = rng() % 3;
  }
  const u32 kinds[3][2] = {{1, 9}, {2, 14}, {3, 30}};  // instances, pairs each
  constexpr u32 k_cap = 500 + 3000;
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  Vector<PairShift> shifts;
  Vector<PairShift> cpu;
  Vector<PairShift> sets[2];
  Vector<PairShift> scratch;
  u32 capacity = 0;  // `GpuScene::instance_capacity_`
  ShiftDrive out;
  for (u32 flight = 0; flight < 2; ++flight) {
    for (u32 step = 0; step < 400; ++step) {
      // A small commit: a tile or two come or go, now and then one changes its kind.
      for (u32 n = 0; n < 2; ++n) {
        const u32 k = rng() % k_tiles;
        present[k] = !present[k];
        if (rng() % 8 == 0) kind[k] = rng() % 3;
      }
      Vector<Request> requests;
      u32 first = 0;
      u64 total = 500;
      for (u32 k = 0; k < k_tiles; ++k) {
        if (!present[k]) continue;
        const u32 instances = kinds[kind[k]][0];
        const u32 pairs = instances * kinds[kind[k]][1];
        if (total + pairs > k_cap) continue;  // withheld at the cap
        total += pairs;
        const TileBlock* held = layout.find(k + 1);
        const bool same = held != nullptr && held->instances == instances && held->pairs == pairs;
        requests.push_back(tile(k + 1, first, instances, pairs, same));
        first += instances;
      }
      REQUIRE_MESSAGE(layout.apply(std::span<const Request>(requests.data(), requests.size()), 25,
                                   false, k_cap, writes, change, &error, &shifts),
                      error);
      out.pieces_peak = std::max(out.pieces_peak, layout.block_count() + layout.free_count());
      // The capacity in pages, half as much again, as `GpuScene::fit_tables` grows it.
      const u32 end = layout.instance_end();
      bool grew = false;
      if (end > capacity) {
        capacity = (end + end / 2 + 1023) / 1024 * 1024;
        grew = true;
        ++out.growths;
        if (reserved) {
          for (Vector<PairShift>* runs : {&shifts, &cpu, &sets[0], &sets[1], &scratch})
            reserve_shift_runs(*runs, capacity - k_static);
        }
      }
      const u64 before = mem::allocations_on_thread();
      remove_shift_range(cpu, end, ~u32{0}, scratch);
      for (const SlotWrite& write : writes) {
        if (write.inst_count == 0) continue;
        remove_shift_range(cpu, write.inst_begin, write.inst_begin + write.inst_count, scratch);
        remove_shift_range(shifts, write.inst_begin, write.inst_begin + write.inst_count, scratch);
      }
      if (change.tight) ++out.numberings[flight];
      if (change.tight && !shifts.empty()) {
        const std::span<const PairShift> runs(shifts.data(), shifts.size());
        compose_shifts(cpu, runs, scratch);
        compose_shifts(sets[0], runs, scratch);
        compose_shifts(sets[1], runs, scratch);
      }
      if (flight == 1) {
        for (u32 n = 0; n < 6 && end > k_static; ++n) {
          const u32 slot = k_static + rng() % (end - k_static);
          remove_shift_range(cpu, slot, slot + 1, scratch);
        }
      }
      sets[step % 2].clear();  // the frame flipped to it and took its runs
      const u64 made = mem::allocations_on_thread() - before;
      if (flight == 1 && !grew) out.allocations += made;
      const u32 bound = shift_run_bound(capacity - k_static);
      REQUIRE(cpu.size() <= bound);
      REQUIRE(sets[0].size() <= bound);
      REQUIRE(sets[1].size() <= bound);
      u32& peak = flight == 0 ? out.first_peak : out.second_peak;
      peak = std::max(peak, u32{cpu.size()});
    }
  }
  return out;
}

}  // namespace

// T215: the lists of runs that number the pairs again (T154) grew in a steady frame — engine_view's
// frame loop met 2 allocations of 448 bytes at frame 68 of the streamed trees' second flight, one
// in `push_shift`'s scratch and one in `compose_shifts`' copy back — because how many runs a list
// holds follows how the tile commits bunch and which slots a set settles, which is timing, and
// nothing reserved them. Reserved to the tail's slots where its capacity is set, the same drive
// allocates nothing; unreserved, it allocates whenever the second flight cuts the CPU's list past
// what the first left it room for, which the drive does every time, not by luck. The drive is a
// model of `GpuScene`'s lists, not `GpuScene`: it proves the bound and the reservation pattern;
// that `GpuScene::reserve_shift_lists` covers every list the scene holds is shown on the device by
// `engine_view.frame_loop`'s streamed trees.
TEST_CASE("pair shifts: lists reserved to the tail's slots allocate nothing in a second flight") {
  const ShiftDrive bare = shift_lists_drive(false);
  const ShiftDrive held = shift_lists_drive(true);
  MESSAGE("unreserved: " << bare.allocations << " allocations in the second flight; reserved: "
                         << held.allocations << "; the CPU's list at most " << bare.first_peak
                         << " runs in the first flight and " << bare.second_peak
                         << " in the second, the layout at most " << bare.pieces_peak
                         << " blocks and free runs, " << held.growths << " capacity growths, "
                         << bare.numberings[0] << " and " << bare.numberings[1] << " numberings");
  // The drive does what it is for: the second flight cuts the CPU's list past the first's runs,
  // and past one run a block or free run, which is why no bound smaller than the slots holds.
  CHECK(bare.numberings[0] > 0);
  CHECK(bare.first_peak > 0);
  CHECK(bare.second_peak > bare.first_peak);
  CHECK(bare.second_peak > bare.pieces_peak);
  CHECK(bare.allocations > 0);
  CHECK(held.allocations == 0);
  // The same changes either way: the reservation changes no run.
  CHECK(held.second_peak == bare.second_peak);
}

// **No grouping of tiles into changes grows a list past its declared tiles** (F37; renderer.md,
// "The frame loop allocates nothing"). engine_view's frame loop once allocated in a streamed
// world's second flight: it handed tiles over in a grouping the first never had, and the layout's
// writes, blocks by slot and free runs passed what the first flight had grown them to. Here forty
// tiles go by first as a ring of three, one tile a change, placed, freed and numbered again; then,
// counted, in the worst groupings and other orders — all at once, half freed, rewritten smaller,
// reversed, laid out again on request, a third, none — and that second pass allocates nothing,
// because every list was reserved from the caller's declared forty (`TileLayout::reserve`,
// `writes_bound`), which no grouping of those tiles can pass.
TEST_CASE("tile layout: no grouping of changes grows a list past its declared tiles") {
  constexpr u32 k_tiles = 40;
  // Tiles of 100 to 1,300 instances, smaller by 40 for each step of `shrink`: enough slots that
  // free ones past the minimum move blocks (T164) and holes past it number the pairs again.
  const auto count_of = [](u32 k, u32 shrink) { return 100 * (1 + (k * 7) % 13) - 40 * shrink; };
  const auto pairs_of = [&](u32 k, u32 shrink) { return count_of(k, shrink) * (2 + k % 4); };
  TileLayout layout;
  layout.reset(64, 512);
  layout.set_move_slots(4096);
  layout.reserve(k_tiles);
  Vector<SlotWrite> writes;
  writes.reserve(TileLayout::writes_bound(k_tiles));
  Vector<PairShift> shifts;
  shifts.reserve(4 * k_tiles + 3);  // a run a block or free run (the caller's, by its slots)
  Vector<Request> requests;
  requests.reserve(k_tiles);  // the caller's, one a block it hands over
  struct Pick {
    u32 k = 0;
    u32 shrink = 0;
  };
  TileLayoutChange change;
  u64 counted = 0;
  bool tight = false, moved = false, compacted = false, reused = false;
  u32 most_blocks[2] = {0, 0};
  std::string why;
  const auto apply = [&](std::span<const Pick> picks, u32 pass, bool force) {
    const u64 before = mem::allocations_on_thread();
    requests.clear();
    u32 first = 0;
    for (const Pick& pick : picks) {
      Request r =
          tile(1000 + pick.k, first, count_of(pick.k, pick.shrink), pairs_of(pick.k, pick.shrink));
      const TileBlock* held = layout.find(r.key);
      r.same = held != nullptr && held->instances == r.instances && held->pairs == r.pairs;
      requests.push_back(r);
      first += r.instances;
    }
    const bool ok = layout.apply(std::span<const Request>(requests.data(), requests.size()), 25,
                                 force, 1u << 20, writes, change, nullptr, &shifts);
    if (pass == 1) counted += mem::allocations_on_thread() - before;
    most_blocks[pass] = std::max(most_blocks[pass], layout.block_count());
    if (pass == 1) {
      tight = tight || change.tight;
      moved = moved || change.moved > 0;
      compacted = compacted || change.compacted;
      reused = reused || change.reused > 0;
    }
    return ok && layout.validate(&why);  // after the count: the check allocates
  };
  Vector<Pick> picks;
  picks.reserve(k_tiles);
  // The first pass: a ring of three over the tiles in order, one in and one out a change.
  for (u32 k = 0; k < k_tiles + 3; ++k) {
    picks.clear();
    for (u32 t = k >= 2 ? k - 2 : 0; t <= k && t < k_tiles; ++t)
      picks.push_back(Pick{t, 0});
    REQUIRE_MESSAGE(apply(std::span<const Pick>(picks.data(), picks.size()), 0, false), why);
  }
  // The second pass, counted.
  const auto pass = [&](auto select, bool force = false) {
    picks.clear();
    for (u32 i = 0; i < k_tiles; ++i) {
      Pick pick;
      if (select(i, pick)) picks.push_back(pick);
    }
    return apply(std::span<const Pick>(picks.data(), picks.size()), 1, force);
  };
  const auto spread = [](u32 i) { return (i * 17) % k_tiles; };  // 17 is prime to 40
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(i), 0};
                  return true;
                }),
                why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(i), 0};
                  return p.k % 5 != 0;
                }),
                why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(i), 0};
                  return p.k % 2 == 1;
                }),
                why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(i), spread(i) % 2 == 0 ? 1u : 0u};
                  return true;
                }),
                why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{k_tiles - 1 - i, 0};
                  return true;
                }),
                why);
  CHECK_MESSAGE(pass(
                    [&](u32 i, Pick& p) {
                      p = Pick{i, 0};
                      return true;
                    },
                    true),
                why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(i), 0};
                  return p.k % 3 == 0;
                }),
                why);
  CHECK_MESSAGE(pass([&](u32, Pick&) { return false; }), why);
  CHECK_MESSAGE(pass([&](u32 i, Pick& p) {
                  p = Pick{spread(k_tiles - 1 - i), 2};
                  return true;
                }),
                why);
  MESSAGE("the first pass held at most " << most_blocks[0] << " blocks, the second "
                                         << most_blocks[1] << "; the second made " << counted
                                         << " allocations");
  CHECK(most_blocks[1] > most_blocks[0]);  // the grouping reached past what the first pass grew
  CHECK(tight);  // and took every path a change has: numbered again, moved, laid out, reused
  CHECK(moved);
  CHECK(compacted);
  CHECK(reused);
  CHECK(counted == 0);
}
