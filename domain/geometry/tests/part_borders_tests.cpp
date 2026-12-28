// The borders the parts of one mesh share are held at every level (geometry.md, "Part borders:
// locked where two parts meet"; roadmap G346). Each part of an import is simplified on its own and
// drawn at a level of its own, so what is checked is not that a level is right but that any level
// of one part meets any level of the next. CPU only.
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/part_borders.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <part_border_wall.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::geometry;

namespace {

// ---- hand-made parts: what is on a shared border -----------------------------------------------

struct Soup {
  Vector<Vec3> positions;
  Vector<u32> indices;
  Vector<PartBorderRange> parts;

  void part(bool excluded = false) {
    parts.push_back(PartBorderRange{indices.size(), 0, excluded});
  }
  void triangle(u32 a, u32 b, u32 c) {
    for (const u32 v : {a, b, c})
      indices.push_back(v);
    parts.back().index_count += 3;
  }
  // Four vertices of its own, so two quads that meet share positions and never an index.
  void quad(Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    const u32 first = positions.size();
    for (const Vec3& p : {a, b, c, d})
      positions.push_back(p);
    triangle(first, first + 1, first + 2);
    triangle(first, first + 2, first + 3);
  }
  // A quad of the plane z = 0.
  void flat(f32 x0, f32 y0, f32 x1, f32 y1) {
    quad(Vec3{x0, y0, 0.0f}, Vec3{x1, y0, 0.0f}, Vec3{x1, y1, 0.0f}, Vec3{x0, y1, 0.0f});
  }
  // A closed unit cube with its low corner at (x, 0, 0), a quad a face.
  void cube(f32 x) {
    const f32 r = x + 1.0f;
    quad(Vec3{x, 0, 1}, Vec3{r, 0, 1}, Vec3{r, 1, 1}, Vec3{x, 1, 1});
    quad(Vec3{r, 0, 0}, Vec3{x, 0, 0}, Vec3{x, 1, 0}, Vec3{r, 1, 0});
    quad(Vec3{r, 0, 1}, Vec3{r, 0, 0}, Vec3{r, 1, 0}, Vec3{r, 1, 1});
    quad(Vec3{x, 0, 0}, Vec3{x, 0, 1}, Vec3{x, 1, 1}, Vec3{x, 1, 0});
    quad(Vec3{x, 1, 1}, Vec3{r, 1, 1}, Vec3{r, 1, 0}, Vec3{x, 1, 0});
    quad(Vec3{x, 0, 0}, Vec3{r, 0, 0}, Vec3{r, 0, 1}, Vec3{x, 0, 1});
  }
  PartBorderStats lock(Vector<u8>& locked) const {
    PartBorderStats stats;
    lock_part_borders(positions, indices, parts, locked, stats);
    return stats;
  }
};

bool at(Vec3 p, f32 x, f32 y) { return p.x == x && p.y == y; }

// ---- the wall, built as an import is -----------------------------------------------------------

// `not_an_import`: the shared borders locked, and not said to be an import's, as a generator's are.
// `shared_and_open`: the open borders held beside them, as a file asks (G348).
enum class Locks { none, shared, shared_and_open, not_an_import, last_copy };

struct Built {
  ClusterLodMesh mesh;
  Vector<u32> part_of_cluster;
  Vector<ClusterLodMesh> parts;
  PartBorderStats stats;
};

Built build_wall(const test::PartBorderWall& wall, Locks locks) {
  Built out;
  Vector<PartBorderRange> ranges;
  for (const test::PartBorderWallPart& part : wall.parts)
    ranges.push_back(PartBorderRange{part.first_index, part.index_count, false,
                                     locks == Locks::shared_and_open});
  Vector<u8> locked;
  if (locks != Locks::none)
    lock_part_borders(wall.positions, wall.indices, ranges, locked, out.stats);
  OpenBorderStats open;
  lock_open_borders(wall.positions, wall.indices, ranges, locked, open);
  if (locks == Locks::last_copy) {
    Vector<u32> position_of;
    const u32 distinct = position_weld_ids(wall.positions, position_of);
    Vector<u8> seen(distinct, u8{0});
    for (u32 v = locked.size(); v-- > 0;) {
      if (seen[position_of[v]] != 0) locked[v] = 0;
      seen[position_of[v]] = 1;
    }
  }
  AttributeSource attributes;
  attributes.uvs = std::span<const Vec2>(wall.uvs.data(), wall.uvs.size());
  attributes.locked = std::span<const u8>(locked.data(), locked.size());
  attributes.locked_by_import = !locked.empty() && locks != Locks::not_an_import;
  const ClusterLodOptions options = imported_lod_options(ClusterLodOptions{});
  std::string error;
  for (const PartBorderRange& range : ranges) {
    ClusterLodMesh part;
    REQUIRE_MESSAGE(build_cluster_lod(wall.positions,
                                      std::span<const u32>(wall.indices.data() + range.first_index,
                                                           range.index_count),
                                      options, part, &error, attributes),
                    error);
    out.parts.push_back(std::move(part));
  }
  REQUIRE_MESSAGE(merge_cluster_lod(out.parts, out.mesh, &out.part_of_cluster, &error), error);
  return out;
}

test::PartBorderReport check(const test::PartBorderWall& wall, Locks locks) {
  const Built built = build_wall(wall, locks);
  return test::check_part_borders(built.mesh, built.part_of_cluster, wall.parts.size());
}

template <typename T>
bool same_bytes(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), usize{a.size()} * sizeof(T)) == 0);
}

