// The coarse tier: that it agrees with the detailed mesh about reachability, that its estimate
// is within a bounded factor of a real path, and that it stays in sync when tiles change.

#include "nav_test_support.h"

#include <domain/nav/region_graph.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::nav;
using namespace engine::nav::testing;

namespace {

// A 2 x 2 tile world, 128 m square, optionally cut in half by a wall along x = 64 with a gap of
// `gap` metres at the far end (z from 128 - gap to 128).
Soup world_with_divider(f32 gap) {
  Soup soup;
  add_floor(soup, 0.0f, 0.0f, 128.0f, 128.0f, 0.0f, 32);
  if (gap < 128.0f) add_box(soup, Vec3(63.5f, 0.0f, 0.0f), Vec3(64.5f, 3.0f, 128.0f - gap));
  return soup;
}

struct World {
  NavBuildParams params = test_params();
  NavMesh mesh;
  RegionGraph graph;

  Status init() {
    NavMeshOptions options = test_mesh_options(params);
    options.max_tiles = 64;
    return mesh.init(options);
  }

  Status build_all(const Soup& soup) {
    for (i32 x = 0; x < 2; ++x) {
      for (i32 y = 0; y < 2; ++y) {
        const Status status = build_one(soup, TileCoord{x, y});
        if (status != Status::Ok) return status;
      }
    }
    return Status::Ok;
  }

  Status build_one(const Soup& soup, TileCoord coord) {
    NavTileData tile;
    const Status status = build_tile(params, coord, soup.view(), tile, nullptr);
    if (status != Status::Ok) return status;
    if (!tile.walkable()) {
      mesh.remove_tile(coord);
      graph.remove_tile(coord);
      return Status::Ok;
    }
    const Status added = mesh.add_tile(tile);
    if (added != Status::Ok) return added;
    graph.set_tile(tile);
    return Status::Ok;
  }

  f32 detailed(Vec3 from, Vec3 to) {
    Vec3 corridor[128];
    PathResult result;
    const Status status =
        mesh.find_path(from, to, walk_filter(), std::span<Vec3>(corridor), result);
    if (status != Status::Ok) return -1.0f;
    return result.length;
  }
};

}  // namespace

TEST_CASE("nav: the region graph has one node per tile of open floor, joined at the borders") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(128.0f)) == Status::Ok);

  // Open floor: one region a tile, and every tile joined to the two it shares a border with.
  CHECK(world.graph.stats().tile_count == 4);
  CHECK(world.graph.node_count() == 4);
  CHECK(world.graph.edge_count() == 8);  // four pairs, counted once per direction

  const u32 corner = world.graph.find_region(Vec3(8.0f, 0.0f, 8.0f));
  REQUIRE(corner != k_invalid_region);
  const RegionNode* node = world.graph.node(corner);
  REQUIRE(node != nullptr);
  CHECK(node->coord == TileCoord{0, 0});
  CHECK(node->area > 3000.0f);
  CHECK(world.graph.neighbour_count(corner) == 2);

  // A point with no tile under it is in no region, which is how a caller tells "not loaded" from
  // "not reachable".
  CHECK(world.graph.find_region(Vec3(500.0f, 0.0f, 500.0f)) == k_invalid_region);
}

TEST_CASE("nav: the coarse estimate tracks the detailed path within a bounded factor") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  // A divider with a 24 m gap at the far end: the only way across is round the end.
  REQUIRE(world.build_all(world_with_divider(24.0f)) == Status::Ok);

  struct Case {
    Vec3 from;
    Vec3 to;
  };
  const Case cases[4] = {
      {Vec3(8.0f, 0.5f, 8.0f), Vec3(120.0f, 0.5f, 8.0f)},      // across the divider, worst case
      {Vec3(8.0f, 0.5f, 8.0f), Vec3(8.0f, 0.5f, 120.0f)},      // straight up one side
      {Vec3(8.0f, 0.5f, 100.0f), Vec3(120.0f, 0.5f, 100.0f)},  // across, near the gap
      {Vec3(20.0f, 0.5f, 20.0f), Vec3(40.0f, 0.5f, 40.0f)},    // inside one region
  };

  for (const Case& c : cases) {
    const f32 detailed = world.detailed(c.from, c.to);
    REQUIRE(detailed > 0.0f);
    f32 estimate = 0.0f;
    REQUIRE(world.graph.estimate_distance(c.from, c.to, estimate));
    // The bound the docs page quotes. Measured on this scene the ratio is 1.00 to 1.09: the
    // estimate is portal-to-portal, so it can never cut through a wall (it is not much shorter
    // than the truth) and never detours via a centroid (it is not much longer). The asserted
    // band is wider than the measurement because the ratio is a property of the scene's region
    // shapes, and a long thin region would push it out without anything being wrong.
    CHECK(estimate >= detailed * 0.9f);
    CHECK(estimate <= detailed * 1.3f);
  }
}

