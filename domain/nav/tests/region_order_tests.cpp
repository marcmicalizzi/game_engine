// The coarse tier answers for the world and not for the order its tiles arrived in (S152).
//
// Tiles are built on workers and land in whatever order the workers finish, and a tile rebuilt in
// place takes its node indices from the free list, so a node's index says when a region arrived
// and nothing about where it is. Every case here hands one world to several graphs in several
// orders and asks for the same estimate to the bit.
//
// The tiles are written by hand rather than built from geometry: two routes tie only when their
// crossings stand exactly where the case puts them, which a voxelized border does not promise.

#include "../src/tile_format.h"

#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/math/math.h>
#include <domain/nav/region_graph.h>
#include <domain/nav/tile.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <iterator>
#include <span>
#include <utility>

namespace engine::nav {

// What one search did: its answer; its route, as the regions from the start's to the goal's; and
// for every region of the graph whether it was reached, whether it was expanded, the cost so far
// and the crossing it was entered by.
struct Walk {
  struct Reach {
    bool reached = false;
    bool expanded = false;
    f32 cost = 0.0f;
    Vec3 crossing{};
    bool operator==(const Reach&) const = default;
  };
  bool found = false;
  f32 estimate = 0.0f;
  Vector<u32> route;
  Vector<Reach> regions;
};

// How often a tie was there to be settled, so a case can say it met some.
struct Ties {
  u32 by_tile = 0;       // comparisons of the queue settled by the tile
  u32 by_component = 0;  // and by the component within one tile
  u32 equal_ways = 0;    // a region reached again at the same cost by another crossing
  u32 dropped = 0;       // pushed below the cost just taken while others waited at it
};

struct RegionGraphTestPeek {
  // THE REFERENCE. The search as S152 first built it, kept here so that the one the module has can
  // be held to it: the whole rule stands in the queue's comparison, cost, then tile, then
  // component, so the standard heap gives the least entry by definition. `estimate_distance` must
  // match it region for region and bit for bit. Do not change it to follow the module.
  static Walk reference(const RegionGraph& graph, Vec3 from, Vec3 to, Ties& ties) {
    Walk walk;
    const u32 start = graph.find_region(from);
    const u32 goal = graph.find_region(to);
    if (start == k_invalid_region || goal == k_invalid_region) return walk;
    if (start == goal) {
      walk.found = true;
      walk.estimate = distance(from, to);
      walk.route.push_back(start);
      return walk;
    }
    walk.regions.resize(graph.nodes_.size());
    Vector<u32> came_from;
    came_from.resize(graph.nodes_.size());

    const auto later = [&graph, &ties](u64 a, u64 b) {
      if (((a ^ b) >> 32) != 0) return a > b;
      const RegionNode& node_a = graph.nodes_[static_cast<u32>(a)];
      const RegionNode& node_b = graph.nodes_[static_cast<u32>(b)];
      if (node_a.coord != node_b.coord) {
        ++ties.by_tile;
        return node_a.coord > node_b.coord;
      }
      if (node_a.component != node_b.component) ++ties.by_component;
      return node_a.component > node_b.component;
    };
    const auto place_less = [](Vec3 a, Vec3 b) {
      if (a.x != b.x) return a.x < b.x;
      if (a.z != b.z) return a.z < b.z;
      return a.y < b.y;
    };
    Vector<u64> heap;
    const auto push = [&heap, &later](f32 f, u32 index) {
      heap.push_back((static_cast<u64>(std::bit_cast<u32>(f)) << 32) | index);
      std::push_heap(heap.begin(), heap.end(), later);
    };

    walk.regions[start].reached = true;
    walk.regions[start].crossing = from;
    push(distance(from, graph.nodes_[start].centroid), start);
    while (!heap.empty()) {
      std::pop_heap(heap.begin(), heap.end(), later);
      const u64 taken = heap.back();
      const u32 current = static_cast<u32>(taken);
      heap.pop_back();
      const bool others = !heap.empty() && (heap[0] >> 32) == (taken >> 32);
      Walk::Reach& here = walk.regions[current];
      if (here.expanded) continue;
      here.expanded = true;
      if (current == goal) {
        walk.found = true;
        walk.estimate = here.cost + distance(here.crossing, to);
        for (u32 at = goal; at != start; at = came_from[at])
          walk.route.push_back(at);
        walk.route.push_back(start);
        std::reverse(walk.route.begin(), walk.route.end());
        return walk;
      }
      for (const RegionGraph::Edge& edge : graph.edges_[current]) {
        Walk::Reach& there = walk.regions[edge.node];
        if (there.expanded) continue;
        const f32 cost = here.cost + distance(here.crossing, edge.point);
        if (there.reached && there.cost < cost) continue;
        if (there.reached && there.cost == cost) {
          if (there.crossing != edge.point) ++ties.equal_ways;
          if (!place_less(edge.point, there.crossing)) continue;
        }
        there = {true, false, cost, edge.point};
        came_from[edge.node] = current;
        const f32 f = cost + distance(edge.point, to);
        if (others && std::bit_cast<u32>(f) < static_cast<u32>(taken >> 32)) ++ties.dropped;
        push(f, edge.node);
      }
    }
    return walk;
  }

