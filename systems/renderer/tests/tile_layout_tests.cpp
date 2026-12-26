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
#include <initializer_list>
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

// A run of slots, as `GpuScene::InstanceRange` is one.
struct SlotRange {
  u32 begin = 0;
  u32 end = 0;
};

// One form of what `GpuScene` keeps of the numberings (T154), over first pairs alone: the CPU's
// table and its pending list, and two table sets, each a table on the device and its own list.
struct ShiftTables {
  Vector<u32> table;
  Vector<PairShift> change;
  Vector<PairShift> cpu;
  Vector<PairShift> scratch;
  Vector<u32> device[2];
  Vector<PairShift> set[2];
};

void take_run(Vector<u32>& table, const PairShift& run, u32 from, u32 to) {
  for (u32 s = from; s < to; ++s)
    table[s] = shifted(run, table[s]);
}

// `GpuScene::write_slots`' records: a live slot's pairs are its request's, `each[source]` apiece.
void write_first_pairs(std::span<const SlotWrite> writes, std::span<const u32> each,
                       Vector<u32>& table) {
  for (const SlotWrite& write : writes) {
    u32 pair = write.pair_begin;
    for (u32 k = 0; k < write.inst_count; ++k) {
      table[write.inst_begin + k] = pair;
      if (write.source != ~u32{0} && k < write.live) pair += each[write.source];
    }
  }
}

// **The form the lists had until R210**, kept here as the reference: every write and every settled
// slot cut out of the CPU's list where it stands, one at a time, and a set's list never cut.
void change_one_by_one(ShiftTables& t, std::span<const SlotWrite> writes,
                       std::span<const u32> each, u32 end, bool tight) {
  remove_shift_range(t.cpu, end, ~u32{0}, t.scratch);
  for (const SlotWrite& write : writes)
    remove_shift_range(t.cpu, write.inst_begin, write.inst_begin + write.inst_count, t.scratch);
  write_first_pairs(writes, each, t.table);
  if (!tight) return;
  for (const SlotWrite& write : writes)
    remove_shift_range(t.change, write.inst_begin, write.inst_begin + write.inst_count, t.scratch);
  const std::span<const PairShift> runs(t.change.data(), t.change.size());
  compose_shifts(t.cpu, runs, t.scratch);
  for (Vector<PairShift>& set : t.set)
    compose_shifts(set, runs, t.scratch);
}

void settle_one_by_one(ShiftTables& t, std::span<const SlotRange> copied) {
  for (const SlotRange& range : copied) {
    for (const PairShift& run : t.cpu) {
      const u32 from = std::max(run.begin, range.begin);
      const u32 to = std::min(run.end, range.end);
      if (from < to) take_run(t.table, run, from, to);
    }
    remove_shift_range(t.cpu, range.begin, range.end, t.scratch);
  }
}

// The expansion's runs as `prepare_tables` listed them until R210.
Vector<PairShift> expansion_one_by_one(std::span<const PairShift> shifts,
                                       std::span<const SlotRange> copied, u32 slots_end) {
  Vector<PairShift> out;
  u32 prefix = 0;
  usize c = 0;
  for (const PairShift& shift : shifts) {
    if (shift.set != 0) continue;
    u32 at = shift.begin;
    const u32 last = std::min(shift.end, slots_end);
    while (at < last) {
      while (c < copied.size() && copied[c].end <= at)
        ++c;
      const u32 stop = c < copied.size() ? std::min(last, std::max(at, copied[c].begin)) : last;
      if (stop > at) {
        out.push_back(PairShift{at, stop, prefix, 0});
        prefix += stop - at;
      }
      at = c < copied.size() && copied[c].begin <= stop ? std::max(stop, copied[c].end) : stop;
    }
  }
  return out;
}

