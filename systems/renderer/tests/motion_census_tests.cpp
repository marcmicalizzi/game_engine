// What a frame poses and builds, by mover and by ring: the arithmetic (systems/renderer/
// motion_census.h; docs/subsystems/renderer.md, "What a ring's sway costs"; roadmap R413). No
// device: the trees' counts folded over frames, the instances a split would add, the rule that says
// which entries of the visible list the chain builds for, and the rows' sums against the frame's
// own counts. The same census over a real scene is in tail_budget_tests.cpp (the trees the poser
// holds) and field_rest_tests.cpp (the structures the device built).
#include <core/json/json_value.h>
#include <systems/renderer/motion_census.h>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

using namespace engine;
using namespace engine::renderer;

namespace {

f64 number(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  f64 out = -1.0;
  REQUIRE_MESSAGE(value != nullptr, std::string(key));
  REQUIRE(value->get_f64(out));
  return out;
}

// The row of `flora.built` for a mover and a rank, or null.
const JsonValue* row_of(const JsonValue& built, std::string_view mover, u32 rank) {
  const JsonValue* rows = built.find("rows");
  if (rows == nullptr || !rows->is_array()) return nullptr;
  for (const JsonValue& row : rows->as_array()) {
    const JsonValue* name = row.find("mover");
    if (name != nullptr && name->is_string() && name->as_string() == mover &&
        number(row, "rank") == static_cast<f64>(rank)) {
      return &row;
    }
  }
  return nullptr;
}

// A traced picture with the cache: an entry of `mover` whose instance the chain has as `kind`.
ChainEntry traced(Mover mover, u32 kind, u32 rank = 0) {
  ChainEntry e;
  e.kind = kind;
  e.rank = rank;
  e.mover = mover;
  e.chain = true;
  e.deformed = mover != Mover::rigid;
  e.untraced_drawn = true;
  return e;
}

}  // namespace

TEST_CASE("motion census: the trees by ring sum over the frames and keep the most") {
  GpuScene::FloraStats stats;
  CHECK(sway_rings_json(stats).is_null());  // nothing counted, nothing said
  SwayRingFrame first;
  first.add(0, 7);  // the load's own tree
  for (u32 i = 0; i < 3; ++i)
    first.add(1, 5);  // ring 0
  for (u32 i = 0; i < 2; ++i)
    first.add(2, 11);  // ring 1
  first.add(40, 2);    // past the last rank: the last
  fold_sway_rings(first, stats);
  SwayRingFrame second;
  second.add(0, 7);
  second.add(1, 5);
  fold_sway_rings(second, stats);
  CHECK(stats.ring_frames == 2);
  CHECK(stats.ring_trees[0] == 2);
  CHECK(stats.ring_trees[1] == 4);
  CHECK(stats.ring_trees[2] == 2);
  CHECK(stats.ring_trees[5] == 1);
  CHECK(stats.ring_parts[0] == 14);
  CHECK(stats.ring_parts[1] == 20);
  CHECK(stats.ring_parts[2] == 22);
  CHECK(stats.ring_parts[5] == 2);
  CHECK(stats.ring_trees_max[1] == 3);
  CHECK(stats.ring_parts_max[1] == 15);
  CHECK(stats.ring_trees_max[2] == 2);
  CHECK(stats.ring_parts_max[2] == 22);
  const JsonValue out = sway_rings_json(stats);
  const JsonValue* ranks = out.find("ranks");
  REQUIRE(ranks != nullptr);
  REQUIRE(ranks->size() == 6);
  // Ring 0 at the mean: 2 trees of 5 parts. One rigid piece a part is 10 instances where 2 stood,
  // two pieces 20.
  const JsonValue& ring0 = (*ranks)[usize{1}];
  CHECK(number(ring0, "trees_mean") == 2.0);
  CHECK(number(ring0, "parts_mean") == 10.0);
  CHECK(number(ring0, "added_one_mean") == 8.0);
  CHECK(number(ring0, "added_two_mean") == 18.0);
  CHECK(number(ring0, "trees_max") == 3.0);
}

