// Jump links: drops and gaps found from built tiles, what refuses one, the order of the list, and
// the set that adds and removes them (docs/subsystems/nav.md, "Jump links").
//
// The scenes are boxes: a platform is a box whose top is the floor an agent stands on, so its
// sides are the faces a drop goes down and a gap is the air between two of them. Where a count is
// pinned it was read off a run on Linux and is checked on every toolchain, because the list is
// meant to be the same on all of them.

#include "nav_test_support.h"

#include <core/containers/vector.h>
#include <domain/nav/jump_links.h>
#include <domain/nav/nav_mesh.h>
#include <domain/nav/region_graph.h>
#include <domain/nav/tile.h>

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

using namespace engine;
using namespace engine::nav;
using namespace engine::nav::testing;

namespace {

constexpr f32 k_top = 3.0f;  // a platform's floor in the gap scenes: too high to drop from

// A solid block an agent can stand on. `add_box` is an obstacle — its top is wound to face down,
// so the slope test discards it — and this lays a floor over it.
void add_block(Soup& soup, Vec3 lo, Vec3 hi) {
  add_box(soup, lo, hi);
  add_quad_xz(soup, lo.x, lo.z, hi.x, hi.z, hi.y);
}

void add_platform(Soup& soup, f32 x0, f32 z0, f32 x1, f32 z1, f32 top) {
  add_block(soup, Vec3(x0, top - 1.0f, z0), Vec3(x1, top, z1));
}

// A quad from height `y0` along its x0 side to `y1` along its x1 side: a ramp.
void add_ramp_x(Soup& soup, f32 x0, f32 z0, f32 x1, f32 z1, f32 y0, f32 y1) {
  const u32 base = soup.vertices.size();
  soup.vertices.push_back(Vec3(x0, y0, z0));
  soup.vertices.push_back(Vec3(x0, y0, z1));
  soup.vertices.push_back(Vec3(x1, y1, z1));
  soup.vertices.push_back(Vec3(x1, y1, z0));
  const u32 order[6] = {0, 1, 2, 0, 2, 3};
  for (const u32 i : order)
    soup.indices.push_back(base + i);
}

// Tiles and the heights their builds kept, by coordinate.
struct World {
  NavBuildParams params = test_params();
  Vector<TileCoord> coords;
  Vector<NavTileData> tiles;
  Vector<TileHeights> heights;

  void reserve(u32 count) {
    coords.resize(count);
    tiles.resize(count);
    heights.resize(count);
  }

  Status build_one(const Soup& soup, u32 slot, TileCoord coord) {
    coords[slot] = coord;
    return build_tile(params, coord, soup.view(), tiles[slot], nullptr, &heights[slot]);
  }

  // The tiles as the generator takes them, `with_heights` false leaving every field but the
  // start tile's out.
  Vector<JumpLinkTile> around(TileCoord start, bool with_heights = true) const {
    Vector<JumpLinkTile> list;
    for (u32 i = 0; i < coords.size(); ++i) {
      JumpLinkTile tile;
      tile.mesh = &tiles[i];
      tile.heights = (with_heights || coords[i] == start) ? &heights[i] : nullptr;
      list.push_back(tile);
    }
    return list;
  }