TEST_CASE("nav: the coarse tier never claims a route the detailed mesh does not have") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(0.0f)) == Status::Ok);

  const Vec3 west(8.0f, 0.5f, 64.0f);
  const Vec3 east(120.0f, 0.5f, 64.0f);
  CHECK_FALSE(world.graph.connected(west, east));

  Vec3 corridor[128];
  PathResult result;
  CHECK(world.mesh.find_path(west, east, walk_filter(), std::span<Vec3>(corridor), result) ==
        Status::Partial);

  // The same points on the same side are connected in both tiers.
  CHECK(world.graph.connected(west, Vec3(8.0f, 0.5f, 120.0f)));
}

TEST_CASE("nav: an off-mesh link joins two regions in the coarse tier too") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(0.0f)) == Status::Ok);

  const Vec3 west(8.0f, 0.5f, 64.0f);
  const Vec3 east(120.0f, 0.5f, 64.0f);
  REQUIRE_FALSE(world.graph.connected(west, east));

  OffMeshLink link;
  link.start = Vec3(63.0f, 0.0f, 64.0f);
  link.end = Vec3(65.0f, 0.0f, 64.0f);
  link.radius = 1.0f;
  OffMeshLinkId id;
  REQUIRE(world.mesh.add_off_mesh_link(link, id) == Status::Ok);
  CHECK(world.graph.add_link(id.handle.to_u64(), link.start, link.end));

  CHECK(world.graph.connected(west, east));
  f32 estimate = 0.0f;
  REQUIRE(world.graph.estimate_distance(west, east, estimate));
  CHECK(estimate > 100.0f);
  CHECK(estimate < 180.0f);

  CHECK(world.graph.remove_link(id.handle.to_u64()));
  CHECK_FALSE(world.graph.connected(west, east));
}

TEST_CASE("nav: rebuilding a tile keeps the coarse tier in step with the detailed one") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(24.0f)) == Status::Ok);

  const u32 nodes_before = world.graph.node_count();
  const u64 revision_before = world.graph.stats().revision;

  // The divider is destroyed. Both halves of the world become one region per tile again.
  const Soup open = world_with_divider(128.0f);
  for (i32 x = 0; x < 2; ++x) {
    for (i32 y = 0; y < 2; ++y)
      REQUIRE(world.build_one(open, TileCoord{x, y}) == Status::Ok);
  }
  CHECK(world.graph.stats().revision > revision_before);
  CHECK(world.graph.node_count() == 4);
  CHECK(world.graph.node_count() <= nodes_before);

  f32 estimate = 0.0f;
  REQUIRE(
      world.graph.estimate_distance(Vec3(8.0f, 0.5f, 8.0f), Vec3(120.0f, 0.5f, 8.0f), estimate));
  CHECK(estimate < 160.0f);  // straight across now, not round the end

  // Removing a tile takes its nodes with it and leaves nothing dangling.
  world.mesh.remove_tile(TileCoord{1, 1});
  world.graph.remove_tile(TileCoord{1, 1});
  CHECK(world.graph.node_count() == 3);
  CHECK(world.graph.edge_count() == 4);
  CHECK(world.graph.find_region(Vec3(120.0f, 0.5f, 120.0f)) == k_invalid_region);

  world.graph.clear();
  CHECK(world.graph.node_count() == 0);
  CHECK(world.graph.edge_count() == 0);
}

TEST_CASE("nav: the coarse tier can be fed from the bytes the mesh already holds") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(128.0f)) == Status::Ok);

  RegionGraph rebuilt;
  for (i32 x = 0; x < 2; ++x) {
    for (i32 y = 0; y < 2; ++y)
      CHECK(rebuilt.set_tile_bytes(world.mesh.tile_bytes(TileCoord{x, y})));
  }
  CHECK(rebuilt.node_count() == world.graph.node_count());
  CHECK(rebuilt.edge_count() == world.graph.edge_count());
}