  // The module's own search, read from the scratch it leaves. It keeps no way back, so the route is
  // followed from the goal: the region before one is the expanded neighbour whose crossing and cost
  // are the ones it was entered by. Where not exactly one neighbour fits, the route is left empty;
  // a world with no two crossings in one place never comes to that.
  static Walk built(const RegionGraph& graph, Vec3 from, Vec3 to) {
    Walk walk;
    walk.found = graph.estimate_distance(from, to, walk.estimate);
    const u32 start = graph.find_region(from);
    const u32 goal = graph.find_region(to);
    if (start == k_invalid_region || goal == k_invalid_region) return walk;
    if (start == goal) {
      walk.route.push_back(start);
      return walk;
    }
    walk.regions.resize(graph.nodes_.size());
    for (u32 i = 0; i < walk.regions.size(); ++i) {
      if (graph.visit_stamp_[i] != graph.visit_epoch_) continue;
      walk.regions[i] = {true, graph.closed_stamp_[i] == graph.visit_epoch_, graph.g_score_[i],
                         graph.entry_point_[i]};
    }
    if (!walk.found) return walk;
    walk.route.push_back(goal);
    for (u32 at = goal; at != start;) {
      const Walk::Reach& there = walk.regions[at];
      u32 before = k_invalid_region;
      u32 fits = 0;
      for (const RegionGraph::Edge& edge : graph.edges_[at]) {
        const Walk::Reach& here = walk.regions[edge.node];
        if (!here.expanded || edge.point != there.crossing ||
            here.cost + distance(here.crossing, edge.point) != there.cost)
          continue;
        before = edge.node;
        ++fits;
      }
      if (fits != 1 || walk.route.size() > walk.regions.size()) {
        walk.route.clear();
        return walk;
      }
      walk.route.push_back(before);
      at = before;
    }
    std::reverse(walk.route.begin(), walk.route.end());
    return walk;
  }

  // Whether the two agree on one trip: the route, the estimate's bits and every region's state.
  static bool agree(const RegionGraph& graph, Vec3 from, Vec3 to) {
    Ties ties;
    const Walk expected = reference(graph, from, to, ties);
    const Walk walk = built(graph, from, to);
    return walk.found == expected.found &&
           std::bit_cast<u32>(walk.estimate) == std::bit_cast<u32>(expected.estimate) &&
           std::ranges::equal(walk.route, expected.route) &&
           std::ranges::equal(walk.regions, expected.regions);
  }
};

}  // namespace engine::nav

using namespace engine;
using namespace engine::nav;

namespace {

constexpr f32 k_tile = 64.0f;
constexpr u8 k_plus_z = 1;
constexpr u8 k_plus_x = 2;

struct HandTile {
  TileCoord coord{};
  Vector<TileRegionInfo> regions;
  Vector<TilePortal> portals;
};

// A world of hand-written tiles. `region` boxes are z ranges within the tile, the whole of it in x.
struct HandWorld {
  Vector<HandTile> tiles;

  HandTile& at(TileCoord coord) {
    for (HandTile& tile : tiles)
      if (tile.coord == coord) return tile;
    tiles.push_back(HandTile{});
    tiles.back().coord = coord;
    return tiles.back();
  }

  void region(TileCoord coord, f32 z0 = 0.0f, f32 z1 = k_tile) {
    const Vec3 corner(static_cast<f32>(coord.x) * k_tile, 0.0f, static_cast<f32>(coord.y) * k_tile);
    TileRegionInfo info;
    info.bounds.expand(corner + Vec3(0.0f, -1.0f, z0));
    info.bounds.expand(corner + Vec3(k_tile, 1.0f, z1));
    info.centroid = corner + Vec3(k_tile * 0.5f, 0.0f, (z0 + z1) * 0.5f);
    info.area = k_tile * (z1 - z0);
    info.poly_count = 1;
    at(coord).regions.push_back(info);
  }

  // A 4 m doorway from region `ra` of `a` to region `rb` of the tile across `side` (+x or +z),
  // centred `along` metres up the shared border at height `y`. `far_first` lists the doorway
  // before the others in the far tile, as a tile whose polygons came in another order would.
  void door(TileCoord a, u16 ra, u8 side, u16 rb, f32 along, f32 y = 0.0f, bool far_first = false) {
    const bool x_side = side == k_plus_x;
    const TileCoord b = x_side ? TileCoord{a.x + 1, a.y} : TileCoord{a.x, a.y + 1};
    const f32 centre = static_cast<f32>(x_side ? a.y : a.x) * k_tile + along;
    TilePortal portal;
    portal.lo = centre - 2.0f;
    portal.hi = centre + 2.0f;
    portal.y_min = y;
    portal.y_max = y;
    portal.axis = static_cast<f32>(x_side ? b.x : b.y) * k_tile;
    portal.region = ra;
    portal.side = side;
    at(a).portals.push_back(portal);
    portal.region = rb;
    portal.side = static_cast<u8>((side + 2u) & 3u);
    Vector<TilePortal>& far = at(b).portals;
    far.push_back(portal);
    if (far_first) std::rotate(far.begin(), far.end() - 1, far.end());
  }

