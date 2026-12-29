// Hearing over a region graph: the cases of the stage (docs/subsystems/perception.md,
// "Testing"), each on a world small enough to picture. No driver, no audio.

#include "hearing_test_world.h"

#include <core/hash/hash.h>
#include <domain/perception/perception.h>

#include <doctest/doctest.h>

#include <cmath>
#include <limits>

using namespace engine;
using namespace engine::perception;
using namespace engine::perception::testing;

namespace {

SoundSource sound_at(Vec3 position, i32 loudness_cdb, i32 budget_cm) {
  SoundSource source;
  source.position = position;
  source.loudness_cdb = loudness_cdb;
  source.budget_cm = budget_cm;
  return source;
}

// The centroid-to-centroid length between two regions, as hearing measures it.
i64 centroid_cm(const nav::RegionGraph& graph, u32 a, u32 b) {
  return distance_cm(to_cm(graph.node(a)->centroid), to_cm(graph.node(b)->centroid));
}

// A 2 x 2 world cut in two along x = 64, with a doorway `gap` metres wide at the far end.
Soup two_rooms(f32 gap) {
  Soup soup = open_field(2, 2);
  if (gap < 2.0f * k_tile + 2.0f * k_margin)
    add_wall(soup, 63.5f, -k_margin, 64.5f, 2.0f * k_tile + k_margin - gap);
  return soup;
}

}  // namespace