namespace {

// The estimate, or -1 where the graph says there is no way.
f32 estimate_or_none(const RegionGraph& graph, Vec3 from, Vec3 to) {
  f32 estimate = 0.0f;
  return graph.estimate_distance(from, to, estimate) ? estimate : -1.0f;
}

void hand_over(RegionGraph& graph, const NavMesh& mesh, TileCoord coord) {
  REQUIRE(graph.set_tile_bytes(mesh.tile_bytes(coord)));
}

// A door through the divider at x = 64, `z` metres along it.
bool add_door(RegionGraph& graph, u64 id, f32 z) {
  return graph.add_link(id, Vec3(62.0f, 0.0f, z), Vec3(66.0f, 0.0f, z));
}

// What the graph answers between every two of a fixed set of points, two or more in each tile.
// Node indices are handed out in the order tiles arrive, so two graphs are compared by their
// answers and not by their arrays. The points are irregular on purpose: no two routes between
// them are the same length, so no answer rests on how a tie is broken.
Vector<f32> all_answers(const RegionGraph& graph) {
  const Vec3 points[8] = {Vec3(9.0f, 0.5f, 7.0f),    Vec3(23.0f, 0.5f, 51.0f),
                          Vec3(13.0f, 0.5f, 77.0f),  Vec3(41.0f, 0.5f, 119.0f),
                          Vec3(119.0f, 0.5f, 11.0f), Vec3(83.0f, 0.5f, 39.0f),
                          Vec3(101.0f, 0.5f, 73.0f), Vec3(71.0f, 0.5f, 109.0f)};
  Vector<f32> answers;
  for (const Vec3& from : points) {
    for (const Vec3& to : points)
      answers.push_back(estimate_or_none(graph, from, to));
  }
  return answers;
}

}  // namespace

TEST_CASE("nav: closing one of two doors between two rooms leaves the other open") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  // Two rooms, a tile each, with a wall the whole way between them.
  const Soup rooms = world_with_divider(0.0f);
  REQUIRE(world.build_one(rooms, TileCoord{0, 0}) == Status::Ok);
  REQUIRE(world.build_one(rooms, TileCoord{1, 0}) == Status::Ok);
  RegionGraph& graph = world.graph;

  const Vec3 west(8.0f, 0.5f, 32.0f);
  const Vec3 east(120.0f, 0.5f, 32.0f);
  REQUIRE(graph.node_count() == 2);
  REQUIRE_FALSE(graph.connected(west, east));

  // The doors stand 4 m either side of the straight line, so the way through either is the same
  // length to the bit.
  const u64 doors[2] = {1, 2};
  for (const u64 closed_first : doors) {
    CAPTURE(closed_first);
    REQUIRE(add_door(graph, 1, 28.0f));
    REQUIRE(add_door(graph, 2, 36.0f));
    CHECK(graph.edge_count() == 2);  // one pair, however many doors it has
    const f32 both_open = estimate_or_none(graph, west, east);
    REQUIRE(both_open > 0.0f);

    CHECK(graph.remove_link(closed_first));
    CHECK(graph.connected(west, east));
    CHECK(graph.edge_count() == 2);
    CHECK(estimate_or_none(graph, west, east) == both_open);

    CHECK(graph.remove_link(3 - closed_first));
    CHECK_FALSE(graph.connected(west, east));
    CHECK(graph.edge_count() == 0);
    CHECK(graph.link_count() == 0);
  }
}