// **The form they have now**: `GpuScene::write_slots` and `number_first_pairs`, call for call.
void change_swept(ShiftTables& t, std::span<const SlotWrite> writes, std::span<const u32> each,
                  Vector<u32>& write_order, u32 end, bool tight) {
  order_writes(writes, write_order);
  const std::span<const u32> order(write_order.data(), write_order.size());
  const auto take = [&t](const PairShift& run, u32 from, u32 to) {
    take_run(t.table, run, from, to);
  };
  take_written_shifts(t.cpu, writes, order, end, t.scratch, take);
  for (Vector<PairShift>& set : t.set)
    drop_written_shifts(set, writes, order, end, t.scratch);
  write_first_pairs(writes, each, t.table);
  if (!tight) return;
  drop_written_shifts(t.change, writes, order, end, t.scratch);
  for (Vector<PairShift>& set : t.set)
    compose_shifts(set, std::span<const PairShift>(t.change.data(), t.change.size()), t.scratch);
  take_written_shifts(t.change, writes, order, end, t.scratch, take);
  compose_shifts(t.cpu, std::span<const PairShift>(t.change.data(), t.change.size()), t.scratch);
}

// A set's flip on the device: its runs over its table, then the records the CPU's table copies.
void flip(ShiftTables& t, u32 s, std::span<const SlotRange> copied) {
  for (const PairShift& run : t.set[s])
    take_run(t.device[s], run, run.begin, std::min(run.end, u32{t.device[s].size()}));
  for (const SlotRange& range : copied) {
    for (u32 slot = range.begin; slot < range.end; ++slot)
      t.device[s][slot] = t.table[slot];
  }
  t.set[s].clear();
}

// The number a reader finds: the table's, through what is pending (`table_first_pair`).
u32 read_through(const ShiftTables& t, u32 slot) {
  const PairShift* run = find_shift(std::span<const PairShift>(t.cpu.data(), t.cpu.size()), slot);
  return run != nullptr ? shifted(*run, t.table[slot]) : t.table[slot];
}

// What `shift_forms_drive` saw.
struct FormsDrive {
  u32 differ = 0;       // slots or runs the two forms disagree on, by any of the checks
  u32 wrong = 0;        // slots of the swept form that are not the plain table's
  u32 past_bound = 0;   // lists of the swept form longer than `shift_run_bound`
  u64 allocations = 0;  // the swept form's, in changes and settles, the capacity's growths apart
  u32 growths = 0;
  u32 numberings = 0;
  u32 parts = 0;        // blocks rewritten from their middle (G202)
  u32 lone = 0;         // slots marked alone
  u32 old_peak = 0;     // the CPU's list's most runs, one cut at a time
  u32 swept_peak = 0;   // and swept
  u32 set_peak = 0;     // a set's list's most runs, swept
};