  // The tiles' bytes, their portals in the builder's order: region, side, lo, and what is equal in
  // all three as it was listed.
  Vector<NavTileData> build() const {
    Vector<NavTileData> out;
    for (const HandTile& tile : tiles) {
      detail::TileMesh mesh;
      mesh.header.tile_x = tile.coord.x;
      mesh.header.tile_y = tile.coord.y;
      mesh.header.grid_tile_size = k_tile;
      mesh.header.walkable_climb = 0.4f;
      mesh.header.nvp = 6;
      mesh.header.region_count = tile.regions.size();
      mesh.header.portal_count = tile.portals.size();
      mesh.regions.assign(tile.regions.begin(), tile.regions.end());
      mesh.portals.assign(tile.portals.begin(), tile.portals.end());
      std::stable_sort(mesh.portals.begin(), mesh.portals.end(),
                       [](const TilePortal& a, const TilePortal& b) {
                         if (a.region != b.region) return a.region < b.region;
                         if (a.side != b.side) return a.side < b.side;
                         return a.lo < b.lo;
                       });
      Vector<u8> bytes;
      detail::encode_tile(mesh, bytes);
      NavTileData data;
      REQUIRE(data.from_bytes(std::span<const u8>(bytes.data(), bytes.size())));
      out.push_back(std::move(data));
    }
    return out;
  }
};

// What one world answers over every arrival order of its tiles.
struct Answers {
  u32 orders = 0;
  f32 least = 0.0f;
  f32 most = 0.0f;
  bool reached = true;

  void add(const RegionGraph& graph, Vec3 from, Vec3 to) {
    f32 estimate = 0.0f;
    reached = graph.estimate_distance(from, to, estimate) && reached;
    least = orders == 0 ? estimate : std::min(least, estimate);
    most = orders == 0 ? estimate : std::max(most, estimate);
    ++orders;
    CHECK(RegionGraphTestPeek::agree(graph, from, to));
  }
};

Answers every_order(const HandWorld& world, Vec3 from, Vec3 to) {
  const Vector<NavTileData> tiles = world.build();
  Vector<u32> order;
  for (u32 i = 0; i < tiles.size(); ++i)
    order.push_back(i);
  Answers answers;
  do {
    RegionGraph graph;
    for (const u32 i : order)
      graph.set_tile(tiles[i]);
    answers.add(graph, from, to);
  } while (std::next_permutation(order.begin(), order.end()));
  return answers;
}

// The same, and then one graph whose tile at `rebuilt` is handed over three times more: its nodes
// come back from the free list in the other order each time.
Answers every_order_and_rebuild(const HandWorld& world, TileCoord rebuilt, Vec3 from, Vec3 to) {
  Answers answers = every_order(world, from, to);
  const Vector<NavTileData> tiles = world.build();
  RegionGraph graph;
  for (const NavTileData& tile : tiles)
    graph.set_tile(tile);
  for (u32 rebuild = 0; rebuild < 3; ++rebuild) {
    for (const NavTileData& tile : tiles)
      if (tile.coord() == rebuilt) graph.set_tile(tile);
    answers.add(graph, from, to);
  }
  return answers;
}

// The length of a way through `points`, added in the order the walk adds it.
f32 way(std::span<const Vec3> points) {
  f32 total = 0.0f;
  for (usize i = 1; i < points.size(); ++i)
    total += distance(points[i - 1], points[i]);
  return total;
}

}  // namespace

// The start (32, 32) and the goal (160, 160) stand on the line x = z, and the two ways round, by
// tile (1, 0) and by tile (0, 1), are each other's mirror about it: 32 m to the first crossing,
// then the same diagonal into tile (1, 1), so the two first regions tie in the queue and the two
// ways into tile (1, 1) tie in cost. The one way on from there leaves off the line, so which of the
// two crossings the walk entered by is 8 m of the answer. Before S152 the queue took the region
// that arrived first and tile (1, 1) kept the way that region gave it. Either rule alone, the
// queue's or the crossing's, keeps this case green; the three cases after it hold them one by one.
TEST_CASE("nav: two equal ways into a region give one estimate in every arrival order") {
  HandWorld world;
  for (const TileCoord c : {TileCoord{0, 0}, TileCoord{1, 0}, TileCoord{0, 1}, TileCoord{1, 1},
                            TileCoord{2, 1}, TileCoord{2, 2}})
    world.region(c);
  world.door({0, 0}, 0, k_plus_x, 0, 32.0f);  // (64, 32)
  world.door({0, 0}, 0, k_plus_z, 0, 32.0f);  // (32, 64)
  world.door({1, 0}, 0, k_plus_z, 0, 32.0f);  // (96, 64)
  world.door({0, 1}, 0, k_plus_x, 0, 32.0f);  // (64, 96)
  world.door({1, 1}, 0, k_plus_x, 0, 48.0f);  // (128, 112)
  world.door({2, 1}, 0, k_plus_z, 0, 32.0f);  // (160, 128)

  const Answers answers = every_order(world, Vec3(32.0f, 0.0f, 32.0f), Vec3(160.0f, 0.0f, 160.0f));
  CHECK(answers.orders == 720);
  CHECK(answers.reached);
  CHECK(answers.least == answers.most);
}