TEST_CASE("nav: the estimate goes through the door that is still open") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  const Soup rooms = world_with_divider(0.0f);
  REQUIRE(world.build_one(rooms, TileCoord{0, 0}) == Status::Ok);
  REQUIRE(world.build_one(rooms, TileCoord{1, 0}) == Status::Ok);

  const Vec3 west(8.0f, 0.5f, 32.0f);
  const Vec3 east(120.0f, 0.5f, 32.0f);
  constexpr f32 k_near_z = 32.0f;
  constexpr f32 k_far_z = 60.0f;

  // What each door gives in a graph that never had the other.
  RegionGraph near_only;
  RegionGraph far_only;
  const TileCoord tiles[2] = {TileCoord{0, 0}, TileCoord{1, 0}};
  for (const TileCoord coord : tiles) {
    hand_over(near_only, world.mesh, coord);
    hand_over(far_only, world.mesh, coord);
  }
  REQUIRE(add_door(near_only, 1, k_near_z));
  REQUIRE(add_door(far_only, 2, k_far_z));
  const f32 through_near = estimate_or_none(near_only, west, east);
  const f32 through_far = estimate_or_none(far_only, west, east);
  REQUIRE(through_near > 0.0f);
  REQUIRE(through_far > through_near + 10.0f);

  // Closing the near door has to move the crossing as well as keep the pair joined: an edge that
  // only counted its doors would still measure through the closed one.
  RegionGraph& graph = world.graph;
  REQUIRE(add_door(graph, 1, k_near_z));
  REQUIRE(add_door(graph, 2, k_far_z));
  CHECK(estimate_or_none(graph, west, east) == through_near);
  CHECK(graph.remove_link(1));
  CHECK(estimate_or_none(graph, west, east) == through_far);

  // A tile handed over again finds the same door, and the near one opened again is the crossing.
  hand_over(graph, world.mesh, TileCoord{1, 0});
  CHECK(estimate_or_none(graph, west, east) == through_far);
  REQUIRE(add_door(graph, 1, k_near_z));
  CHECK(estimate_or_none(graph, west, east) == through_near);
  CHECK(graph.remove_link(2));
  CHECK(estimate_or_none(graph, west, east) == through_near);
}

TEST_CASE("nav: removing a link between neighbouring tiles leaves their shared border joined") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  // Two tiles of open floor and no others, so there is no way round through a third.
  const Soup open = world_with_divider(128.0f);
  REQUIRE(world.build_one(open, TileCoord{0, 0}) == Status::Ok);
  REQUIRE(world.build_one(open, TileCoord{1, 0}) == Status::Ok);
  RegionGraph& graph = world.graph;

  const Vec3 west(8.0f, 0.5f, 8.0f);
  const Vec3 east(120.0f, 0.5f, 8.0f);
  const f32 over_border = estimate_or_none(graph, west, east);
  REQUIRE(over_border > 0.0f);
  REQUIRE(graph.edge_count() == 2);

  // The link is shorter than the border's crossing and is still not the crossing: the border's
  // comes first.
  const Vec3 from(60.0f, 0.0f, 8.0f);
  const Vec3 to(68.0f, 0.0f, 8.0f);
  REQUIRE(graph.add_link(7, from, to));
  CHECK(graph.edge_count() == 2);
  CHECK(estimate_or_none(graph, west, east) == over_border);

  CHECK(graph.remove_link(7));
  CHECK(graph.connected(west, east));
  CHECK(graph.edge_count() == 2);
  CHECK(estimate_or_none(graph, west, east) == over_border);

  // The same when a tile was handed over while the link stood.
  REQUIRE(graph.add_link(7, from, to));
  hand_over(graph, world.mesh, TileCoord{0, 0});
  CHECK(estimate_or_none(graph, west, east) == over_border);
  CHECK(graph.remove_link(7));
  CHECK(graph.connected(west, east));
  CHECK(estimate_or_none(graph, west, east) == over_border);

  // With the tile gone the last cause is gone.
  graph.remove_tile(TileCoord{1, 0});
  CHECK(graph.edge_count() == 0);
}