// **Both forms through one streamed world**, in step: 160 tiles of 3 to 150 slots held to a pair
// cap, so nearly every change numbers the pairs again; tiles arrive, leave, change their kind and
// are rewritten from some instance on; slots are marked alone, as a sway or a still form's lean
// marks them; and a set is flipped to every step or every few, copying the slots written since.
// The judge is neither form but a **plain table** with no list at all: every numbering given to
// every slot it names as it comes, then the change's writes, which is what the lists put off.
// `tiles` is what the caller declared (0: nothing), and `reserved` gives the swept form's lists
// their room where the capacity is set, as `GpuScene::reserve_shift_lists` does.
FormsDrive shift_forms_drive(u32 seed, u32 tiles, bool reserved) {
  constexpr u32 k_static = 3;
  constexpr u32 k_tiles = 160;
  constexpr u32 k_cap = 500 + 12000;
  const u32 kinds[3][2] = {{3, 30}, {40, 6}, {150, 2}};  // instances, pairs each
  std::mt19937 rng(seed);
  // `result_type` is 64 bits on GCC's and Clang's library: narrowed once, here.
  const auto roll = [&rng](u32 n) { return static_cast<u32>(rng() % n); };
  TileLayout layout;
  layout.reset(k_static, 500);
  bool present[k_tiles] = {};
  u32 kind[k_tiles] = {};
  for (u32 k = 0; k < k_tiles; ++k) {
    present[k] = roll(2) == 0;
    kind[k] = roll(3);
  }
  ShiftTables old_form;
  ShiftTables swept;
  for (ShiftTables* t : {&old_form, &swept}) {
    t->table.assign(k_static, 0u);
    for (Vector<u32>& device : t->device)
      device.assign(k_static, 0u);
  }
  Vector<u32> plain(k_static, 0u);
  Vector<SlotRange> pending[2];  // the slots written since each set's flip, the same in both forms
  Vector<u32> write_order;
  write_order.reserve(TileLayout::writes_bound(k_tiles));
  Vector<SlotWrite> writes;
  TileLayoutChange change;
  std::string error;
  u32 capacity = 0;  // `GpuScene::instance_capacity_`
  FormsDrive out;
  for (u32 step = 0; step < 600; ++step) {
    for (u32 n = 0; n < 2; ++n) {
      const u32 k = roll(k_tiles);
      present[k] = !present[k];
      if (roll(8) == 0) kind[k] = roll(3);
    }
    Vector<Request> requests;
    Vector<u32> each;
    u32 first = 0;
    u64 total = 500;
    for (u32 k = 0; k < k_tiles; ++k) {
      if (!present[k]) continue;
      const u32 instances = kinds[kind[k]][0];
      const u32 pairs = instances * kinds[kind[k]][1];
      if (total + pairs > k_cap) continue;  // withheld at the cap
      total += pairs;
      const TileBlock* held = layout.find(k + 1);
      Request request = tile(k + 1, first, instances, pairs,
                             held != nullptr && held->instances == instances &&
                                 held->pairs == pairs);
      if (request.same && roll(24) == 0) {  // told what changed: rewritten from there on (G202)
        request.same = false;
        request.keep = 1 + roll(instances - 1);
        request.keep_pairs = request.keep * kinds[kind[k]][1];
      }
      requests.push_back(request);
      each.push_back(kinds[kind[k]][1]);
      first += instances;
    }
    REQUIRE_MESSAGE(layout.apply(std::span<const Request>(requests.data(), requests.size()), 25,
                                 false, k_cap, writes, change, &error, &swept.change),
                    error);
    old_form.change = swept.change;
    out.numberings += change.tight ? 1u : 0u;
    const u32 end = layout.instance_end();
    if (end > capacity) {  // in pages, half as much again, as `GpuScene::fit_tables` grows it
      capacity = (end + end / 2 + 1023) / 1024 * 1024;
      ++out.growths;
      if (reserved) {
        for (Vector<PairShift>* runs :
             {&swept.change, &swept.cpu, &swept.set[0], &swept.set[1], &swept.scratch})
          reserve_shift_runs(*runs, capacity - k_static, tiles);
      }
    }
    const u32 bound = shift_run_bound(capacity - k_static, tiles);
    out.past_bound += swept.change.size() > bound ? 1u : 0u;  // as the layout returned it
    for (ShiftTables* t : {&old_form, &swept}) {
      t->table.resize(end, 0u);
      for (Vector<u32>& device : t->device)
        device.resize(end, 0u);
    }
    for (const SlotWrite& write : writes) {
      if (write.inst_count == 0) continue;
      out.parts += write.skip != 0 ? 1u : 0u;
      for (Vector<SlotRange>& set : pending)
        set.push_back(SlotRange{write.inst_begin, write.inst_begin + write.inst_count});
    }
    const std::span<const SlotWrite> written(writes.data(), writes.size());
    const std::span<const u32> pairs_each(each.data(), each.size());
    plain.resize(end, 0u);
    for (const PairShift& run : old_form.change)  // still as the layout returned it
      take_run(plain, run, run.begin, run.end);
    write_first_pairs(written, pairs_each, plain);
    change_one_by_one(old_form, written, pairs_each, end, change.tight);
    u64 before = mem::allocations_on_thread();
    change_swept(swept, written, pairs_each, write_order, end, change.tight);
    out.allocations += mem::allocations_on_thread() - before;
    // Slots marked alone, anywhere in the tail.
    for (u32 n = roll(24); n > 0 && end > k_static; --n) {
      const u32 slot = k_static + roll(end - k_static);
      for (Vector<SlotRange>& set : pending)
        set.push_back(SlotRange{slot, slot + 1});
      ++out.lone;
    }
    const auto bounded = [&]() {
      out.swept_peak = std::max(out.swept_peak, u32{swept.cpu.size()});
      out.old_peak = std::max(out.old_peak, u32{old_form.cpu.size()});
      out.past_bound += swept.change.size() > bound ? 1u : 0u;
      out.past_bound += swept.cpu.size() > bound ? 1u : 0u;
      for (const Vector<PairShift>& set : swept.set) {
        out.set_peak = std::max(out.set_peak, u32{set.size()});
        out.past_bound += set.size() > bound ? 1u : 0u;
      }
    };
    bounded();
    // A frame flips to a set; now and then two changes come between two frames, or five.
    if (roll(5) != 0) {
      const u32 s = step % 2;
      Vector<SlotRange>& runs = pending[s];
      std::sort(runs.begin(), runs.end(),
                [](const SlotRange& a, const SlotRange& b) { return a.begin < b.begin; });
      Vector<SlotRange> copied;
      for (SlotRange run : runs) {
        run.end = std::min(run.end, end);
        if (run.begin >= run.end) continue;
        if (!copied.empty() && run.begin <= copied.back().end) {
          copied.back().end = std::max(copied.back().end, run.end);
        } else {
          copied.push_back(run);
        }
      }
      runs.clear();
      const std::span<const SlotRange> copies(copied.data(), copied.size());
      settle_one_by_one(old_form, copies);
      before = mem::allocations_on_thread();
      settle_shifts(swept.cpu, copies, swept.scratch,
                    [&swept](const PairShift& run, u32 from, u32 to) {
                      take_run(swept.table, run, from, to);
                    });
      out.allocations += mem::allocations_on_thread() - before;
      bounded();
      // What the frame stages: every copied record's number, and the expansion's runs, the same.
      for (const SlotRange& range : copied) {
        for (u32 slot = range.begin; slot < range.end; ++slot)
          out.differ += swept.table[slot] != old_form.table[slot] ? 1u : 0u;
      }
      const std::span<const PairShift> swept_shifts(swept.set[s].data(), swept.set[s].size());
      const Vector<PairShift> want = expansion_one_by_one(
          std::span<const PairShift>(old_form.set[s].data(), old_form.set[s].size()), copies, end);
      const ShiftExpansion counted = expand_shifts(swept_shifts, copies, end, nullptr);
      Vector<PairShift> made(counted.runs);
      const ShiftExpansion filled = expand_shifts(swept_shifts, copies, end, made.data());
      out.differ += counted.runs != want.size() || filled.runs != counted.runs ||
                            filled.slots != counted.slots
                        ? 1u
                        : 0u;
      u32 slots = 0;
      for (u32 r = 0; r < want.size() && r < made.size(); ++r) {
        out.differ += made[r].begin != want[r].begin || made[r].end != want[r].end ||
                              made[r].value != want[r].value || made[r].set != want[r].set
                          ? 1u
                          : 0u;
        slots += want[r].end - want[r].begin;
      }
      out.differ += slots != counted.slots ? 1u : 0u;
      // And by the plain table: a live slot whose number the set has not got is copied or expanded,
      // and no slot is both.
      Vector<u8> staged(end, u8{0});
      for (const SlotRange& range : copied) {
        for (u32 slot = range.begin; slot < range.end; ++slot)
          staged[slot] = 1;
      }
      for (const PairShift& run : made) {
        for (u32 slot = run.begin; slot < run.end; ++slot) {
          out.wrong += staged[slot] != 0 ? 1u : 0u;
          staged[slot] = 1;
        }
      }
      for (const TileBlock& block : layout.blocks()) {
        for (u32 slot = block.inst_begin; slot < block.inst_begin + block.instances; ++slot)
          out.wrong += staged[slot] == 0 && swept.device[s][slot] != plain[slot] ? 1u : 0u;
      }
      flip(old_form, s, copies);
      flip(swept, s, copies);
      // The set the frame reads is the plain table, slot for slot, in both forms.
      for (u32 slot = 0; slot < end; ++slot) {
        out.differ += swept.device[s][slot] != old_form.device[s][slot] ? 1u : 0u;
        out.wrong += swept.device[s][slot] != plain[slot] ? 1u : 0u;
      }
    }
    // Every slot reads the plain table's number, holes and slack too, and every live one the number
    // its block says.
    for (u32 slot = 0; slot < end; ++slot) {
      out.differ += read_through(swept, slot) != read_through(old_form, slot) ? 1u : 0u;
      out.wrong += read_through(swept, slot) != plain[slot] ? 1u : 0u;
    }
    for (const TileBlock& block : layout.blocks()) {
      const u32 apiece = block.pairs / block.instances;
      for (u32 k = 0; k < block.instances; ++k) {
        out.wrong +=
            read_through(swept, block.inst_begin + k) != block.pair_begin + k * apiece ? 1u : 0u;
      }
    }
  }
  return out;
}