// A tie in the queue alone, between a region on one way and the goal's region reached by the other.
// Both f are 40 sqrt(5) + 8 sqrt(13): from (48, 48) by (64, 16) and (88, 64) to (112, 80), and by
// (24, 64) straight to it. The second way enters the goal's region at (64, 96), cheaper so far
// (80.1 m against 89.4) and farther from the goal: expanded before the goal's region it replaces
// the first way in (130.7 m), after it, it does not (118.3 m). Nothing here is two equal ways into
// one region, so only the queue's own order can settle it.
TEST_CASE("nav: two regions tied in the queue are taken in one order whatever arrived first") {
  const Vec3 from(48.0f, 0.0f, 48.0f);
  const Vec3 to(112.0f, 0.0f, 80.0f);
  const Vec3 first(64.0f, 0.0f, 16.0f);
  const Vec3 second(88.0f, 0.0f, 64.0f);
  const Vec3 other(24.0f, 0.0f, 64.0f);
  REQUIRE((distance(from, first) + distance(first, second)) + distance(second, to) ==
          distance(from, other) + distance(other, to));

  HandWorld world;
  for (const TileCoord c : {TileCoord{0, 0}, TileCoord{1, 0}, TileCoord{0, 1}, TileCoord{1, 1}})
    world.region(c);
  world.door({0, 0}, 0, k_plus_x, 0, 16.0f);  // (64, 16)
  world.door({1, 0}, 0, k_plus_z, 0, 24.0f);  // (88, 64)
  world.door({0, 0}, 0, k_plus_z, 0, 24.0f);  // (24, 64)
  world.door({0, 1}, 0, k_plus_x, 0, 32.0f);  // (64, 96)

  const Answers answers = every_order(world, from, to);
  CHECK(answers.orders == 24);
  CHECK(answers.reached);
  CHECK(answers.least == answers.most);
}

// Two regions of one tile tie, so the tile's place does not part them and their component must.
// From (176, 32) both are 40 m off, mirrored about the line z = 32 to the goal (32, 32), so their f
// are one number. Component 0's way on runs straight at the goal and ties with them again, and its
// tile is the lesser, so it is taken before component 1, whose way in is cheaper so far and longer
// in the end. Before S152 a rebuild of the tile that changed nothing turned the two about.
TEST_CASE("nav: two tied regions of one tile are taken by component, before and after a rebuild") {
  const Vec3 from(176.0f, 0.0f, 32.0f);
  const Vec3 to(32.0f, 0.0f, 32.0f);
  const Vec3 zero[4] = {from, Vec3(128.0f, 0.0f, 56.0f), Vec3(64.0f, 0.0f, 40.0f), to};
  const Vec3 one[4] = {from, Vec3(128.0f, 0.0f, 8.0f), Vec3(64.0f, 0.0f, 4.0f), to};
  REQUIRE(way(zero) == distance(from, one[1]) + distance(one[1], to));  // the tie, to the bit
  REQUIRE(way(std::span(one, 3)) < way(std::span(zero, 3)));
  REQUIRE(way(one) > way(zero));

  HandWorld world;
  world.region({0, 0});
  world.region({1, 0}, 32.0f, 64.0f);
  world.region({1, 0}, 0.0f, 32.0f);
  world.region({2, 0});
  world.door({0, 0}, 0, k_plus_x, 0, 40.0f);
  world.door({0, 0}, 0, k_plus_x, 1, 4.0f);
  world.door({1, 0}, 0, k_plus_x, 0, 56.0f);
  world.door({1, 0}, 1, k_plus_x, 0, 8.0f);

  const Answers answers = every_order_and_rebuild(world, {1, 0}, from, to);
  CHECK(answers.orders == 9);
  CHECK(answers.reached);
  CHECK(answers.least == way(zero));
  CHECK(answers.most == way(zero));
}