TEST_CASE("nav: a border met in two stretches keeps its crossing when a link comes and goes") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  // Open floor with a box over the middle of the border, so the two tiles' regions, each one
  // piece round the box, meet once on either side of it.
  Soup soup = world_with_divider(128.0f);
  add_box(soup, Vec3(63.5f, 0.0f, 20.0f), Vec3(64.5f, 3.0f, 44.0f));
  REQUIRE(world.build_one(soup, TileCoord{0, 0}) == Status::Ok);
  REQUIRE(world.build_one(soup, TileCoord{1, 0}) == Status::Ok);
  RegionGraph& graph = world.graph;
  REQUIRE(graph.node_count() == 2);
  REQUIRE(graph.edge_count() == 2);  // one pair, though it meets twice

  for (const i32 x : {0, 1}) {
    NavTileData tile;
    REQUIRE(tile.from_bytes(world.mesh.tile_bytes(TileCoord{x, 0})));
    const u32 shared_side = x == 0 ? 2u : 0u;  // +x of the west tile, -x of the east one
    u32 stretches = 0;
    for (const TilePortal& portal : tile.portals()) {
      if (portal.side == shared_side) ++stretches;
    }
    REQUIRE(stretches == 2);
  }

  const Vec3 west(8.0f, 0.5f, 54.0f);
  const Vec3 east(120.0f, 0.5f, 54.0f);
  const f32 over_border = estimate_or_none(graph, west, east);
  REQUIRE(over_border > 0.0f);

  // The same stretch whichever tile landed last.
  RegionGraph backward;
  hand_over(backward, world.mesh, TileCoord{1, 0});
  hand_over(backward, world.mesh, TileCoord{0, 0});
  CHECK(estimate_or_none(backward, west, east) == over_border);

  // And the same one after a link beside it has been and gone.
  REQUIRE(graph.add_link(7, Vec3(60.0f, 0.0f, 54.0f), Vec3(68.0f, 0.0f, 54.0f)));
  CHECK(estimate_or_none(graph, west, east) == over_border);
  CHECK(graph.remove_link(7));
  CHECK(graph.edge_count() == 2);
  CHECK(estimate_or_none(graph, west, east) == over_border);
}

TEST_CASE("nav: the region graph is a function of its tiles and links, not of their order") {
  World world;
  REQUIRE(world.init() == Status::Ok);
  REQUIRE(world.build_all(world_with_divider(0.0f)) == Status::Ok);
  const TileCoord tiles[4] = {TileCoord{0, 0}, TileCoord{0, 1}, TileCoord{1, 0}, TileCoord{1, 1}};

  // Two doors between the lower rooms, one between the upper ones, and a link between two tiles
  // that share a border. The ids do not ascend in the order they are added.
  RegionGraph& forward = world.graph;
  REQUIRE(forward.node_count() == 4);
  REQUIRE(add_door(forward, 30, 12.0f));
  REQUIRE(add_door(forward, 10, 44.0f));
  REQUIRE(add_door(forward, 20, 100.0f));
  const Vec3 low(10.0f, 0.0f, 60.0f);
  const Vec3 high(10.0f, 0.0f, 68.0f);
  REQUIRE(forward.add_link(40, low, high));
  const Vector<f32> expected = all_answers(forward);
  for (const f32 answer : expected)
    CHECK(answer >= 0.0f);  // every point reaches every other, so nothing below is compared at -1

  // The same content backwards, the links before there is any tile to put them in.
  RegionGraph backward;
  CHECK_FALSE(backward.add_link(40, low, high));
  CHECK_FALSE(add_door(backward, 20, 100.0f));
  CHECK_FALSE(add_door(backward, 10, 44.0f));
  CHECK_FALSE(add_door(backward, 30, 12.0f));
  for (u32 i = 4; i-- > 0;)
    hand_over(backward, world.mesh, tiles[i]);
  CHECK(backward.node_count() == forward.node_count());
  CHECK(backward.edge_count() == forward.edge_count());
  CHECK(all_answers(backward) == expected);

  // The same content after a history: links taken away and put back, one that came and went, and
  // a tile that left and returned.
  RegionGraph churned;
  for (const TileCoord coord : tiles)
    hand_over(churned, world.mesh, coord);
  REQUIRE(add_door(churned, 30, 12.0f));
  REQUIRE(add_door(churned, 10, 44.0f));
  REQUIRE(add_door(churned, 20, 100.0f));
  REQUIRE(churned.add_link(40, low, high));
  churned.remove_tile(TileCoord{1, 0});
  hand_over(churned, world.mesh, TileCoord{1, 0});
  REQUIRE(churned.remove_link(10));
  REQUIRE(add_door(churned, 10, 44.0f));
  REQUIRE(churned.remove_link(40));
  REQUIRE(churned.add_link(40, low, high));
  REQUIRE(add_door(churned, 5, 28.0f));
  REQUIRE(churned.remove_link(5));
  CHECK(churned.link_count() == forward.link_count());
  CHECK(churned.edge_count() == forward.edge_count());
  CHECK(all_answers(churned) == expected);

  // And handing every tile over once more changes nothing.
  for (const TileCoord coord : tiles)
    hand_over(churned, world.mesh, coord);
  CHECK(churned.edge_count() == forward.edge_count());
  CHECK(all_answers(churned) == expected);
}