bool same_runs(const Vector<PairShift>& runs, std::initializer_list<PairShift> want) {
  if (runs.size() != want.size()) return false;
  u32 i = 0;
  for (const PairShift& w : want) {
    const PairShift& run = runs[i++];
    if (run.begin != w.begin || run.end != w.end || run.value != w.value || run.set != w.set)
      return false;
  }
  return true;
}

// A numbering of a tail that begins at slot `first`: free runs of `open` slots and blocks of
// `block` in turn, `tiles` of each and a block last, every one with a value of its own, so that
// none merge.
Vector<PairShift> numbered_in_turn(u32 first, u32 tiles, u32 open, u32 block, u32 by) {
  Vector<PairShift> runs;
  u32 at = first;
  for (u32 t = 0; t < tiles; ++t) {
    push_shift(runs, PairShift{at, at + open, 1000 * t + by, 1});
    at += open;
    push_shift(runs, PairShift{at, at + block, t + by, 0});
    at += block;
  }
  return runs;
}

}  // namespace

// R210. The lists of pending numberings, bounded by the blocks: what a lone settle, a block
// rewritten from its middle, a tile that leaves and one that arrives each do to one run over a
// whole block, by hand.
TEST_CASE("pair shifts: a lone settle takes its chunk, and a tile's whole block leaves exactly") {
  static_assert(k_settle_chunk == 32);  // the numbers below
  Vector<PairShift> scratch;
  Vector<SlotRange> taken;
  const auto take = [&taken](const PairShift&, u32 from, u32 to) {
    taken.push_back(SlotRange{from, to});
  };
  const PairShift whole{72, 264, 5, 0};  // three blocks moved by one distance, one run

  // Slot 100 settled alone: its chunk, 96 to 128, takes the number, and the edges are the chunk's.
  Vector<PairShift> runs = {whole};
  const SlotRange lone[1] = {{100, 101}};
  settle_shifts(runs, std::span<const SlotRange>(lone), scratch, take);
  CHECK(same_runs(runs, {{72, 96, 5, 0}, {128, 264, 5, 0}}));
  REQUIRE(taken.size() == 1);
  CHECK(taken[0].begin == 96);
  CHECK(taken[0].end == 128);
  // Another slot of the chunk: nothing is pending there, and the list is as it was.
  const SlotRange again[1] = {{127, 128}};
  settle_shifts(runs, std::span<const SlotRange>(again), scratch, take);
  CHECK(taken.size() == 1);
  CHECK(runs.size() == 2);
  // The block's first slot: the chunk reaches before the block, where no run is.
  const SlotRange front[1] = {{72, 73}};
  settle_shifts(runs, std::span<const SlotRange>(front), scratch, take);
  CHECK(same_runs(runs, {{128, 264, 5, 0}}));
  REQUIRE(taken.size() == 2);
  CHECK(taken[1].begin == 72);
  CHECK(taken[1].end == 96);

  // A tile's whole block (120 to 152) leaves: its slots are written, so nothing is taken, and the
  // cut is the block's own, off the chunks.
  taken.clear();
  Vector<u32> write_order;
  const auto written = [&](Vector<PairShift>& list, std::span<const SlotWrite> writes, u32 end) {
    order_writes(writes, write_order);
    take_written_shifts(list, writes, std::span<const u32>(write_order.data(), write_order.size()),
                        end, scratch, take);
  };
  const SlotWrite leaves[1] = {{120, 32, 900, ~u32{0}, 0, 0}};
  runs = {whole};
  written(runs, leaves, 1000);
  CHECK(same_runs(runs, {{72, 120, 5, 0}, {152, 264, 5, 0}}));
  CHECK(taken.empty());
  // One arrives there, smaller, and what the split left is written null; and the tail ends at 200.
  const SlotWrite arrives[2] = {{120, 20, 900, 0, 20, 0}, {140, 12, 940, ~u32{0}, 0, 0}};
  runs = {whole};
  written(runs, arrives, 200);
  CHECK(same_runs(runs, {{72, 120, 5, 0}, {152, 200, 5, 0}}));
  CHECK(taken.empty());

  // A block (120 to 264) rewritten from its 14th instance on: the kept slots of the chunk the
  // write begins in take their number, back to the chunk's edge and no further than the block's.
  const SlotWrite part[1] = {{134, 130, 900, 0, 130, 14}};
  runs = {whole};
  written(runs, part, 1000);
  CHECK(same_runs(runs, {{72, 128, 5, 0}}));
  REQUIRE(taken.size() == 1);
  CHECK(taken[0].begin == 128);
  CHECK(taken[0].end == 134);
  const SlotWrite near_front[1] = {{124, 140, 900, 0, 140, 4}};
  taken.clear();
  runs = {whole};
  written(runs, near_front, 1000);
  CHECK(same_runs(runs, {{72, 120, 5, 0}}));
  REQUIRE(taken.size() == 1);
  CHECK(taken[0].begin == 120);
  CHECK(taken[0].end == 124);
  // A set's list keeps the block's run whole: the frame's copies win over it.
  runs = {whole};
  order_writes(part, write_order);
  drop_written_shifts(runs, part,
                      std::span<const u32>(write_order.data(), write_order.size()), 1000, scratch);
  CHECK(same_runs(runs, {whole}));
  // Rewritten, then moved by the same change: written null whole, and nothing of it is taken.
  const SlotWrite moved[2] = {{134, 130, 900, 0, 130, 14}, {120, 144, 900, ~u32{0}, 0, 0}};
  taken.clear();
  runs = {whole};
  written(runs, moved, 1000);
  CHECK(same_runs(runs, {{72, 120, 5, 0}}));
  CHECK(taken.empty());
}