// Two equal ways into one region where the first the walk sees is not the lesser crossing: the
// queue takes component 0 first, which enters tile (2, 0) at (128, 48), and the way kept is
// component 1's, by (128, 16).
TEST_CASE("nav: of two equal ways into a region the lesser crossing is kept in every order") {
  HandWorld world;
  world.region({0, 0});
  world.region({1, 0}, 32.0f, 64.0f);
  world.region({1, 0}, 0.0f, 32.0f);
  world.region({2, 0});
  world.region({3, 0});
  world.door({0, 0}, 0, k_plus_x, 0, 48.0f);
  world.door({0, 0}, 0, k_plus_x, 1, 16.0f);
  world.door({1, 0}, 0, k_plus_x, 0, 48.0f);
  world.door({1, 0}, 1, k_plus_x, 0, 16.0f);
  world.door({2, 0}, 0, k_plus_x, 0, 56.0f);
  const Vec3 kept[5] = {Vec3(32.0f, 0.0f, 32.0f), Vec3(64.0f, 0.0f, 16.0f),
                        Vec3(128.0f, 0.0f, 16.0f), Vec3(192.0f, 0.0f, 56.0f),
                        Vec3(224.0f, 0.0f, 32.0f)};

  const Answers answers = every_order_and_rebuild(world, {1, 0}, kept[0], kept[4]);
  CHECK(answers.orders == 27);
  CHECK(answers.reached);
  CHECK(answers.least == way(kept));
  CHECK(answers.most == way(kept));
}

// Two doorways between the same two regions, one above the other at one place along the border (a
// building's two floors, joined by stairs inside each tile). The edge between the regions keeps one
// crossing, and before S152 it was the first in the list of whichever tile arrived second. The
// lesser tile lists the upper floor first, so taking the first in one fixed tile's list, which is
// the same in every order too, is not enough: the crossing kept is the lesser place.
TEST_CASE("nav: two doorways between the same regions give one crossing in every arrival order") {
  HandWorld world;
  world.region({0, 0});
  world.region({1, 0});
  world.door({0, 0}, 0, k_plus_x, 0, 32.0f, 24.0f);
  world.door({0, 0}, 0, k_plus_x, 0, 32.0f, 0.0f, /*far_first=*/true);

  const Answers answers = every_order(world, Vec3(32.0f, 0.0f, 32.0f), Vec3(96.0f, 0.0f, 32.0f));
  CHECK(answers.orders == 2);
  CHECK(answers.reached);
  CHECK(answers.least == answers.most);
  CHECK(answers.most == 64.0f);  // the lower floor's, the lesser place
}

// A doorway and a link between the same two regions, the link landing before, between or after the
// tiles, its crossing once the lesser place and once the greater. The edge keeps the doorway's: a
// tile that lands joins its borders before its links, and a link over an edge adds nothing. This
// held before S152 too; joining the links first, or giving the pair the lesser of the two
// crossings, breaks it for the link at 16 m.
TEST_CASE("nav: a doorway and a link between the same regions give one estimate in every order") {
  HandWorld world;
  world.region({0, 0});
  world.region({1, 0});
  world.door({0, 0}, 0, k_plus_x, 0, 32.0f);
  const Vector<NavTileData> tiles = world.build();
  constexpr u32 k_link = 2;  // after the two tiles
  for (const f32 along : {16.0f, 48.0f}) {
    CAPTURE(along);
    u32 order[3] = {0, 1, k_link};
    Answers answers;
    do {
      RegionGraph graph;
      for (const u32 i : order) {
        if (i != k_link) {
          graph.set_tile(tiles[i]);
          continue;
        }
        // Live at once where both its tiles are in, and kept for them where one is still to land.
        const bool live = graph.add_link(1, Vec3(48.0f, 0.0f, along), Vec3(80.0f, 0.0f, along));
        CHECK(live == (order[2] == k_link));
      }
      CHECK(graph.link_count() == 1);  // held in every order, before its tiles or after
      CHECK(graph.neighbour_count(graph.find_region(Vec3(32.0f, 0.0f, 32.0f))) == 1);
      answers.add(graph, Vec3(32.0f, 0.0f, 32.0f), Vec3(96.0f, 0.0f, 32.0f));
    } while (std::next_permutation(std::begin(order), std::end(order)));
    CHECK(answers.orders == 6);
    CHECK(answers.reached);
    CHECK(answers.least == 64.0f);  // straight through the doorway
    CHECK(answers.most == 64.0f);
  }
}

// The mirrored world with the way by tile (0, 1), the one a tie goes to, made longer.
TEST_CASE("nav: of two unequal ways the shorter is given in every arrival order") {
  HandWorld world;
  for (const TileCoord c : {TileCoord{0, 0}, TileCoord{1, 0}, TileCoord{0, 1}, TileCoord{1, 1}})
    world.region(c);
  world.door({0, 0}, 0, k_plus_x, 0, 32.0f);  // (64, 32)
  world.door({1, 0}, 0, k_plus_z, 0, 32.0f);  // (96, 64)
  world.door({0, 0}, 0, k_plus_z, 0, 32.0f);  // (32, 64)
  world.door({0, 1}, 0, k_plus_x, 0, 48.0f);  // (64, 112)
  const Vec3 from(32.0f, 0.0f, 32.0f);
  const Vec3 to(96.0f, 0.0f, 96.0f);
  const Vec3 points[4] = {from, Vec3(64.0f, 0.0f, 32.0f), Vec3(96.0f, 0.0f, 64.0f), to};
  const f32 shorter = way(points);

  const Answers answers = every_order(world, from, to);
  CHECK(answers.orders == 24);
  CHECK(answers.reached);
  CHECK(answers.least == shorter);
  CHECK(answers.most == shorter);
}