bool same_mesh(const ClusterLodMesh& a, const ClusterLodMesh& b) {
  return same_bytes(a.mesh.clusters, b.mesh.clusters) && same_bytes(a.lod, b.lod) &&
         same_bytes(a.mesh.vertices, b.mesh.vertices) &&
         same_bytes(a.mesh.triangles, b.mesh.triangles) &&
         same_bytes(a.mesh.vertex_source, b.mesh.vertex_source) &&
         same_bytes(a.mesh.quantized, b.mesh.quantized) &&
         same_bytes(a.level_cluster_counts, b.level_cluster_counts);
}

}  // namespace

TEST_CASE("part borders: a position two parts end an open edge at is locked, every copy of it") {
  Soup soup;
  soup.part();
  soup.flat(0, 0, 1, 1);
  soup.part();
  soup.flat(1, 0, 2, 1);
  Vector<u8> locked;
  const PartBorderStats stats = soup.lock(locked);
  CHECK(stats.positions == 2);
  CHECK(stats.vertices == 4);  // each part's own two
  REQUIRE(locked.size() == soup.positions.size());
  for (u32 v = 0; v < locked.size(); ++v)
    CHECK((locked[v] != 0) == (soup.positions[v].x == 1.0f));

  // A triangle with no area and one naming a vertex that is not there take no part.
  soup.triangle(0, 0, 1);
  soup.triangle(0, 1, 999);
  CHECK(soup.lock(locked).positions == 2);
}

TEST_CASE("part borders: nothing is locked where no two parts share a border") {
  Vector<u8> locked;
  {
    Soup one;  // two pieces of one part that meet
    one.part();
    one.flat(0, 0, 1, 1);
    one.flat(1, 0, 2, 1);
    CHECK(one.lock(locked).positions == 0);
    CHECK(locked.empty());
  }
  {
    Soup apart;
    apart.part();
    apart.flat(0, 0, 1, 1);
    apart.part();
    apart.flat(3, 0, 4, 1);
    CHECK(apart.lock(locked).positions == 0);
    CHECK(locked.empty());
  }
  {
    Soup solids;  // two closed cubes with a face against a face: no edge of either is open
    solids.part();
    solids.cube(0.0f);
    solids.part();
    solids.cube(1.0f);
    CHECK(solids.lock(locked).positions == 0);
    CHECK(locked.empty());
  }
  {
    Soup cards;  // an alpha-tested card on the edge of an opaque part
    cards.part();
    cards.flat(0, 0, 1, 1);
    cards.part(true);
    cards.flat(1, 0, 2, 1);
    CHECK(cards.lock(locked).positions == 0);
    CHECK(locked.empty());
    cards.parts[1].excluded = false;
    CHECK(cards.lock(locked).positions == 2);
  }
}