// R210. The worst a list can be cut: as many free runs as blocks, none alike, a tail that begins
// and ends off a chunk's edge, and one slot settled alone in every other chunk between two
// numberings, so both edges of each such chunk cut the list. It fits the bound with nothing
// allocated, and every slot reads what it would had each numbering been given to it as it came.
TEST_CASE("pair shifts: the worst a list can be cut fits its bound") {
  constexpr u32 k_first = 3;
  struct World {
    u32 tiles = 0;
    u32 open = 0;   // slots a free run
    u32 block = 0;  // slots a block
  };
  // The fewest slots a piece holds; blocks many chunks long; blocks and runs of about a chunk.
  for (const World& world : {World{40, 4, 4}, World{7, 4, 1000}, World{40, 36, 52}}) {
    CAPTURE(world.tiles);
    CAPTURE(world.block);
    const u32 slots = world.tiles * (world.open + world.block);
    const u32 bound = shift_run_bound(slots, world.tiles);
    const Vector<PairShift> one =
        numbered_in_turn(k_first, world.tiles, world.open, world.block, 1);
    const Vector<PairShift> two =
        numbered_in_turn(k_first, world.tiles, world.open, world.block, 5);
    Vector<SlotRange> lone;
    for (u32 slot = k_first + 40; slot < k_first + slots; slot += 2 * k_settle_chunk)
      lone.push_back(SlotRange{slot, slot + 1});
    Vector<u32> table(k_first + slots, 0u);
    Vector<u32> plain = table;
    for (const Vector<PairShift>* numbering : {&one, &two}) {
      for (const PairShift& run : *numbering)
        take_run(plain, run, run.begin, run.end);
    }
    Vector<PairShift> runs;
    Vector<PairShift> scratch;
    reserve_shift_runs(runs, slots, world.tiles);
    reserve_shift_runs(scratch, slots, world.tiles);
    const u64 before = mem::allocations_on_thread();
    compose_shifts(runs, std::span<const PairShift>(one.data(), one.size()), scratch);
    settle_shifts(runs, std::span<const SlotRange>(lone.data(), lone.size()), scratch,
                  [&table](const PairShift& run, u32 from, u32 to) {
                    take_run(table, run, from, to);
                  });
    compose_shifts(runs, std::span<const PairShift>(two.data(), two.size()), scratch);
    const u64 made = mem::allocations_on_thread() - before;
    MESSAGE(slots << " slots, " << world.tiles << " blocks: " << runs.size() << " runs, bound "
                  << bound);
    CHECK(made == 0);
    CHECK(runs.size() > 2 * world.tiles);  // the chunks did cut it
    CHECK(runs.size() <= bound);
    CHECK(runs.size() <= shift_run_bound(slots, 0));
    u32 wrong = 0;
    for (u32 slot = 0; slot < k_first + slots; ++slot) {
      const PairShift* run =
          find_shift(std::span<const PairShift>(runs.data(), runs.size()), slot);
      wrong += (run != nullptr ? shifted(*run, table[slot]) : table[slot]) != plain[slot] ? 1u : 0u;
    }
    CHECK(wrong == 0);
  }
}