// Seeded worlds with every doorway on a 16 m lattice, so equal routes are common, some tiles in two
// regions and some region pairs with a second doorway a floor up. Each world is handed over in its
// own order and in shuffled ones, some of the tiles twice, and every pair of tile centres asked.
TEST_CASE("nav: a graph's estimates do not depend on the order its tiles were handed over") {
  constexpr i32 k_side = 5;
  constexpr u32 k_worlds = 6;
  constexpr u32 k_orders = 5;
  u32 asked = 0;
  u32 reached = 0;
  u32 differ = 0;
  u32 unlike_reference = 0;
  for (u32 w = 0; w < k_worlds; ++w) {
    u64 state = mix64(k_hash_seed + w);
    const auto draw = [&state](u32 bound) {
      state = mix64(state + k_hash_seed);
      return static_cast<u32>(state % bound);
    };
    HandWorld world;
    u16 regions[k_side][k_side] = {};
    for (i32 x = 0; x < k_side; ++x)
      for (i32 y = 0; y < k_side; ++y) {
        regions[x][y] = draw(3) == 0 ? 2 : 1;
        if (regions[x][y] == 2) {
          world.region({x, y}, 0.0f, 32.0f);
          world.region({x, y}, 32.0f, 64.0f);
        } else {
          world.region({x, y});
        }
      }
    for (i32 x = 0; x < k_side; ++x)
      for (i32 y = 0; y < k_side; ++y)
        for (const u8 side : {k_plus_x, k_plus_z}) {
          const i32 bx = side == k_plus_x ? x + 1 : x;
          const i32 by = side == k_plus_x ? y : y + 1;
          if (bx >= k_side || by >= k_side || draw(8) == 0) continue;
          const u16 ra = static_cast<u16>(draw(regions[x][y]));
          const u16 rb = static_cast<u16>(draw(regions[bx][by]));
          const f32 along = 16.0f * static_cast<f32>(1 + draw(3));
          world.door({x, y}, ra, side, rb, along);
          if (draw(4) == 0) world.door({x, y}, ra, side, rb, along, 8.0f, /*far_first=*/true);
        }

    const Vector<NavTileData> tiles = world.build();
    RegionGraph reference;
    for (const NavTileData& tile : tiles)
      reference.set_tile(tile);
    for (u32 o = 0; o < k_orders; ++o) {
      Vector<u32> order;
      for (u32 i = 0; i < tiles.size(); ++i) {
        order.push_back(i);
        if (draw(4) == 0) order.push_back(i);
      }
      for (u32 i = order.size() - 1; i > 0; --i)
        std::swap(order[i], order[draw(i + 1)]);
      RegionGraph graph;
      for (const u32 i : order)
        graph.set_tile(tiles[i]);
      REQUIRE(graph.node_count() == reference.node_count());
      REQUIRE(graph.edge_count() == reference.edge_count());

      const auto centre = [](i32 i) {
        return Vec3((static_cast<f32>(i % k_side) + 0.5f) * k_tile, 0.0f,
                    (static_cast<f32>(i / k_side) + 0.5f) * k_tile);
      };
      for (i32 i = 0; i < k_side * k_side; ++i)
        for (i32 j = 0; j < k_side * k_side; ++j) {
          f32 a = 0.0f;
          f32 b = 0.0f;
          const bool found_a = reference.estimate_distance(centre(i), centre(j), a);
          const bool found_b = graph.estimate_distance(centre(i), centre(j), b);
          ++asked;
          reached += found_a ? 1u : 0u;
          if (found_a != found_b || std::bit_cast<u32>(a) != std::bit_cast<u32>(b)) ++differ;
          if (!RegionGraphTestPeek::agree(graph, centre(i), centre(j))) ++unlike_reference;
        }
    }
  }
  CHECK(asked == k_worlds * k_orders * 625u);
  CHECK(reached > asked / 2);
  CHECK(differ == 0);
  CHECK(unlike_reference == 0);
}