TEST_CASE("part borders: a border met by a longer edge is locked at the ends the two share") {
  Soup soup;
  soup.part();
  soup.flat(0, 0, 1, 1);
  soup.flat(0, 1, 1, 2);
  soup.part();
  soup.flat(1, 0, 2, 2);
  Vector<u8> locked;
  CHECK(soup.lock(locked).positions == 2);
  REQUIRE(locked.size() == soup.positions.size());
  for (u32 v = 0; v < locked.size(); ++v) {
    const Vec3 p = soup.positions[v];
    CHECK((locked[v] != 0) == (at(p, 1, 0) || at(p, 1, 2)));  // and not (1, 1), the first's alone
  }

  // Positions a rounding apart are two borders side by side, not one.
  Soup hair;
  hair.part();
  hair.flat(0, 0, 1, 1);
  hair.part();
  hair.flat(std::nextafter(1.0f, 2.0f), 0, 2, 1);
  CHECK(hair.lock(locked).positions == 0);
}

TEST_CASE("part borders: any level of one part meets any level of the next") {
  struct Case {
    const char* name;
    u32 materials;
    bool stepped;
    bool split;
  };
  const Case cases[] = {{"two materials, a straight border", 2, false, false},
                        {"two materials, a stepped border", 2, true, false},
                        {"two materials, a stepped border, vertices of their own", 2, true, true},
                        {"three materials, meeting at points", 3, true, false},
                        {"three materials, vertices of their own", 3, true, true}};
  for (const Case& c : cases) {
    CAPTURE(std::string(c.name));
    test::PartBorderWallOptions options;
    options.materials = c.materials;
    options.stepped = c.stepped;
    options.split = c.split;
    const test::PartBorderWall wall = test::make_part_border_wall(options);
    const test::PartBorderReport held = check(wall, Locks::shared);
    MESSAGE(std::string(c.name) << ": " << held.edges << " border edges, " << held.cuts << " cuts, "
                                << held.groups << " groups, " << held.levels << " levels");
    REQUIRE(held.edges > 0);
    REQUIRE(held.edges % 2 == 0);  // every edge and its twin
    REQUIRE(held.levels >= (c.materials == 2 ? 4u : 2u));
    CHECK(held.cuts_short == 0);
    CHECK(held.groups_short == 0);

    // The same wall as it was built before the rule, which the check has to refuse.
    const test::PartBorderReport before = check(wall, Locks::none);
    CHECK(before.edges == held.edges);
    CHECK(before.cuts_short > 0);
    CHECK(before.groups_short > 0);
  }
}

// The last copy, which is the second part's: the builder does carry a lock from the first vertex at
// a position to the rest (clusterlod's `lockBoundary` reads it back as the position's), so locking
// the first copy alone holds both parts here, and a rule that leant on that would hold a border or
// not by the order the exporter wrote its vertices in.
TEST_CASE("part borders: a lock on a later copy of a vertex alone does not hold the first") {
  test::PartBorderWallOptions options;
  options.stepped = true;
  options.split = true;
  const test::PartBorderReport one = check(test::make_part_border_wall(options), Locks::last_copy);
  REQUIRE(one.edges > 0);
  CHECK(one.cuts_short > 0);
}

// ---- a closed solid: no crack inside a part either ---------------------------------------------