// R210. Past the bound, which takes a caller that hands over more blocks than it declared: the list
// grows, and every run is kept.
TEST_CASE("pair shifts: a list past its declared blocks grows and drops nothing") {
  const Vector<PairShift> one = numbered_in_turn(3, 40, 4, 4, 1);
  Vector<PairShift> runs;
  Vector<PairShift> scratch;
  reserve_shift_runs(runs, 320, 1);  // forty blocks and forty free runs, where one was declared
  reserve_shift_runs(scratch, 320, 1);
  REQUIRE(one.size() == 80);
  REQUIRE(runs.capacity() < one.size());
  const u64 before = mem::allocations_on_thread();
  compose_shifts(runs, std::span<const PairShift>(one.data(), one.size()), scratch);
  CHECK(mem::allocations_on_thread() > before);
  REQUIRE(runs.size() == one.size());
  u32 differ = 0;
  for (u32 r = 0; r < one.size(); ++r) {
    differ += runs[r].begin != one[r].begin || runs[r].end != one[r].end ||
                      runs[r].value != one[r].value || runs[r].set != one[r].set
                  ? 1u
                  : 0u;
  }
  CHECK(differ == 0);
}

// R210. The lists swept against a plain table that keeps none and against the lists as they were,
// cut one slot at a time, through the same streamed world: every slot reads the plain table's
// number after every change, every record a set copies and every run its expansion takes is the old
// form's, the set on the device is the plain table slot for slot, and no list of the swept form
// passes its bound, declared or not.
TEST_CASE("pair shifts: the swept lists carry what the lists cut slot by slot carried") {
  for (const u32 seed : {20261223u, 20261224u, 20261225u}) {
    for (const u32 tiles : {160u, 0u}) {
      CAPTURE(seed);
      CAPTURE(tiles);
      const FormsDrive drive = shift_forms_drive(seed, tiles, true);
      MESSAGE("600 changes, " << drive.numberings << " numberings, " << drive.parts
                              << " blocks rewritten in part, " << drive.lone
                              << " slots marked alone: the CPU's list at most " << drive.old_peak
                              << " runs cut slot by slot and " << drive.swept_peak
                              << " swept, a set's at most " << drive.set_peak);
      CHECK(drive.wrong == 0);
      CHECK(drive.differ == 0);
      CHECK(drive.past_bound == 0);
      // The drive does what it is for.
      CHECK(drive.numberings > 0);
      CHECK(drive.parts > 0);
      CHECK(drive.lone > 0);
      CHECK(drive.old_peak > drive.swept_peak);
    }
  }
}