  Status find(TileCoord start, Vector<JumpLink>& out, JumpLinkStats* stats = nullptr,
              const JumpLinkParams& link_params = JumpLinkParams{}) const {
    const Vector<JumpLinkTile> list = around(start);
    return find_jump_links(link_params, start,
                           std::span<const JumpLinkTile>(list.data(), list.size()), out, stats);
  }
};

World one_tile(const Soup& soup, const NavBuildParams& params = test_params()) {
  World world;
  world.params = params;
  world.reserve(1);
  REQUIRE(world.build_one(soup, 0, TileCoord{0, 0}) == Status::Ok);
  return world;
}

// Two platforms 16 m wide and 32 m long with `gap` metres of air between their faces at x = 24.
Soup two_platforms(f32 gap) {
  Soup soup;
  add_platform(soup, 8.0f, 16.0f, 24.0f, 48.0f, k_top);
  add_platform(soup, 24.0f + gap, 16.0f, 40.0f + gap, 48.0f, k_top);
  return soup;
}

// Both ends of a link stand on the mesh: the nearest polygon to each is under it, within the
// centimetre the list was rounded to and a climb in height.
void check_on_mesh(const NavMesh& mesh, const JumpLink& link) {
  for (const Vec3 end : {link.start, link.end}) {
    NavPoint point;
    REQUIRE(mesh.find_nearest(end, Vec3(0.3f, 0.5f, 0.3f), walk_only_filter(), point));
    CHECK(std::abs(point.position.x - end.x) < 0.02f);
    CHECK(std::abs(point.position.z - end.z) < 0.02f);
    CHECK(std::abs(point.position.y - end.y) < 0.45f);
  }
}

Status path(const NavMesh& mesh, Vec3 from, Vec3 to, const PathFilter& filter, PathResult& out) {
  Vec3 corridor[64];
  return mesh.find_path(from, to, filter, std::span<Vec3>(corridor), out);
}

// FNV-1a over the list in centimetres: what two toolchains are compared by.
u64 list_hash(const Vector<JumpLink>& links) {
  u64 hash = 0xcbf29ce484222325ull;
  auto mix = [&hash](i64 v) {
    for (u32 i = 0; i < 8; ++i) {
      hash ^= static_cast<u64>(v >> (i * 8)) & 0xffu;
      hash *= 0x100000001b3ull;
    }
  };
  for (const JumpLink& link : links) {
    for (const Vec3 end : {link.start, link.end}) {
      mix(static_cast<i64>(std::floor(end.x * 100.0f + 0.5f)));
      mix(static_cast<i64>(std::floor(end.y * 100.0f + 0.5f)));
      mix(static_cast<i64>(std::floor(end.z * 100.0f + 0.5f)));
    }
    mix(link.start_tile.x);
    mix(link.start_tile.y);
    mix(link.end_tile.x);
    mix(link.end_tile.y);
    mix(link.poly);
    mix(link.edge);
    mix(static_cast<i64>(link.kind));
    mix(link.bidirectional ? 1 : 0);
  }
  return hash;
}

// Four 32 m tiles of platforms: a gap across the border at x = 32, a gap inside tile (0, 0) whose
// far platform runs on into tile (0, 1), and a terrace with a lower step that straddles z = 32.
Soup four_tile_scene() {
  Soup soup;
  add_platform(soup, 4.0f, 4.0f, 31.5f, 26.0f, k_top);
  add_platform(soup, 32.5f, 4.0f, 60.0f, 26.0f, k_top);
  add_platform(soup, 4.0f, 27.5f, 28.0f, 60.0f, k_top);
  add_platform(soup, 36.0f, 36.0f, 60.0f, 60.0f, k_top);
  add_platform(soup, 36.0f, 29.0f, 60.0f, 36.0f, 1.6f);
  return soup;
}

NavBuildParams four_tile_params() {
  NavBuildParams params = test_params();
  params.tile_size = 32.0f;
  return params;
}

constexpr TileCoord k_four[4] = {{0, 0}, {0, 1}, {1, 0}, {1, 1}};

// Builds the four tiles on `workers` threads, taking them in `order`, then finds every tile's
// links on the same threads. The result is the lists joined in tile order.
Vector<JumpLink> four_tiles_links(World& world, const Soup& soup, u32 workers, const u32 order[4]) {
  world.params = four_tile_params();
  world.reserve(4);
  std::atomic<u32> next{0};
  std::atomic<u32> failures{0};
  auto build = [&] {
    for (u32 i = next.fetch_add(1); i < 4; i = next.fetch_add(1)) {
      const u32 slot = order[i];
      if (world.build_one(soup, slot, k_four[slot]) != Status::Ok) failures.fetch_add(1);
    }
  };
  Vector<std::thread> threads;
  for (u32 i = 1; i < workers; ++i)
    threads.emplace_back(build);
  build();
  for (std::thread& thread : threads)
    thread.join();
  threads.clear();
  REQUIRE(failures.load() == 0);

  Vector<JumpLink> lists[4];
  next.store(0);
  auto find = [&] {
    for (u32 i = next.fetch_add(1); i < 4; i = next.fetch_add(1)) {
      const u32 slot = order[i];
      if (world.find(k_four[slot], lists[slot]) != Status::Ok) failures.fetch_add(1);
    }
  };
  for (u32 i = 1; i < workers; ++i)
    threads.emplace_back(find);
  find();
  for (std::thread& thread : threads)
    thread.join();
  REQUIRE(failures.load() == 0);

  Vector<JumpLink> all;
  for (const Vector<JumpLink>& list : lists) {
    for (const JumpLink& link : list)
      all.push_back(link);
  }
  return all;
}

}  // namespace

TEST_CASE("nav: keeping a tile's heights changes no byte of the tile") {
  const Soup soup = two_platforms(1.0f);
  const NavBuildParams params = test_params();
  NavTileData plain;
  NavTileData kept;
  TileHeights heights;
  REQUIRE(build_tile(params, TileCoord{0, 0}, soup.view(), plain) == Status::Ok);
  REQUIRE(build_tile(params, TileCoord{0, 0}, soup.view(), kept, nullptr, &heights) == Status::Ok);
  REQUIRE(plain.bytes().size() == kept.bytes().size());
  CHECK(std::memcmp(plain.bytes().data(), kept.bytes().data(), plain.bytes().size()) == 0);

  // The field covers the tile and the build's border, and holds the platforms' spans.
  CHECK(heights.built);
  CHECK(heights.coord == TileCoord{0, 0});
  CHECK(heights.width == 256 + 2 * heights.border);
  CHECK(heights.depth == heights.width);
  CHECK(heights.column_first.size() == heights.width * heights.depth + 1);
  CHECK(heights.span_count() > 0);

  // A tile with no geometry still says "nothing solid": built, and no columns.
  TileHeights empty;
  NavTileData none;
  REQUIRE(build_tile(params, TileCoord{5, 5}, soup.view(), none, nullptr, &empty) == Status::Ok);
  CHECK(none.empty());
  CHECK(empty.built);
  CHECK(empty.coord == TileCoord{5, 5});
  CHECK(empty.column_first.empty());
}