TEST_CASE("motion census: an entry's structure is the frame's, the cache's, the load's or none") {
  // Kinds 0 and 1 are the frame's own, 2 the cache's, 3 a rigid form's.
  CHECK(chain_fate(traced(Mover::tree, 0), false, true) == ChainFate::built);
  CHECK(chain_fate(traced(Mover::rigid, 1), false, false) == ChainFate::built);
  CHECK(chain_fate(traced(Mover::rigid, 2), false, false) == ChainFate::referenced);
  CHECK(chain_fate(traced(Mover::rigid, 3), false, false) == ChainFate::once);
  // A drawn entry the pool refused draws its rest pose, and is built; a caster is left out.
  CHECK(chain_fate(traced(Mover::tree, 0), false, false) == ChainFate::built);
  CHECK(chain_fate(traced(Mover::tree, 0), true, false) == ChainFate::none);
  CHECK(chain_fate(traced(Mover::tree, 0), true, true) == ChainFate::built);
  // An untraced instance: its drawn entries where the rays draw it, its casters only as a near
  // field's in records of their own, and those whoever draws it (R226).
  ChainEntry grass = traced(Mover::field, 4);
  CHECK(chain_fate(grass, false, true) == ChainFate::built);
  CHECK(chain_fate(grass, true, true) == ChainFate::none);
  grass.near_field = true;
  CHECK(chain_fate(grass, true, true) == ChainFate::none);
  grass.caster_instances = true;
  CHECK(chain_fate(grass, true, true) == ChainFate::built);
  grass.untraced_drawn = false;
  CHECK(chain_fate(grass, false, true) == ChainFate::none);
  CHECK(chain_fate(grass, true, true) == ChainFate::built);
  CHECK(chain_fate(grass, true, false) == ChainFate::none);  // the pool refused it
  grass.near_field = false;
  CHECK(chain_fate(grass, true, true) == ChainFate::none);
  grass.near_field = true;
  grass.caster_instances = false;
  CHECK(chain_fate(grass, true, true) == ChainFate::none);
  // A rigid instance of a field kind whose mesh the cache keeps: referenced where the rays draw it,
  // and where the rasterizer does its casters are the frame's own (`instance_cached`).
  ChainEntry litter = traced(Mover::rigid, 6);
  litter.near_field = true;
  litter.caster_instances = true;
  CHECK(chain_fate(litter, false, false) == ChainFate::referenced);
  CHECK(chain_fate(litter, true, false) == ChainFate::referenced);
  litter.untraced_drawn = false;
  CHECK(chain_fate(litter, false, false) == ChainFate::none);
  CHECK(chain_fate(litter, true, false) == ChainFate::built);
  // A field at rest has no block and its rest pose is its pose: a caster of it stays.
  ChainEntry rest = traced(Mover::field_rest, 6);
  rest.rested = true;
  rest.near_field = true;
  rest.caster_instances = true;
  CHECK(chain_fate(rest, false, false) == ChainFate::referenced);
  CHECK(chain_fate(rest, true, false) == ChainFate::referenced);
  rest.untraced_drawn = false;  // and stays the cache's where the rasterizer draws the field
  CHECK(chain_fate(rest, false, false) == ChainFate::none);
  CHECK(chain_fate(rest, true, false) == ChainFate::referenced);
  // No chain, no structures.
  ChainEntry none = traced(Mover::rigid, 1);
  none.chain = false;
  CHECK(chain_fate(none, false, false) == ChainFate::none);
}