// T215: the lists of runs that number the pairs again (T154) grew in a steady frame — engine_view's
// frame loop met 2 allocations of 448 bytes at frame 68 of the streamed trees' second flight, one
// in `push_shift`'s scratch and one in `compose_shifts`' copy back — because how many runs a list
// holds follows how the tile commits bunch and which slots a set settles, which is timing, and
// nothing reserved them. Reserved to their bound where the tail's capacity is set (the slots until
// R210, the blocks and the chunks since), the drive allocates nothing in any change or settle;
// unreserved, it allocates. The drive is a model of `GpuScene`'s lists, not `GpuScene`: it proves
// the bound and the reservation pattern; that `GpuScene::reserve_shift_lists` covers every list the
// scene holds is shown on the device by `engine_view.frame_loop`'s streamed trees.
TEST_CASE("pair shifts: lists reserved to their bound allocate nothing in a streamed world") {
  for (const u32 tiles : {160u, 0u}) {
    CAPTURE(tiles);
    const FormsDrive bare = shift_forms_drive(20261123u, tiles, false);
    const FormsDrive held = shift_forms_drive(20261123u, tiles, true);
    MESSAGE("unreserved: " << bare.allocations << " allocations; reserved: " << held.allocations
                           << ", " << held.growths << " capacity growths");
    CHECK(bare.allocations > 0);
    CHECK(held.allocations == 0);
    // The same changes either way: the reservation changes no run.
    CHECK(held.swept_peak == bare.swept_peak);
    CHECK(held.set_peak == bare.set_peak);
  }
}

// The bound itself (R210): a run a block and a free run, and a chunk's edge every 32 slots; by the
// fewest slots a block holds where no blocks were declared; and never more than a run a slot.
TEST_CASE("pair shifts: the lists' bound follows the declared blocks, not the slots") {
  CHECK(shift_run_bound(0, 0) == 0);
  CHECK(shift_run_bound(3, 5) == 3);
  CHECK(shift_run_bound(540000, 9300) == 2 * 9300 + 1 + 540000 / 32 + 2);
  CHECK(shift_run_bound(540000, 0) == 540000 / 4 + 1 + 540000 / 32 + 2);
  // More blocks declared than the slots could hold: the slots' own count of pieces.
  CHECK(shift_run_bound(4096, 100000) == shift_run_bound(4096, 0));
  Vector<PairShift> runs;
  reserve_shift_runs(runs, 540000, 9300);
  CHECK(runs.capacity() == shift_run_bound(540000, 9300));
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