TEST_CASE("nav: a gap inside reach gets a both-way link and a path crosses it") {
  const World world = one_tile(two_platforms(1.0f));
  Vector<JumpLink> links;
  JumpLinkStats stats;
  REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
  REQUIRE(links.size() > 0);
  CHECK(links.size() == 4);  // pinned: one a mesh edge of the 31 m face, its mirror merged
  CHECK(stats.jumps == links.size());
  CHECK(stats.drops == 0);
  CHECK(stats.unknown_columns == 0);

  NavMesh mesh;
  REQUIRE(mesh.init(test_mesh_options(world.params)) == Status::Ok);
  REQUIRE(mesh.add_tile(world.tiles[0]) == Status::Ok);
  for (const JumpLink& link : links) {
    CHECK(link.kind == JumpLinkKind::Jump);
    CHECK(link.bidirectional);
    CHECK(link.start_tile == TileCoord{0, 0});
    CHECK(link.end_tile == TileCoord{0, 0});
    // Level, across the gap at x = 24..25. The link is longer than the metre of air: each end
    // stands a setback inside the mesh, 0.75 m at this radius and cell size.
    CHECK(std::abs(link.start.y - link.end.y) < 0.01f);
    CHECK((link.start.x < 24.0f) != (link.end.x < 24.0f));
    const f32 setback = mesh_setback(world.params.agent_radius, world.params.cell_size);
    CHECK(setback == doctest::Approx(0.75f));
    CHECK(distance(link.start, link.end) == doctest::Approx(1.0f + 2.0f * setback).epsilon(0.11));
    check_on_mesh(mesh, link);
  }

  const Vec3 west(16.0f, k_top, 32.0f);
  const Vec3 east(33.0f, k_top, 32.0f);
  PathResult before;
  CHECK(path(mesh, west, east, walk_filter(), before) == Status::Partial);

  JumpLinkSet set;
  const JumpLinkReport report =
      set.add(mesh, nullptr, std::span<const JumpLink>(links.data(), links.size()));
  CHECK(report.added == links.size());
  CHECK(report.dropped == 0);
  PathResult across;
  CHECK(path(mesh, west, east, walk_filter(), across) == Status::Ok);
  CHECK_FALSE(across.partial);
  PathResult back;
  CHECK(path(mesh, east, west, walk_filter(), back) == Status::Ok);
  // And an agent that may not jump still cannot cross.
  PathResult walking;
  CHECK(path(mesh, west, east, walk_only_filter(), walking) == Status::Partial);

  // A mirror distance no integer can hold is bounded and not cast: the same link seen from its
  // other side is still found to be held.
  JumpLink swapped = links[0];
  swapped.start = links[0].end;
  swapped.end = links[0].start;
  const JumpLinkReport again = set.add(mesh, nullptr, std::span<const JumpLink>(&swapped, 1), 0.6f,
                                       std::numeric_limits<f32>::infinity());
  CHECK(again.mirrored == 1);
  CHECK(again.added == 0);
}