// The search settles a tie in cost as an entry leaves the queue; the rule it settles it by is the
// reference's above, which has it in every comparison. Four kinds of seeded world, all of equal
// tiles so that ties are common: every doorway in the middle of its border; doorways on a 16 m
// lattice with some tiles in two regions; a world that is its own mirror about x = z, asked between
// places on that line; and the lattice again with links of a few lengths over it. Each is handed
// over in shuffled orders with some tiles twice and the links among them, so the regions' indices
// lie differently each time, and lies about the grid's origin, so tiles stand on both sides of
// zero. Red if ties are left to the heap, if the component is not compared, or if one of two equal
// ways in is kept as it was found.
TEST_CASE("nav: the search takes the reference's route wherever costs tie") {
  constexpr i32 k_side = 5;
  constexpr i32 k_low = -2;
  constexpr u32 k_worlds = 800;
  constexpr u32 k_orders = 4;
  constexpr u32 k_trips = 6;
  enum Kind : u32 { k_middle, k_lattice, k_mirrored, k_linked, k_kinds };
  const auto centre = [](i32 x, i32 y) {
    return Vec3((static_cast<f32>(x + k_low) + 0.5f) * k_tile, 0.0f,
                (static_cast<f32>(y + k_low) + 0.5f) * k_tile);
  };
  Ties ties[k_kinds];
  u32 graphs = 0;
  u32 found = 0;
  u32 no_route = 0;  // a route the peek could not follow
  u32 routes_differ = 0;
  u32 estimates_differ = 0;
  u32 searches_differ = 0;
  for (u32 w = 0; w < k_worlds; ++w) {
    const u32 kind = w % k_kinds;
    u64 state = mix64(k_hash_seed + 0x5152u + w);
    const auto draw = [&state](u32 bound) {
      state = mix64(state + k_hash_seed);
      return static_cast<u32>(state % bound);
    };
    HandWorld world;
    u16 regions[k_side][k_side] = {};
    for (i32 x = 0; x < k_side; ++x)
      for (i32 y = 0; y < k_side; ++y) {
        const TileCoord coord{x + k_low, y + k_low};
        const bool two = (kind == k_lattice || kind == k_linked) && draw(3) == 0;
        regions[x][y] = two ? 2 : 1;
        world.region(coord, 0.0f, two ? 32.0f : k_tile);
        if (two) world.region(coord, 32.0f, k_tile);
      }
    for (i32 x = 0; x < k_side; ++x)
      for (i32 y = 0; y < k_side; ++y)
        for (const u8 side : {k_plus_x, k_plus_z}) {
          const i32 bx = side == k_plus_x ? x + 1 : x;
          const i32 by = side == k_plus_x ? y : y + 1;
          if (bx >= k_side || by >= k_side || draw(8) == 0) continue;
          const TileCoord coord{x + k_low, y + k_low};
          const f32 along = kind == k_middle ? 32.0f : 16.0f * static_cast<f32>(1 + draw(3));
          if (kind == k_mirrored) {
            // A border and its mirror are drawn once, from the one across x.
            if (side == k_plus_z) continue;
            world.door(coord, 0, k_plus_x, 0, along);
            world.door({coord.y, coord.x}, 0, k_plus_z, 0, along);
            continue;
          }
          const u16 ra = static_cast<u16>(draw(regions[x][y]));
          const u16 rb = static_cast<u16>(draw(regions[bx][by]));
          world.door(coord, ra, side, rb, along);
          // The other regions of the pair, by the doorway mirrored about the tile's middle.
          if (along != 32.0f && (regions[x][y] == 2 || regions[bx][by] == 2) && draw(2) == 0)
            world.door(coord, static_cast<u16>(regions[x][y] - 1 - ra), side,
                       static_cast<u16>(regions[bx][by] - 1 - rb), k_tile - along);
        }
    const Vector<NavTileData> tiles = world.build();

    struct HandLink {
      Vec3 from{};
      Vec3 to{};
    };
    Vector<HandLink> links;
    for (u32 i = 0; kind == k_linked && i < 5; ++i) {
      constexpr i32 k_steps[3][2] = {{2, 0}, {0, 2}, {1, 1}};  // never over a border's own doorway
      const auto& step = k_steps[draw(3)];
      const i32 x = static_cast<i32>(draw(static_cast<u32>(k_side - step[0])));
      const i32 y = static_cast<i32>(draw(static_cast<u32>(k_side - step[1])));
      links.push_back({centre(x, y), centre(x + step[0], y + step[1])});
    }

    for (u32 o = 0; o < k_orders; ++o) {
      Vector<u32> order;  // the tiles, then the links
      for (u32 i = 0; i < tiles.size() + links.size(); ++i) {
        order.push_back(i);
        if (i < tiles.size() && draw(4) == 0) order.push_back(i);
      }
      for (u32 i = order.size() - 1; i > 0; --i)
        std::swap(order[i], order[draw(i + 1)]);
      RegionGraph graph;
      for (const u32 i : order) {
        if (i < tiles.size())
          graph.set_tile(tiles[i]);
        else
          graph.add_link(i, links[i - tiles.size()].from, links[i - tiles.size()].to);
      }
      ++graphs;

      for (u32 trip = 0; trip < k_trips; ++trip) {
        const i32 ax = static_cast<i32>(draw(k_side));
        const i32 bx = static_cast<i32>(draw(k_side));
        const Vec3 from = centre(ax, kind == k_mirrored ? ax : static_cast<i32>(draw(k_side)));
        const Vec3 to = centre(bx, kind == k_mirrored ? bx : static_cast<i32>(draw(k_side)));
        const Walk expected = RegionGraphTestPeek::reference(graph, from, to, ties[kind]);
        const Walk walk = RegionGraphTestPeek::built(graph, from, to);
        found += expected.found ? 1u : 0u;
        no_route += walk.found && walk.route.empty() ? 1u : 0u;
        if (!std::ranges::equal(walk.route, expected.route)) ++routes_differ;
        if (walk.found != expected.found ||
            std::bit_cast<u32>(walk.estimate) != std::bit_cast<u32>(expected.estimate))
          ++estimates_differ;
        if (!std::ranges::equal(walk.regions, expected.regions)) ++searches_differ;
      }
    }
  }
  CHECK(graphs == k_worlds * k_orders);
  CHECK(found > graphs * k_trips / 2);
  CHECK(no_route == 0);
  CHECK(routes_differ == 0);
  CHECK(estimates_differ == 0);
  CHECK(searches_differ == 0);
  // `by_tile` and `by_component` count comparisons the standard library's heap chose to make, so
  // their size is the library's and only "some" is asked of them (libstdc++ made thousands). The
  // other two are counted along the walk, which is the same on every toolchain.
  u32 dropped = 0;
  for (const Ties& met : ties) {
    CHECK(met.by_tile > 0);
    CHECK(met.equal_ways > 100);
    dropped += met.dropped;
    MESSAGE("ties by tile " << met.by_tile << ", by component " << met.by_component
                            << ", equal ways " << met.equal_ways << ", dropped " << met.dropped);
  }
  CHECK(ties[k_lattice].by_component > 0);
  CHECK(ties[k_linked].by_component > 0);
  // A float's rounding along a straight way can put an entry just below the cost others wait at:
  // the search must take it before them, so the worlds here must meet that.
  CHECK(dropped > 0);
}