TEST_CASE("motion census: the rows add up to the frame's structures, or the frame is not agreed") {
  BuiltCensus census;
  CHECK(census.summary().is_null());
  const ChainEntry tree = traced(Mover::tree, 0, 2);
  const ChainEntry grass = traced(Mover::field, 4, 1);
  const ChainEntry far_grass = [] {
    ChainEntry e = traced(Mover::field_rest, 6, 3);
    e.rested = true;
    return e;
  }();
  const ChainEntry rock = traced(Mover::rigid, 2);
  census.begin_frame();
  census.add(tree, false, true, 100);
  census.add(tree, false, true, 60);
  census.add(tree, true, true, 40);
  for (u32 i = 0; i < 3; ++i)
    census.add(grass, false, true, 10);
  for (u32 i = 0; i < 5; ++i)
    census.add(far_grass, false, false, 10);
  census.add(rock, false, false, 90);
  BuiltCensus::Device device;
  // Six entries built, and one key of the cache's that found no slot, which the frame built itself.
  // The device had room for five of the seven: the frame agrees by what it wanted, not by what it
  // built, since a frame past its capacity drops instances this side cannot name.
  device.wanted = 7;
  device.built = 5;
  device.cache_misses = 3;
  device.cache_built = 2;
  device.blocks = 6;
  device.vertices = 230;
  census.end_frame(device);
  CHECK(census.frames() == 1);
  CHECK(census.frames_agreeing() == 1);
  // A second frame: one tree entry, and a device that says two.
  census.begin_frame();
  census.add(tree, false, true, 100);
  device = BuiltCensus::Device{};
  device.wanted = 2;
  device.built = 2;
  census.end_frame(device);
  CHECK(census.frames() == 2);
  CHECK(census.frames_agreeing() == 1);

  CHECK(census.sum(Mover::tree, 2, BuiltCensus::built_drawn) == 3);
  CHECK(census.most(Mover::tree, 2, BuiltCensus::built_drawn) == 2);
  CHECK(census.sum(Mover::tree, 2, BuiltCensus::built_casters) == 1);
  CHECK(census.sum(Mover::tree, 2, BuiltCensus::vertices) == 300);
  CHECK(census.sum(Mover::tree, 2, BuiltCensus::drawn_only) == 0);
  CHECK(census.sum(Mover::field, 1, BuiltCensus::drawn_only) == 3);
  CHECK(census.sum(Mover::field_rest, 3, BuiltCensus::referenced) == 5);
  CHECK(census.sum(Mover::field_rest, 3, BuiltCensus::blocks) == 0);
  CHECK(census.sum(Mover::field_rest, 3, BuiltCensus::vertices) == 0);
  CHECK(census.sum(Mover::rigid, 0, BuiltCensus::referenced) == 1);
  CHECK(census.sum(Mover::rigid, 0, BuiltCensus::built_drawn) == 0);

  const JsonValue out = census.summary();
  CHECK(number(out, "built_mean") == 3.5);  // 6 and 1
  CHECK(number(out, "built_max") == 6.0);
  CHECK(number(out, "drawn_only_mean") == 1.5);
  CHECK(number(out, "drawn_only_max") == 3.0);
  CHECK(number(out, "blocks_max") == 6.0);
  CHECK(number(out, "vertices_max") == 230.0);
  const JsonValue* rows = out.find("rows");
  REQUIRE(rows != nullptr);
  CHECK(rows->size() == 4);  // only what held an entry
  const JsonValue* trees = row_of(out, "tree", 2);
  REQUIRE(trees != nullptr);
  CHECK(number(*trees, "built_drawn_mean") == 1.5);
  CHECK(number(*trees, "built_drawn_max") == 2.0);
  CHECK(row_of(out, "tree", 1) == nullptr);
  const JsonValue* said = out.find("device");
  REQUIRE(said != nullptr);
  CHECK(number(*said, "wanted_mean") == 4.5);
  CHECK(number(*said, "built_mean") == 3.5);  // 5 and 2: what the device had, not the rows' 6 and 1
  CHECK(number(*said, "cache_overflow_mean") == 0.5);
  CHECK(number(*said, "blocks_mean") == 3.0);
}