TEST_CASE("nav: a gap beyond reach gets no link") {
  // Five metres of air is past the 4.08 m a sprinting jump covers. Four is inside it: the limit
  // is on the air between the lips, not on the link, which is a metre and a half longer.
  Vector<JumpLink> links;
  JumpLinkStats stats;
  const World wide = one_tile(two_platforms(5.0f));
  REQUIRE(wide.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
  CHECK(links.size() == 0);
  CHECK(stats.open_edges > 0);
  CHECK(stats.samples > 0);
  CHECK(stats.landings_tested > 0);  // the far platform was seen, and was too far

  // The same gap is inside the reach of a faster mover, so it was the reach that refused it.
  JumpLinkParams fast;
  fast.run_speed = 8.0f;
  REQUIRE(wide.find(TileCoord{0, 0}, links, nullptr, fast) == Status::Ok);
  CHECK(links.size() > 0);

  const World within = one_tile(two_platforms(4.0f));
  REQUIRE(within.find(TileCoord{0, 0}, links) == Status::Ok);
  CHECK(links.size() > 0);
  for (const JumpLink& link : links)
    CHECK(distance(link.start, link.end) > jump_reach(JumpLinkParams{}));  // longer than the air
}

TEST_CASE("nav: a jump's limit is the air between the lips, not the length between mesh edges") {
  // Two ledges with one metre of air between them. The mesh's edges stand a setback behind each
  // lip — 0.75 m at a 0.5 m radius and 1.0 m at the builder's default 0.6 m, on 0.25 m cells —
  // so the links are 2.5 m and 3.0 m long. A mover that can jump 1.2 m gets them all the same,
  // and one that can jump 0.8 m gets none, at either radius.
  for (const f32 agent_radius : {0.5f, 0.6f}) {
    NavBuildParams params = test_params();
    params.agent_radius = agent_radius;
    const World world = one_tile(two_platforms(1.0f), params);
    const f32 setback = mesh_setback(params.agent_radius, params.cell_size);
    CHECK(setback == doctest::Approx(agent_radius == 0.5f ? 0.75f : 1.0f));

    Vector<JumpLink> open;
    REQUIRE(world.find(TileCoord{0, 0}, open) == Status::Ok);
    REQUIRE(open.size() > 0);

    JumpLinkParams can;
    can.max_jump_distance = 1.2f;
    CHECK(jump_reach(can) == doctest::Approx(1.2f));
    Vector<JumpLink> links;
    REQUIRE(world.find(TileCoord{0, 0}, links, nullptr, can) == Status::Ok);
    REQUIRE(links.size() == open.size());
    for (u32 i = 0; i < links.size(); ++i) {
      CHECK(links[i] == open[i]);  // the limit only refuses; it moves nothing
      CHECK(links[i].kind == JumpLinkKind::Jump);
      CHECK(links[i].bidirectional);
      // Longer than the mover's whole limit, and offered: the ends are not the lips.
      CHECK(distance(links[i].start, links[i].end) > 1.2f + setback);
      CHECK(distance(links[i].start, links[i].end) ==
            doctest::Approx(1.0f + 2.0f * setback).epsilon(0.11));
    }

    JumpLinkParams cannot;
    cannot.max_jump_distance = 0.8f;
    JumpLinkStats stats;
    REQUIRE(world.find(TileCoord{0, 0}, links, &stats, cannot) == Status::Ok);
    CHECK(links.size() == 0);
    CHECK(stats.landings_tested > 0);

    // The same two movers by their speed instead of a stated limit: the engine walker's 1.5 m/s
    // walk carries its jump 1.22 m, and 0.98 m/s carries it 0.8 m.
    JumpLinkParams walking;
    walking.run_speed = 1.5f;
    CHECK(jump_reach(walking) == doctest::Approx(1.223f).epsilon(0.001));
    REQUIRE(world.find(TileCoord{0, 0}, links, nullptr, walking) == Status::Ok);
    CHECK(links.size() == open.size());
    JumpLinkParams slow;
    slow.run_speed = 0.98f;
    REQUIRE(world.find(TileCoord{0, 0}, links, nullptr, slow) == Status::Ok);
    CHECK(links.size() == 0);
  }
}

TEST_CASE("nav: a ledge within the drop height gets a one-way link and the way back walks round") {
  // A terrace 1.6 m over a floor, with one ramp up its east side.
  Soup soup;
  add_floor(soup, -4.0f, -4.0f, 68.0f, 68.0f, 0.0f, 18);
  add_block(soup, Vec3(20.0f, 0.0f, 20.0f), Vec3(44.0f, 1.6f, 44.0f));
  add_ramp_x(soup, 44.0f, 28.0f, 48.0f, 36.0f, 1.6f, 0.0f);
  const World world = one_tile(soup);

  Vector<JumpLink> links;
  JumpLinkStats stats;
  REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
  REQUIRE(links.size() > 0);

  NavMesh mesh;
  REQUIRE(mesh.init(test_mesh_options(world.params)) == Status::Ok);
  REQUIRE(mesh.add_tile(world.tiles[0]) == Status::Ok);
  u32 off_the_terrace = 0;
  for (const JumpLink& link : links) {
    // Every link here goes down and none comes back: a drop off a face, or beside the ramp a
    // jump out past its foot. Heights are the voxel floor, at most a cell height (0.2 m) over
    // the surface.
    CHECK_FALSE(link.bidirectional);
    CHECK(link.start.y > link.end.y + 0.4f);
    CHECK(link.start.y - link.end.y <= 2.0f);
    CHECK(link.end.y >= 0.0f);
    CHECK(link.end.y <= 0.21f);
    if (link.kind == JumpLinkKind::Drop && link.start.y >= 1.6f && link.start.y <= 1.81f) {
      ++off_the_terrace;
      // A drop's ends straddle the face: two radii and a few cells apart, never a leap.
      CHECK(distance(Vec3(link.start.x, 0.0f, link.start.z), Vec3(link.end.x, 0.0f, link.end.z)) <=
            2.0f);
    }
    check_on_mesh(mesh, link);
  }
  CHECK(off_the_terrace >= 3);  // the west, north and south faces at least
  CHECK(stats.drops + stats.jumps == links.size());
  CHECK(stats.drops >= off_the_terrace);

  const Vec3 top(32.0f, 1.6f, 32.0f);
  const Vec3 west(10.0f, 0.0f, 32.0f);
  PathResult walked_down;
  REQUIRE(path(mesh, top, west, walk_filter(), walked_down) == Status::Ok);
  PathResult walked_up;
  REQUIRE(path(mesh, west, top, walk_filter(), walked_up) == Status::Ok);

  JumpLinkSet set;
  set.add(mesh, nullptr, std::span<const JumpLink>(links.data(), links.size()));
  PathResult down;
  REQUIRE(path(mesh, top, west, walk_filter(), down) == Status::Ok);
  PathResult up;
  REQUIRE(path(mesh, west, top, walk_filter(), up) == Status::Ok);
  // Down takes the drop off the west face: about 22 m instead of round by the ramp.
  CHECK(down.length < 26.0f);
  CHECK(walked_down.length > 40.0f);
  // Up cannot: with the links in the mesh it is still the walk round by the ramp.
  CHECK(up.length == doctest::Approx(walked_up.length).epsilon(0.01));
  CHECK(up.length > 40.0f);
}

TEST_CASE("nav: a ledge higher than the drop height gets nothing") {
  Soup soup;
  add_floor(soup, -4.0f, -4.0f, 68.0f, 68.0f, 0.0f, 18);
  add_block(soup, Vec3(20.0f, 0.0f, 20.0f), Vec3(44.0f, 2.6f, 44.0f));
  const World world = one_tile(soup);
  Vector<JumpLink> links;
  REQUIRE(world.find(TileCoord{0, 0}, links) == Status::Ok);
  CHECK(links.size() == 0);

  JumpLinkParams bold;
  bold.max_drop_height = 3.0f;
  REQUIRE(world.find(TileCoord{0, 0}, links, nullptr, bold) == Status::Ok);
  CHECK(links.size() > 0);
}

TEST_CASE("nav: a wall, a low ceiling or a bar across the gap refuses the link") {
  Vector<JumpLink> links;
  JumpLinkStats stats;

  SUBCASE("a wall standing in the gap") {
    Soup soup = two_platforms(1.0f);
    add_box(soup, Vec3(24.3f, k_top - 1.0f, 12.0f), Vec3(24.7f, k_top + 3.0f, 52.0f));
    const World world = one_tile(soup);
    REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
    CHECK(links.size() == 0);
    CHECK(stats.landings_tested > 0);  // the far platform was seen, and refused
    CHECK(stats.blocked == stats.landings_tested);
  }

  SUBCASE("a ceiling a metre over the gap") {
    Soup soup = two_platforms(1.0f);
    add_box(soup, Vec3(24.1f, k_top + 1.0f, 12.0f), Vec3(24.9f, k_top + 1.3f, 52.0f));
    const World world = one_tile(soup);
    REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
    CHECK(links.size() == 0);
    CHECK(stats.landings_tested > 0);
  }

  SUBCASE("a bar across half the gap leaves the other half") {
    Soup soup = two_platforms(1.0f);
    add_box(soup, Vec3(24.4f, k_top + 1.0f, 12.0f), Vec3(24.6f, k_top + 1.2f, 32.0f));
    const World world = one_tile(soup);
    REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
    REQUIRE(links.size() > 0);
    for (const JumpLink& link : links) {
      // No link passes within the agent's radius of the bar's end at z = 32.
      CHECK(link.start.z > 32.5f);
      CHECK(link.end.z > 32.5f);
    }
    CHECK(stats.blocked > 0);
  }

  SUBCASE("a sheet of no thickness standing in the gap") {
    // Thinner than any sampling: what stops the arc is that the voxels mark every cell a face
    // touches, so the sheet is a cell thick to the sweep, which steps half a cell.
    Soup soup = two_platforms(1.0f);
    add_ramp_x(soup, 24.4f, 12.0f, 24.4f, 52.0f, k_top - 1.0f, k_top + 3.0f);
    const World world = one_tile(soup);
    REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
    CHECK(links.size() == 0);
    CHECK(stats.landings_tested > 0);
  }
}

TEST_CASE("nav: a slab the arc rises through between two samples refuses the link") {
  // Half a metre of air and a jump twice as fast as the walker's: the feet go 3.26 m up, most of
  // it within the first half cell of the flight. A slab 2.4 m over the ledges leaves an agent of
  // 2 m room to stand under it, and is above the head at the lip and below the feet at the next
  // sample: only a sweep of the heights between the two meets it.
  JumpLinkParams high;
  high.jump_speed = 8.0f;
  Vector<JumpLink> links;
  const World open = one_tile(two_platforms(0.5f));
  REQUIRE(open.find(TileCoord{0, 0}, links, nullptr, high) == Status::Ok);
  REQUIRE(links.size() > 0);

  Soup soup = two_platforms(0.5f);
  add_box(soup, Vec3(24.05f, k_top + 2.4f, 12.0f), Vec3(24.45f, k_top + 2.8f, 52.0f));
  const World under_slab = one_tile(soup);
  JumpLinkStats stats;
  REQUIRE(under_slab.find(TileCoord{0, 0}, links, &stats, high) == Status::Ok);
  CHECK(links.size() == 0);
  CHECK(stats.landings_tested > 0);
}

TEST_CASE("nav: a mover of no width is still stopped by a wall") {
  // `validate` accepts a radius of zero. The disc then covers no area, and the cell its axis
  // stands in is what the sweep reads.
  NavBuildParams params = test_params();
  params.agent_radius = 0.0f;
  Vector<JumpLink> links;
  const World open = one_tile(two_platforms(1.0f), params);
  REQUIRE(open.find(TileCoord{0, 0}, links) == Status::Ok);
  REQUIRE(links.size() > 0);

  Soup soup = two_platforms(1.0f);
  add_box(soup, Vec3(24.3f, k_top - 1.0f, 12.0f), Vec3(24.7f, k_top + 3.0f, 52.0f));
  const World walled = one_tile(soup, params);
  JumpLinkStats stats;
  REQUIRE(walled.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
  CHECK(links.size() == 0);
  CHECK(stats.landings_tested > 0);
}

TEST_CASE("nav: a stair or a slope the agent can walk gets no link") {
  SUBCASE("wall to wall: no ledge anywhere") {
    for (const bool stairs : {true, false}) {
      Soup soup;
      add_floor(soup, -4.0f, -4.0f, 30.0f, 68.0f, 0.0f, 12);
      add_block(soup, Vec3(38.0f, 0.0f, -4.0f), Vec3(68.0f, 2.0f, 68.0f));
      if (stairs) {
        // Eight steps of 0.25 m, each inside the 0.4 m climb.
        for (u32 i = 0; i < 8; ++i) {
          const f32 x = 30.0f + static_cast<f32>(i);
          add_block(soup, Vec3(x, 0.0f, -4.0f),
                    Vec3(x + 1.0f, 0.25f * static_cast<f32>(i + 1), 68.0f));
        }
      } else {
        add_ramp_x(soup, 30.0f, -4.0f, 38.0f, 68.0f, 0.0f, 2.0f);
      }
      const World world = one_tile(soup);
      REQUIRE(world.tiles[0].region_count() == 1);  // one walk from bottom to top
      Vector<JumpLink> links;
      REQUIRE(world.find(TileCoord{0, 0}, links) == Status::Ok);
      CHECK(links.size() == 0);
    }
  }

  SUBCASE("a stair up a ledge: the ledge beside it drops, the stair's own run does not") {
    Soup soup;
    add_floor(soup, -4.0f, -4.0f, 38.0f, 68.0f, 0.0f, 12);
    add_block(soup, Vec3(38.0f, 0.0f, -4.0f), Vec3(68.0f, 2.0f, 68.0f));
    for (u32 i = 0; i < 8; ++i) {
      const f32 x = 30.0f + static_cast<f32>(i);
      add_block(soup, Vec3(x, 0.0f, 24.0f), Vec3(x + 1.0f, 0.25f * static_cast<f32>(i + 1), 40.0f));
    }
    const World world = one_tile(soup);
    Vector<JumpLink> links;
    REQUIRE(world.find(TileCoord{0, 0}, links) == Status::Ok);
    REQUIRE(links.size() > 0);
    u32 off_the_ledge = 0;
    for (const JumpLink& link : links) {
      CHECK(link.kind == JumpLinkKind::Drop);
      // Nothing runs down the stair: a link with both ends between its sides would be one.
      const bool start_on_run = link.start.z > 24.6f && link.start.z < 39.4f;
      const bool end_on_run = link.end.z > 24.6f && link.end.z < 39.4f;
      CHECK_FALSE((start_on_run && end_on_run));
      if (link.start.x > 38.0f) ++off_the_ledge;
    }
    CHECK(off_the_ledge >= 2);  // the ledge either side of the stair
  }
}

TEST_CASE("nav: a long straight ledge gives a few links, not hundreds") {
  // 64 m of ledge at x = 32, 1.6 m over the floor, running out of the tile at both ends.
  Soup soup;
  add_floor(soup, -4.0f, -4.0f, 68.0f, 68.0f, 0.0f, 18);
  add_block(soup, Vec3(-4.0f, 0.0f, -4.0f), Vec3(32.0f, 1.6f, 68.0f));
  const World world = one_tile(soup);
  Vector<JumpLink> links;
  JumpLinkStats stats;
  REQUIRE(world.find(TileCoord{0, 0}, links, &stats) == Status::Ok);
  CHECK(stats.samples > 100);  // the ledge was sampled every half metre
  CHECK(links.size() == 8);    // pinned: one a mesh edge of the ledge, eight metres apart
  CHECK(stats.stretches == links.size() + stats.merged);
  for (u32 i = 0; i < links.size(); ++i) {
    CHECK(links[i].kind == JumpLinkKind::Drop);
    CHECK(links[i].start.x < 32.0f);
    CHECK(links[i].end.x > 32.0f);
    for (u32 j = 0; j < i; ++j)
      CHECK(distance(links[i].start, links[j].start) >= JumpLinkParams{}.link_spacing);
  }

  // Coarser sampling and wider spacing give fewer still, never more.
  JumpLinkParams sparse;
  sparse.link_spacing = 30.0f;
  Vector<JumpLink> fewer;
  REQUIRE(world.find(TileCoord{0, 0}, fewer, nullptr, sparse) == Status::Ok);
  CHECK(fewer.size() < links.size());
  CHECK(fewer.size() >= 2);
}

TEST_CASE("nav: tiles built in any order on any worker count give the same list") {
  const Soup soup = four_tile_scene();
  const u32 forward[4] = {0, 1, 2, 3};
  const u32 backward[4] = {3, 2, 1, 0};
  const u32 shuffled[4] = {2, 0, 3, 1};

  World reference_world;
  const Vector<JumpLink> reference = four_tiles_links(reference_world, soup, 1, forward);
  REQUIRE(reference.size() > 0);
  CHECK(reference.size() == 14);  // pinned on Linux (GCC 13, Clang 18); owed from MSVC
  // What a second toolchain is compared by: the whole list, in centimetres.
  MESSAGE("jump link list: " << reference.size() << " links, hash " << list_hash(reference));

  u32 drops = 0;
  u32 cross_tile = 0;
  for (const JumpLink& link : reference) {
    if (link.kind == JumpLinkKind::Drop) ++drops;
    if (link.start_tile != link.end_tile) ++cross_tile;
  }
  CHECK(drops > 0);
  CHECK(drops < reference.size());
  CHECK(cross_tile > 0);  // the gap on the border at x = 32

  for (const u32 workers : {1u, 2u, 4u}) {
    for (const u32* order : {forward, backward, shuffled}) {
      World world;
      const Vector<JumpLink> list = four_tiles_links(world, soup, workers, order);
      REQUIRE(list.size() == reference.size());
      bool same = true;
      for (u32 i = 0; i < list.size(); ++i)
        same = same && list[i] == reference[i];
      CHECK(same);
    }
  }

  // Nor does the order the tiles are handed to one call matter.
  Vector<JumpLinkTile> list = reference_world.around(TileCoord{0, 0});
  Vector<JumpLink> forwards;
  REQUIRE(find_jump_links(JumpLinkParams{}, TileCoord{0, 0},
                          std::span<const JumpLinkTile>(list.data(), list.size()),
                          forwards) == Status::Ok);
  std::swap(list[0], list[3]);
  std::swap(list[1], list[2]);
  Vector<JumpLink> reversed;
  REQUIRE(find_jump_links(JumpLinkParams{}, TileCoord{0, 0},
                          std::span<const JumpLinkTile>(list.data(), list.size()),
                          reversed) == Status::Ok);
  REQUIRE(forwards.size() == reversed.size());
  for (u32 i = 0; i < forwards.size(); ++i)
    CHECK(forwards[i] == reversed[i]);
}

TEST_CASE("nav: an arc over a tile whose heights were not handed over is refused") {
  World world;
  const u32 forward[4] = {0, 1, 2, 3};
  four_tiles_links(world, four_tile_scene(), 1, forward);

  Vector<JumpLink> with;
  REQUIRE(world.find(TileCoord{0, 0}, with) == Status::Ok);
  u32 crossing = 0;
  for (const JumpLink& link : with) {
    if (link.end_tile == TileCoord{1, 0}) ++crossing;
  }
  REQUIRE(crossing > 0);

  const Vector<JumpLinkTile> list = world.around(TileCoord{0, 0}, /*with_heights=*/false);
  Vector<JumpLink> without;
  JumpLinkStats stats;
  REQUIRE(find_jump_links(JumpLinkParams{}, TileCoord{0, 0},
                          std::span<const JumpLinkTile>(list.data(), list.size()), without,
                          &stats) == Status::Ok);
  for (const JumpLink& link : without)
    CHECK(link.end_tile == TileCoord{0, 0});  // the neighbour's meshes are there; its air is not
  CHECK(stats.unknown_columns > 0);
  CHECK(without.size() == with.size() - crossing);
}

TEST_CASE("nav: removing or rebuilding a tile takes its links out of the mesh and the graph") {
  World world;
  const Soup soup = four_tile_scene();
  const u32 forward[4] = {0, 1, 2, 3};
  four_tiles_links(world, soup, 1, forward);

  NavMesh mesh;
  REQUIRE(mesh.init(test_mesh_options(world.params)) == Status::Ok);
  RegionGraph graph;
  JumpLinkSet set;
  u32 mirrored = 0;
  for (u32 i = 0; i < 4; ++i) {
    REQUIRE(mesh.add_tile(world.tiles[i]) == Status::Ok);
    graph.set_tile(world.tiles[i]);
  }
  for (u32 i = 0; i < 4; ++i) {
    Vector<JumpLink> links;
    REQUIRE(world.find(k_four[i], links) == Status::Ok);
    const JumpLinkReport report =
        set.add(mesh, &graph, std::span<const JumpLink>(links.data(), links.size()));
    CHECK(report.dropped == 0);
    mirrored += report.mirrored;
  }
  // Tile (1, 0) found the border gap from its own side: the same link, held once.
  CHECK(mirrored > 0);
  const u32 all = set.size();
  REQUIRE(all > 0);
  for (u32 i = 0; i < all; ++i)
    check_on_mesh(mesh, set.link(i));  // across a tile border too, both ends stand on polygons
  CHECK(mesh.off_mesh_link_count() == all);
  const u32 in_graph = graph.link_count();
  CHECK(in_graph > 0);
  CHECK(in_graph < all);  // the drops are one way and stay out of the undirected graph

  // West platform to east platform, across the border gap: a jump, in both tiers.
  const Vec3 west(16.0f, k_top, 15.0f);
  const Vec3 east(48.0f, k_top, 15.0f);
  PathResult result;
  CHECK(path(mesh, west, east, walk_filter(), result) == Status::Ok);
  CHECK(graph.connected(west, east));

  // Tile (1, 0) goes. Its own links and the ones that reached into it go from both, together.
  const TileCoord gone{1, 0};
  const u32 touching = set.count_touching(gone);
  REQUIRE(touching > 0);
  u32 touching_in_graph = 0;
  for (u32 i = 0; i < set.size(); ++i) {
    const JumpLink link = set.link(i);
    if ((link.start_tile == gone || link.end_tile == gone) && link.bidirectional)
      ++touching_in_graph;
  }
  CHECK(set.remove_tile(mesh, &graph, gone) == touching);
  CHECK(set.size() == all - touching);
  CHECK(set.count_touching(gone) == 0);
  CHECK(mesh.off_mesh_link_count() == all - touching);
  CHECK(graph.link_count() == in_graph - touching_in_graph);
  CHECK(mesh.remove_tile(gone));
  graph.remove_tile(gone);
  CHECK(path(mesh, west, east, walk_filter(), result) != Status::Ok);
  CHECK_FALSE(graph.connected(west, east));

  // It is rebuilt. Its old links do not come back by themselves; finding again, here for every
  // tile, puts back exactly what was there.
  REQUIRE(world.build_one(soup, 2, gone) == Status::Ok);
  REQUIRE(mesh.add_tile(world.tiles[2]) == Status::Ok);
  graph.set_tile(world.tiles[2]);
  CHECK(mesh.off_mesh_link_count() == all - touching);  // nothing of the old tile's came back
  for (u32 i = 0; i < 4; ++i) {
    set.remove_tile(mesh, &graph, k_four[i]);
  }
  CHECK(set.size() == 0);
  CHECK(mesh.off_mesh_link_count() == 0);
  CHECK(graph.link_count() == 0);
  for (u32 i = 0; i < 4; ++i) {
    Vector<JumpLink> links;
    REQUIRE(world.find(k_four[i], links) == Status::Ok);
    set.add(mesh, &graph, std::span<const JumpLink>(links.data(), links.size()));
  }
  CHECK(set.size() == all);
  CHECK(mesh.off_mesh_link_count() == all);
  CHECK(graph.link_count() == in_graph);
  CHECK(path(mesh, west, east, walk_filter(), result) == Status::Ok);
  CHECK(graph.connected(west, east));
}

TEST_CASE("nav: the mesh's link cap is reached and reported, and the list's tail is dropped") {
  Soup soup;
  add_floor(soup, -4.0f, -4.0f, 68.0f, 68.0f, 0.0f, 18);
  add_block(soup, Vec3(-4.0f, 0.0f, -4.0f), Vec3(32.0f, 1.6f, 68.0f));
  const World world = one_tile(soup);
  Vector<JumpLink> links;
  REQUIRE(world.find(TileCoord{0, 0}, links) == Status::Ok);
  REQUIRE(links.size() == 8);

  NavMeshOptions options = test_mesh_options(world.params);
  options.max_off_mesh_links = 4;
  NavMesh mesh;
  REQUIRE(mesh.init(options) == Status::Ok);
  REQUIRE(mesh.add_tile(world.tiles[0]) == Status::Ok);

  JumpLinkSet set;
  const JumpLinkReport report =
      set.add(mesh, nullptr, std::span<const JumpLink>(links.data(), links.size()));
  CHECK(report.cap_reached);
  CHECK(report.added == 4);
  CHECK(report.dropped == 4);
  CHECK(mesh.off_mesh_link_count() == 4);
  // The first four of the list are the ones kept: the tail is what was lost.
  REQUIRE(set.size() == 4);
  for (u32 i = 0; i < 4; ++i)
    CHECK(set.link(i) == links[i]);

  // A second list against a full mesh is dropped whole, and nothing held is displaced.
  const JumpLinkReport again =
      set.add(mesh, nullptr, std::span<const JumpLink>(links.data() + 4, 4));
  CHECK(again.cap_reached);
  CHECK(again.added == 0);
  CHECK(again.dropped == 4);
  CHECK(set.size() == 4);
}

TEST_CASE("nav: jump link parameters and inputs that cannot be used are refused") {
  CHECK(validate(JumpLinkParams{}));
  CHECK(jump_reach(JumpLinkParams{}) == doctest::Approx(4.077f).epsilon(0.001));
  JumpLinkParams bad;
  bad.gravity = 0.0f;
  CHECK_FALSE(validate(bad));
  bad = JumpLinkParams{};
  bad.max_jump_distance = -1.0f;
  CHECK_FALSE(validate(bad));
  bad = JumpLinkParams{};
  bad.sample_step = 0.0f;
  CHECK_FALSE(validate(bad));

  const World world = one_tile(two_platforms(1.0f));
  Vector<JumpLink> links;
  CHECK(world.find(TileCoord{0, 0}, links, nullptr, bad) == Status::InvalidArgument);
  CHECK(world.find(TileCoord{3, 3}, links) == Status::NotFound);

  // Numbers the search could not count: refused, never cut short.
  JumpLinkParams fine;
  fine.sample_step = 1.0e-6f;
  CHECK_FALSE(validate(fine));
  JumpLinkParams sparse;
  sparse.link_spacing = 1.0e30f;
  CHECK_FALSE(validate(sparse));
  JumpLinkParams endless;
  endless.gravity = 1.0e-3f;  // the least `validate` takes: 8,000 s in the air
  endless.run_speed = 900.0f;
  CHECK(validate(endless));
  CHECK(world.find(TileCoord{0, 0}, links, nullptr, endless) == Status::InvalidArgument);
  // Nor a flight whose height is no finite number, which would meet nothing. A limit on the air
  // keeps the search short here, so the reach is not what refuses it.
  JumpLinkParams boundless;
  boundless.jump_speed = 1.0e30f;
  boundless.max_jump_distance = 1.2f;
  CHECK_FALSE(validate(boundless));
  JumpLinkParams weightless;
  weightless.gravity = 1.0e-30f;
  weightless.max_jump_distance = 1.2f;
  CHECK_FALSE(validate(weightless));
  // No field takes a negative or a value that is not a number.
  for (f32 JumpLinkParams::*field :
       {&JumpLinkParams::jump_speed, &JumpLinkParams::gravity, &JumpLinkParams::run_speed,
        &JumpLinkParams::max_jump_distance, &JumpLinkParams::max_drop_height,
        &JumpLinkParams::drop_reach, &JumpLinkParams::sample_step,
        &JumpLinkParams::link_spacing}) {
    JumpLinkParams odd;
    odd.*field = -1.0f;
    CHECK_FALSE(validate(odd));
    odd.*field = std::numeric_limits<f32>::quiet_NaN();
    CHECK_FALSE(validate(odd));
  }

  // The start tile has to bring its own heights.
  JumpLinkTile bare;
  bare.mesh = &world.tiles[0];
  CHECK(find_jump_links(JumpLinkParams{}, TileCoord{0, 0}, std::span<const JumpLinkTile>(&bare, 1),
                        links) == Status::InvalidArgument);
  // And a coordinate may be named once.
  const JumpLinkTile twice[2] = {{&world.tiles[0], &world.heights[0]},
                                 {&world.tiles[0], &world.heights[0]}};
  CHECK(find_jump_links(JumpLinkParams{}, TileCoord{0, 0}, std::span<const JumpLinkTile>(twice, 2),
                        links) == Status::InvalidArgument);
}