TEST_CASE("perception: behind a wall a listener hears the way round through the door") {
  // Two rooms side by side, tiles (0,0) and (1,0), and the only door 24 m wide at the far end of
  // the wall between them, in tiles (0,1) and (1,1).
  World world;
  REQUIRE(world.build(two_rooms(k_margin + 24.0f), 2, 2));
  nav::RegionGraph graph;
  world.apply(graph);
  REQUIRE(graph.node_count() == 4u);

  const Vec3 source_at(56.0f, 1.0f, 8.0f);
  const Vec3 behind_wall(72.0f, 1.0f, 8.0f);  // 16 m away in a straight line
  const u32 west = graph.find_region(source_at);
  const u32 east = graph.find_region(behind_wall);
  const u32 north_west = graph.find_region(tile_centre(0, 1));
  const u32 north_east = graph.find_region(tile_centre(1, 1));
  REQUIRE(west != east);

  Hearing hearing;
  Vector<Heard> heard;
  const Listener listeners[1] = {listener_at(graph, 1, behind_wall)};
  const HearingResult result =
      hearing.resolve(graph, sound_at(source_at, 9000, 100'000), listeners, heard);
  REQUIRE(result.heard == 1u);
  CHECK(result.visited == 4u);
  CHECK_FALSE(result.capped);

  // The path is the three legs round through the door, not the 16 m through the wall.
  const i64 round = centroid_cm(graph, west, north_west) +
                    centroid_cm(graph, north_west, north_east) +
                    centroid_cm(graph, north_east, east);
  CHECK(heard[0].path_cm == round);
  CHECK(heard[0].path_cm > 15000);  // about 190 m
  CHECK(heard[0].loudness_cdb == hearing.level_after(9000, round, 0));
  // 16 m in the open would arrive 24 dB down; round the wall it is more than 45.
  CHECK(heard[0].loudness_cdb < 9000 - 4500);

  // The same two rooms with no wall: the one leg between their centroids.
  World open;
  REQUIRE(open.build(open_field(2, 2), 2, 2));
  nav::RegionGraph open_graph;
  open.apply(open_graph);
  Vector<Heard> heard_open;
  const Listener open_listeners[1] = {listener_at(open_graph, 1, behind_wall)};
  REQUIRE(
      hearing.resolve(open_graph, sound_at(source_at, 9000, 100'000), open_listeners, heard_open)
          .heard == 1u);
  CHECK(heard_open[0].path_cm < 7000);
  CHECK(heard_open[0].loudness_cdb > heard[0].loudness_cdb + 900);

  // A budget shorter than the way round: the room behind the wall is silent, and the flood
  // never entered it.
  Vector<Heard> none;
  const HearingResult quiet =
      hearing.resolve(graph, sound_at(source_at, 9000, 10'000), listeners, none);
  CHECK(quiet.heard == 0u);
  CHECK(quiet.unheard == 1u);
  CHECK(quiet.visited == 2u);  // the source's room and the one beside it on its own side
  CHECK_FALSE(quiet.capped);
}

TEST_CASE("perception: in an open field the loss follows the spreading law") {
  World world;
  REQUIRE(world.build(open_field(4, 1), 4, 1));
  nav::RegionGraph graph;
  world.apply(graph);
  REQUIRE(graph.node_count() == 4u);

  HearingConfig config;
  config.absorption_cdb_per_km = 0;  // the law alone
  Hearing hearing(config);

  // Inside the source's own region the straight distance is used, so the law holds to the
  // table's own tolerance: a hundredth of a decibel.
  const Vec3 source_at(8.0f, 1.0f, 32.0f);
  Vector<Listener> listeners;
  const f32 steps[5] = {2.0f, 4.0f, 8.0f, 16.0f, 40.0f};
  for (u32 i = 0; i < 5; ++i)
    listeners.push_back(listener_at(graph, i, Vec3(8.0f + steps[i], 1.0f, 32.0f)));
  Vector<Heard> heard;
  const HearingResult nearby =
      hearing.resolve(graph, sound_at(source_at, 8000, 1'000'000),
                      std::span<const Listener>(listeners.data(), listeners.size()), heard);
  REQUIRE(nearby.heard == 5u);
  for (u32 i = 0; i < 5; ++i) {
    const f64 law = 8000.0 - 2000.0 * std::log10(static_cast<f64>(steps[i]));
    CHECK(heard[i].listener == i);
    CHECK(heard[i].path_cm == static_cast<i32>(steps[i] * 100.0f));
    CHECK(std::abs(static_cast<f64>(heard[i].loudness_cdb) - law) <= 1.0);
  }
  // 6 dB a doubling: 2, 4, 8 and 16 m.
  for (u32 i = 0; i < 3; ++i)
    CHECK(heard[i].loudness_cdb - heard[i + 1].loudness_cdb == doctest::Approx(602).epsilon(0.002));

  // Beyond it the path is centroid to centroid. A source and a listener that stand at their
  // regions' centroids are the case the rule is exact for: across three tile borders the loss is
  // the law's at their straight distance within a tenth of a decibel (the centroids of an open
  // row are in line to a few centimetres).
  const u32 first = graph.find_region(tile_centre(0, 0));
  const u32 last = graph.find_region(tile_centre(3, 0));
  const Vec3 from = graph.node(first)->centroid;
  const Vec3 to = graph.node(last)->centroid;
  Vector<Heard> distant;
  const Listener far_listener[1] = {listener_at(graph, 9, to)};
  REQUIRE(hearing.resolve(graph, sound_at(from, 8000, 1'000'000), far_listener, distant).heard ==
          1u);
  const f64 straight_m = static_cast<f64>(distance_cm(to_cm(from), to_cm(to))) / 100.0;
  const f64 far_law = 8000.0 - 2000.0 * std::log10(straight_m);
  CHECK(straight_m > 190.0);
  CHECK(std::abs(static_cast<f64>(distant[0].loudness_cdb) - far_law) <= 10.0);
  MESSAGE("open field, centroid to centroid over ", straight_m,
          " m: ", static_cast<f64>(distant[0].loudness_cdb) - far_law,
          " hundredths of a dB off the law");
}

TEST_CASE("perception: centroid to centroid misreads a large region by a stated bound") {
  // The error the rule makes: a source and a listener 8 m apart across a tile border, each 28 m
  // from its region's centroid. The path heard is the 64 m between the centroids.
  World world;
  REQUIRE(world.build(open_field(2, 1), 2, 1));
  nav::RegionGraph graph;
  world.apply(graph);

  const Vec3 source_at(60.0f, 1.0f, 32.0f);
  const Vec3 listener_pos(68.0f, 1.0f, 32.0f);
  const u32 a = graph.find_region(source_at);
  const u32 b = graph.find_region(listener_pos);
  REQUIRE(a != b);

  HearingConfig config;
  config.absorption_cdb_per_km = 0;
  Hearing hearing(config);
  Vector<Heard> heard;
  const Listener listeners[1] = {listener_at(graph, 1, listener_pos)};
  REQUIRE(hearing.resolve(graph, sound_at(source_at, 8000, 100'000), listeners, heard).heard == 1u);

  const i64 straight = distance_cm(to_cm(source_at), to_cm(listener_pos));
  const i64 standoff_source = distance_cm(to_cm(source_at), to_cm(graph.node(a)->centroid));
  const i64 standoff_listener = distance_cm(to_cm(listener_pos), to_cm(graph.node(b)->centroid));
  CHECK(straight == 800);
  CHECK(heard[0].path_cm == centroid_cm(graph, a, b));
  // The bound the page states, for neighbouring regions: the path is within the two stand-offs
  // of the straight distance, either way (the triangle inequality; a centimetre for each of the
  // three roundings).
  CHECK(heard[0].path_cm <= straight + standoff_source + standoff_listener + 3);
  CHECK(heard[0].path_cm >= straight - standoff_source - standoff_listener - 3);
  // Measured: about 64 m heard for 8 m, so the listener hears it some 18 dB too quiet.
  const i32 error_cdb = hearing.spreading_cdb(heard[0].path_cm) - hearing.spreading_cdb(straight);
  CHECK(error_cdb > 1700);
  CHECK(error_cdb < 1900);
  MESSAGE("8 m across a border, heard along ", heard[0].path_cm, " cm: ", error_cdb,
          " hundredths of a dB too quiet");
}

TEST_CASE("perception: the flood never passes its cap, and says when it stopped there") {
  World world;
  REQUIRE(world.build(open_field(4, 4), 4, 4));
  nav::RegionGraph graph;
  world.apply(graph);
  REQUIRE(graph.node_count() == 16u);

  Vector<Listener> listeners;
  for (i32 x = 0; x < 4; ++x) {
    for (i32 y = 0; y < 4; ++y)
      listeners.push_back(
          listener_at(graph, static_cast<u64>(x * 4 + y), tile_centre(x, y), -100000));
  }
  const std::span<const Listener> everyone(listeners.data(), listeners.size());
  const SoundSource source = sound_at(tile_centre(0, 0), 12000, 10'000'000);

  for (u32 cap = 1; cap <= 20; ++cap) {
    HearingConfig config;
    config.max_visits = cap;
    Hearing hearing(config);
    Vector<Heard> heard;
    const HearingResult result = hearing.resolve(graph, source, everyone, heard);
    CHECK(result.visited <= cap);
    CHECK(result.visited == (cap < 16u ? cap : 16u));
    CHECK(result.capped == (cap < 16u));
    // One listener a region, each loud enough to hear anything that arrives: who heard is the
    // regions settled, and the rest are counted, not dropped.
    CHECK(result.heard == result.visited);
    CHECK(result.heard + result.unheard == 16u);
    CHECK(heard.size() == result.heard);
  }

  // The budget bounds it too, with no cap in sight: 100 m from a corner reaches the corner's
  // tile and the two beside it (64 m each), and not the diagonal's (128 m by the graph).
  Hearing hearing;
  Vector<Heard> heard;
  const HearingResult nearby =
      hearing.resolve(graph, sound_at(tile_centre(0, 0), 12000, 10'000), everyone, heard);
  CHECK(nearby.visited == 3u);
  CHECK_FALSE(nearby.capped);
  CHECK(nearby.heard == 3u);
}

TEST_CASE("perception: a door's link carries the sound, and removed, the far room is silent") {
  // One tile cut in two by a wall from edge to edge: two regions of the same tile, joined by
  // nothing until a door's off-mesh link is added.
  Soup soup = open_field(1, 1);
  add_wall(soup, 31.5f, -k_margin, 32.5f, k_tile + k_margin);
  World world;
  REQUIRE(world.build(soup, 1, 1));
  nav::RegionGraph graph;
  world.apply(graph);
  REQUIRE(graph.node_count() == 2u);

  const Vec3 source_at(16.0f, 1.0f, 32.0f);
  const Vec3 far_room(48.0f, 1.0f, 32.0f);
  const u32 a = graph.find_region(source_at);
  const u32 b = graph.find_region(far_room);
  REQUIRE(a != b);
  Hearing hearing;
  const SoundSource source = sound_at(source_at, 9000, 100'000);

  Vector<Heard> heard;
  const Listener before_door[1] = {listener_at(graph, 1, far_room)};
  HearingResult result = hearing.resolve(graph, source, before_door, heard);
  CHECK(result.heard == 0u);
  CHECK(result.unheard == 1u);
  CHECK(result.visited == 1u);

  REQUIRE(graph.add_link(77, Vec3(30.0f, 0.0f, 32.0f), Vec3(34.0f, 0.0f, 32.0f)));
  const Listener with_door[1] = {listener_at(graph, 1, far_room)};
  result = hearing.resolve(graph, source, with_door, heard);
  REQUIRE(result.heard == 1u);
  CHECK(result.visited == 2u);
  // Through the door: the centroids' distance, and the door's loss on top of the path's.
  const i64 path = centroid_cm(graph, a, b);
  CHECK(heard[0].path_cm == path);
  CHECK(heard[0].loudness_cdb == hearing.level_after(9000, path, 1));
  CHECK(heard[0].loudness_cdb == hearing.level_after(9000, path, 0) - 1000);

  // The door closes: the very next event does not reach the far room.
  REQUIRE(graph.remove_link(77));
  heard.clear();
  const Listener after_door[1] = {listener_at(graph, 1, far_room)};
  result = hearing.resolve(graph, source, after_door, heard);
  CHECK(result.heard == 0u);
  CHECK(result.unheard == 1u);
  CHECK(result.visited == 1u);
  CHECK(heard.empty());
}

TEST_CASE("perception: a source on no region is refused, a listener on none is unheard") {
  World world;
  REQUIRE(world.build(open_field(1, 1), 1, 1));
  nav::RegionGraph graph;
  world.apply(graph);
  Hearing hearing;
  Vector<Heard> heard;

  Listener placed = listener_at(graph, 1, Vec3(40.0f, 1.0f, 32.0f));
  Listener nowhere = listener_at(graph, 2, Vec3(500.0f, 1.0f, 500.0f));
  REQUIRE(nowhere.region == nav::k_invalid_region);
  Listener stale = placed;
  stale.id = 3;
  stale.region = 12345;  // an index the graph does not hold
  Listener not_finite = placed;
  not_finite.id = 4;
  not_finite.position.x = std::nanf("");
  Listener far_tier = placed;
  far_tier.id = 5;
  far_tier.tier = 3;
  const Listener listeners[5] = {placed, nowhere, stale, not_finite, far_tier};

  // The rule for a source: no region under it, or a position that is not a number, and the
  // event is refused. Nobody hears it and nothing is walked.
  HearingResult result =
      hearing.resolve(graph, sound_at(Vec3(500.0f, 1.0f, 500.0f), 9000, 100'000), listeners, heard);
  CHECK(result.refusal == Refusal::SourceOnNoRegion);
  CHECK(result.visited == 0u);
  CHECK(result.heard == 0u);
  CHECK(heard.empty());
  result = hearing.resolve(
      graph, sound_at(Vec3(32.0f, std::numeric_limits<f32>::infinity(), 32.0f), 9000, 100'000),
      listeners, heard);
  CHECK(result.refusal == Refusal::SourceNotFinite);
  CHECK(heard.empty());
  // An empty graph has no region for anyone.
  nav::RegionGraph empty;
  result =
      hearing.resolve(empty, sound_at(Vec3(32.0f, 1.0f, 32.0f), 9000, 100'000), listeners, heard);
  CHECK(result.refusal == Refusal::SourceOnNoRegion);

  // The rule for a listener: on no region it is unheard, and counted as that. Each of the five
  // is counted exactly once.
  result =
      hearing.resolve(graph, sound_at(Vec3(32.0f, 1.0f, 32.0f), 9000, 100'000), listeners, heard);
  CHECK(result.refusal == Refusal::None);
  CHECK(result.heard == 1u);
  CHECK(result.on_no_region == 3u);
  CHECK(result.not_asked == 1u);
  CHECK(result.unheard == 0u);
  REQUIRE(heard.size() == 1u);
  CHECK(heard[0].listener == 1u);
  CHECK(heard[0].path_cm == 800);

  // A budget under zero reaches nobody, the source's own region included, and walks nothing.
  heard.clear();
  result = hearing.resolve(graph, sound_at(Vec3(32.0f, 1.0f, 32.0f), 9000, -1), listeners, heard);
  CHECK(result.refusal == Refusal::None);
  CHECK(result.visited == 0u);
  CHECK(result.heard == 0u);
  CHECK(result.unheard == 1u);
  CHECK(result.on_no_region == 3u);
  CHECK(heard.empty());
}

TEST_CASE("perception: no listener to ask is no work, and results come back in id order") {
  World world;
  REQUIRE(world.build(open_field(2, 1), 2, 1));
  nav::RegionGraph graph;
  world.apply(graph);
  Hearing hearing;
  Vector<Heard> heard;
  const SoundSource source = sound_at(Vec3(32.0f, 1.0f, 32.0f), 9000, 100'000);

  HearingResult result = hearing.resolve(graph, source, std::span<const Listener>{}, heard);
  CHECK(result.visited == 0u);
  const Listener far_tier[2] = {listener_at(graph, 1, tile_centre(1, 0), 0, 2),
                                listener_at(graph, 2, tile_centre(0, 0), 0, 3)};
  result = hearing.resolve(graph, source, far_tier, heard);
  CHECK(result.visited == 0u);  // only the farthest tiers: nobody is asked, nothing is walked
  CHECK(result.not_asked == 2u);
  CHECK(heard.empty());

  // Ids out of order in, in order out; a threshold decides, and equal is heard. What was already
  // in the vector stays in front.
  heard.push_back(Heard{999, 1, 1});
  const i32 at_ten = hearing.level_after(9000, 1000, 0);
  const Listener mixed[4] = {
      listener_at(graph, 40, Vec3(42.0f, 1.0f, 32.0f), at_ten),      // 10 m, exactly its threshold
      listener_at(graph, 7, tile_centre(1, 0)),                      // the next region
      listener_at(graph, 23, Vec3(42.0f, 1.0f, 32.0f), at_ten + 1),  // a hundredth short
      listener_at(graph, 15, Vec3(33.0f, 1.0f, 32.0f)),
  };
  result = hearing.resolve(graph, source, mixed, heard);
  CHECK(result.heard == 3u);
  CHECK(result.unheard == 1u);
  REQUIRE(heard.size() == 4u);
  CHECK(heard[0].listener == 999u);
  CHECK(heard[1].listener == 7u);
  CHECK(heard[2].listener == 15u);
  CHECK(heard[3].listener == 40u);
  CHECK(heard[3].loudness_cdb == at_ten);
  CHECK(heard[2].loudness_cdb == 9000);  // a metre away: the source's own level
}

namespace {

// A 4 x 4 world with walls that leave some tiles in two pieces, so the graph has regions that
// share a tile, dead ends and more than one way round.
Soup walled_field() {
  Soup soup = open_field(4, 4);
  add_wall(soup, 95.5f, 20.0f, 96.5f, 150.0f);     // through tiles (1,0), (1,1), (1,2)
  add_wall(soup, 130.0f, 159.5f, 262.0f, 160.5f);  // through tiles (2,2), (3,2), past the edge
  add_wall(soup, 20.0f, 200.0f, 21.0f, 262.0f);    // a short one in tile (0,3)
  return soup;
}

struct Outcome {
  Vector<Heard> heard;
  HearingResult result;
  u64 hash = 0;
};

// Every listener of the fixed set, placed in `graph`, against one event.
Outcome hear_all(const nav::RegionGraph& graph, u32 max_visits, Vec3 source_at, i32 budget_cm) {
  Vector<Listener> listeners;
  u64 id = 0;
  for (i32 x = 0; x < 4; ++x) {
    for (i32 y = 0; y < 4; ++y) {
      const Vec3 centre = tile_centre(x, y);
      listeners.push_back(listener_at(graph, id++, centre, 2000));
      listeners.push_back(listener_at(graph, id++, centre + Vec3(-20.0f, 0.0f, 9.0f), 2500));
      listeners.push_back(listener_at(graph, id++, centre + Vec3(17.0f, 0.0f, -23.0f), 3000));
    }
  }
  HearingConfig config;
  config.max_visits = max_visits;
  Hearing hearing(config);
  Outcome outcome;
  const SoundSource source = sound_at(source_at, 11000, budget_cm);
  outcome.result = hearing.resolve(
      graph, source, std::span<const Listener>(listeners.data(), listeners.size()), outcome.heard);
  outcome.hash = hash_heard(0x5EED, source, outcome.result,
                            std::span<const Heard>(outcome.heard.data(), outcome.heard.size()));
  return outcome;
}

}  // namespace

TEST_CASE("perception: the order tiles streamed in changes nothing that is heard") {
  World world;
  REQUIRE(world.build(walled_field(), 4, 4));

  // Three graphs of the same sixteen tiles: in row order, backwards, and shuffled with a few
  // tiles removed and handed over again, which reuses freed node slots.
  nav::RegionGraph forward;
  world.apply(forward);
  nav::RegionGraph backward;
  for (u32 i = world.tiles.size(); i-- > 0;) {
    if (world.tiles[i].walkable()) backward.set_tile(world.tiles[i]);
  }
  nav::RegionGraph shuffled;
  Lcg lcg{2026};
  Vector<u32> order;
  for (u32 i = 0; i < world.tiles.size(); ++i)
    order.push_back(i);
  for (u32 i = order.size(); i-- > 1;) {
    const u32 j = lcg.next() % (i + 1);
    const u32 t = order[i];
    order[i] = order[j];
    order[j] = t;
  }
  for (const u32 i : order) {
    if (world.tiles[i].walkable()) shuffled.set_tile(world.tiles[i]);
  }
  for (u32 n = 0; n < 5; ++n) {
    const u32 i = order[n * 3];
    shuffled.remove_tile(world.tiles[i].coord());
  }
  for (u32 n = 5; n-- > 0;) {
    const u32 i = order[n * 3];
    if (world.tiles[i].walkable()) shuffled.set_tile(world.tiles[i]);
  }
  REQUIRE(forward.node_count() > 16u);  // the walls split tiles
  REQUIRE(backward.node_count() == forward.node_count());
  REQUIRE(shuffled.node_count() == forward.node_count());
  REQUIRE(backward.edge_count() == forward.edge_count());
  REQUIRE(shuffled.edge_count() == forward.edge_count());

  // Why the tie rule names a region by its tile and component: its index in the graph is the
  // order it arrived in.
  const Vec3 probe = tile_centre(0, 0);
  CHECK(forward.find_region(probe) != backward.find_region(probe));

  // Uncapped, and at caps that cut the flood short among regions at equal distances (an open
  // grid's centroids are 64 m apart both ways, so ties are the rule there, not the exception).
  const Vec3 sources[3] = {tile_centre(0, 0), Vec3(120.0f, 1.0f, 140.0f), tile_centre(3, 3)};
  const u32 caps[5] = {1024, 3, 5, 8, 13};
  for (const Vec3 source_at : sources) {
    for (const u32 cap : caps) {
      const Outcome a = hear_all(forward, cap, source_at, 100'000);
      const Outcome b = hear_all(backward, cap, source_at, 100'000);
      const Outcome c = hear_all(shuffled, cap, source_at, 100'000);
      CAPTURE(cap);
      CHECK(a.result.visited == b.result.visited);
      CHECK(a.result.visited == c.result.visited);
      CHECK(a.result.capped == b.result.capped);
      CHECK(a.result.capped == c.result.capped);
      CHECK(a.result.capped == (cap < forward.node_count()));
      CHECK(a.heard.size() > 0u);
      CHECK(a.heard == b.heard);
      CHECK(a.heard == c.heard);
      CHECK(a.hash == b.hash);
      CHECK(a.hash == c.hash);
    }
  }
}

TEST_CASE("perception: a seeded world's events hash to a pinned value on every toolchain") {
  // Sixty-four events at seeded places and levels over the walled field, every listener asked,
  // at a cap that some floods reach. The pin is the heard sets and loudnesses of all of them:
  // GCC, Clang and MSVC (2026-12-28) reproduce it, since every number in it is an integer from
  // centimetres and the deterministic table.
  World world;
  REQUIRE(world.build(walled_field(), 4, 4));
  nav::RegionGraph graph;
  world.apply(graph);

  Lcg lcg{55};
  u64 hash = 0x5EED;
  u32 heard_total = 0;
  u32 capped = 0;
  for (u32 event = 0; event < 64; ++event) {
    // One draw a statement: the order two arguments are evaluated in is the compiler's, and GCC
    // and Clang choose differently.
    const f32 x = lcg.metres(2.0f, 254.0f);
    const f32 z = lcg.metres(2.0f, 254.0f);
    const Vec3 at(x, 1.0f, z);
    const i32 budget = static_cast<i32>(4000 + lcg.next() % 40000);
    const u32 cap = 4 + lcg.next() % 24;
    const Outcome outcome = hear_all(graph, cap, at, budget);
    hash = hash_combine(hash, outcome.hash);
    heard_total += outcome.result.heard;
    capped += outcome.result.capped ? 1u : 0u;
  }
  CHECK(heard_total > 200u);
  CHECK(capped > 0u);
  CHECK(capped < 64u);
  MESSAGE("heard ", heard_total, " over 64 events, ", capped, " capped, hash ", hash);
  CHECK(hash == 15814784865016332904ull);
}