// What the check above cannot see, because it compares the edges two parts share. A group the
// simplifier cannot thin is drawn at every coarser level, and nothing but `locked_by_import` holds
// its neighbours in the same part to the border they share with it: built without that, this slab
// is open at a few of its cuts (geometry.md, "Part borders: locked where two parts meet").
TEST_CASE("part borders: a closed solid in three materials is closed at every cut") {
  const auto slab_at = [](u32 strip, Locks locks) {
    const test::PartBorderWall slab = test::make_closed_slab(4 - strip, strip);
    const Built built = build_wall(slab, locks);
    const test::ClosedReport report =
        test::check_closed(built.mesh, built.part_of_cluster, slab.parts.size());
    const std::string how = locks == Locks::none            ? ", not held: "
                            : locks == Locks::not_an_import ? ", held but for finished groups: "
                            : locks == Locks::shared        ? ", held: "
                                                            : ", held, open borders too: ";
    MESSAGE("strips of " << strip << how << report.cuts_open << " of " << report.cuts
                         << " cuts open (" << report.edges_open << " edges), "
                         << report.terminal_below << " clusters terminal below the top");
    return report;
  };
  for (const u32 strip : {1u, 2u}) {
    CAPTURE(strip);
    const test::ClosedReport held = slab_at(strip, Locks::shared);
    REQUIRE(held.fewest_leaves > 16);
    REQUIRE(held.terminal_below > 0);
    CHECK(held.cuts_open == 0);
    // Asked to hold its open borders as well it has none, and is as closed.
    CHECK(slab_at(strip, Locks::shared_and_open).cuts_open == 0);
    // The borders held and the finished groups not: this slab has the fault the word mends. The
    // count of terminal clusters does not say so, being the same either way.
    CHECK(slab_at(strip, Locks::not_an_import).cuts_open > 0);
  }
  // The same slab with nothing held, which the check has to refuse.
  CHECK(slab_at(1, Locks::none).cuts_open > 0);
}

// **What the rule leaves alone, stated**: an open border no other part shares. A box with no back
// stands on the wall; its rim is open and meets nothing, so nothing is locked, and the
// loose-island rule and the border's own cost decide what is left of it at each level.
TEST_CASE("part borders: an open border no other part shares is not held") {
  test::PartBorderWallOptions options;
  options.stepped = true;
  options.boxes = true;
  const test::PartBorderWall wall = test::make_part_border_wall(options);
  REQUIRE(wall.parts.size() == 3);
  REQUIRE(wall.parts[2].index_count == test::k_wall_boxes * test::k_wall_box_triangles * 3);
  const Built held = build_wall(wall, Locks::shared);
  const Built before = build_wall(wall, Locks::none);
  test::PartBorderWallOptions bare = options;
  bare.boxes = false;
  CHECK(held.stats.positions ==
        build_wall(test::make_part_border_wall(bare), Locks::shared).stats.positions);
  // Built beside a border that is held, the boxes are the boxes they were.
  const ClusterLodMesh& boxes = held.parts[2];
  CHECK(same_mesh(boxes, before.parts[2]));

  // The rims: the edges of the finest level whose reverse no triangle draws, four a box.
  std::vector<std::vector<u32>> levels(boxes.level_cluster_counts.size());
  for (u32 c = 0; c < boxes.lod.size(); ++c)
    levels[boxes.lod[c].level].push_back(c);
  REQUIRE(levels.size() >= 2);
  const std::vector<test::GridEdge> finest = test::grid_edges(boxes.mesh, levels[0]);
  std::vector<test::GridEdge> rims;
  for (const test::GridEdge& edge : finest) {
    if (!std::binary_search(finest.begin(), finest.end(), test::GridEdge{edge.to, edge.from}))
      rims.push_back(edge);
  }
  REQUIRE(rims.size() == usize{test::k_wall_boxes} * 4);
  std::string row;  // a level: its triangles, and the rim edges it still draws
  usize fewest = rims.size();
  for (const std::vector<u32>& level : levels) {
    u32 triangles = 0;
    for (const u32 c : level)
      triangles += boxes.mesh.clusters[c].triangle_count;
    const usize kept = test::edges_drawn(boxes.mesh, level, rims).size();
    fewest = std::min(fewest, kept);
    row += std::to_string(triangles) + ":" + std::to_string(kept) + " ";
  }
  CHECK(fewest < rims.size());
  // Taken on MSVC, 2026-12-28: every rim is gone at the first coarser level. (It read 284, 142, 74,
  // 40 and 20 until G355 held a grown part to its source's box, which leaves other pairs to make.)
  CHECK(row == "1152:256 576:0 288:0 144:0 72:0 36:0 20:0 ");
}