// Very many ties at once, which the case above seldom meets. The tiles stand in one row and the
// start is linked to most of the others, so every link's crossing is on the straight line to the
// goal and every region up to the goal's double ties with it to the bit, in heaps of up to sixty
// entries; a region with no link is reached by the doorways along the line, which adds an entry at
// the cost just taken; and a tile in two regions is linked to each, a pair of mirrored crossings.
// The regions of lesser place than the goal's are expanded and the rest are not, so one entry
// missed by the walk over the tied ones, or a heap it leaves out of order, shows in what was
// expanded.
TEST_CASE("nav: very many regions tied at once are taken in the reference's order") {
  constexpr i32 k_row = 48;
  constexpr u32 k_worlds = 60;
  constexpr u32 k_trips = 24;
  Ties ties;
  u32 found = 0;
  u32 differ = 0;
  for (u32 w = 0; w < k_worlds; ++w) {
    u64 state = mix64(k_hash_seed + 0x4D41u + w);
    const auto draw = [&state](u32 bound) {
      state = mix64(state + k_hash_seed);
      return static_cast<u32>(state % bound);
    };
    const auto place = [](i32 x, f32 z) {
      return Vec3((static_cast<f32>(x) + 0.5f) * k_tile, 0.0f, z);
    };
    const i32 start = static_cast<i32>(draw(k_row));
    HandWorld world;
    Vector<Vec3> linked;
    for (i32 x = 0; x < k_row; ++x) {
      const bool two = x != start && draw(3) == 0;
      world.region({x, 0}, 0.0f, two ? 32.0f : k_tile);
      if (two) world.region({x, 0}, 32.0f, k_tile);
      if (x + 1 < k_row) world.door({x, 0}, 0, k_plus_x, 0, 32.0f);
      if (x == start || draw(6) == 0) continue;
      linked.push_back(place(x, two ? 16.0f : 32.0f));
      if (two) linked.push_back(place(x, 48.0f));
    }
    const Vector<NavTileData> tiles = world.build();
    Vector<u32> order;
    for (u32 i = 0; i < tiles.size(); ++i)
      order.push_back(i);
    for (u32 i = order.size() - 1; i > 0; --i)
      std::swap(order[i], order[draw(i + 1)]);
    RegionGraph graph;
    for (const u32 i : order)
      graph.set_tile(tiles[i]);
    for (u32 i = 0; i < linked.size(); ++i)
      REQUIRE(graph.add_link(i + 1, place(start, 32.0f), linked[i]));
    for (u32 trip = 0; trip < k_trips; ++trip) {
      const Vec3 to = place(static_cast<i32>(draw(k_row)), 32.0f);
      found += RegionGraphTestPeek::reference(graph, place(start, 32.0f), to, ties).found ? 1u : 0u;
      if (!RegionGraphTestPeek::agree(graph, place(start, 32.0f), to)) ++differ;
    }
  }
  CHECK(found == k_worlds * k_trips);
  CHECK(differ == 0);
  CHECK(ties.by_tile > 0);  // the heap's own comparisons: how many is the library's
  CHECK(ties.by_component > 0);
}
