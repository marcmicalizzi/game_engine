// Which groups the loose-island rule takes for a crown's loose cards (geometry.md, "Loose cards are
// left alone"; roadmap G355), each threshold held from both sides. A group so taken may pass its
// source's box, and every other is held inside it, so the count of vertices outside says which the
// builder read. No device.
//
// **The fixtures.** Flat cards 4 m on a side in a box of 6, each facing along x, y or z and lying
// against the box's low sides or, turned through its centre, against its high ones, so that a card
// grown about its own centre leaves the box and one moved back in has the room: a pairing of equals
// makes it 4 sqrt(2) = 5.66 m. Every coordinate is a whole number of 16ths, so the same float on
// every toolchain, and no two cards share a position. All the cards are one group of the finest
// level and the level above it is one cluster, which ends the build (`build_once`).
#include <domain/geometry/cluster_lod.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <span>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

constexpr f32 k_box = 6.0f;

struct Cards {
  Vector<Vec3> positions;
  Vector<u32> indices;
  u32 facing_count[3] = {0, 0, 0};

  // One card facing along `facing`, a fan about its outline's first corner. The outline is read
  // along the other two axes and, last, along `facing` itself, from the card's own plane.
  void card(u32 facing, std::span<const Vec3> outline) {
    const u32 first = positions.size();
    const u32 k = facing_count[facing]++;
    // An odd number of 16ths, which no corner in the plane has: 3 to 93, so 16 cards a facing.
    const f32 plane = static_cast<f32>(3 + 6 * k) / 16.0f;
    for (const Vec3& at : outline) {
      f32 p[3];
      p[facing] = plane + at.z;
      p[(facing + 1) % 3] = at.x;
      p[(facing + 2) % 3] = at.y;
      if (k % 2 != 0)
        for (f32& along : p)
          along = k_box - along;
      positions.push_back(Vec3{p[0], p[1], p[2]});
    }
    const u32 corners = static_cast<u32>(outline.size());
    for (u32 i = 1; i + 1 < corners; ++i)
      for (const u32 v : {0u, i, i + 1})
        indices.push_back(first + v);
  }
};

constexpr Vec3 k_square[4] = {
    {0.0f, 0.0f, 0.0f}, {4.0f, 0.0f, 0.0f}, {4.0f, 4.0f, 0.0f}, {0.0f, 4.0f, 0.0f}};

// `x`, `y` and `z` cards facing along each axis.
Cards make_cards(u32 x, u32 y, u32 z, std::span<const Vec3> outline = k_square) {
  Cards out;
  const u32 count[3] = {x, y, z};
  for (u32 facing = 0; facing < 3; ++facing)
    for (u32 i = 0; i < count[facing]; ++i)
      out.card(facing, outline);
  return out;
}

void build(const Cards& cards, const ClusterLodOptions& asked, const AttributeSource& attributes,
           ClusterLodMesh& lod) {
  std::string error;
  REQUIRE_MESSAGE(build_cluster_lod(cards.positions, cards.indices, imported_lod_options(asked),
                                    lod, &error, attributes),
                  error);
  CHECK_MESSAGE(validate_cluster_lod(lod, cards.indices, &error), error);
  const AggregateStats& a = lod.aggregate;
  MESSAGE(lod.level_cluster_counts.size()
          << " levels, " << a.groups << " groups, " << a.by_islands << " by islands, " << a.regular
          << " regular, " << a.sloppy << " sloppy; " << a.islands_removed << " cards removed, "
          << a.islands_grown << " grown, " << a.islands_restored << " grown back, " << a.pairs_left
          << " pairs left; " << a.vertices_outside << " vertices outside, the farthest "
          << a.farthest_outside << " m");
}

// Built with the premise held: one group and one level above it.
ClusterLodMesh build_once(const Cards& cards, u32 max_vertices,
                          const AttributeSource& attributes = {}) {
  ClusterLodOptions options;
  options.max_vertices = max_vertices;
  ClusterLodMesh lod;
  build(cards, options, attributes, lod);
  REQUIRE(lod.aggregate.groups == 1);
  REQUIRE(lod.level_cluster_counts.size() == 2);
  return lod;
}

// A group paired once, `grown` of its cards grown: whether it was left out of the box.
bool left_alone(const Cards& cards, u32 max_vertices, u32 grown,
                const AttributeSource& attributes = {}) {
  const ClusterLodMesh lod = build_once(cards, max_vertices, attributes);
  REQUIRE(lod.aggregate.by_islands == 1);
  REQUIRE(lod.aggregate.islands_grown == grown);
  REQUIRE(lod.aggregate.pairs_left == 0);
  return measure_lod_reach(lod).vertices > 0;
}

}  // namespace

TEST_CASE("loose cards: eight that face every way are left alone and seven are not") {
  CHECK(left_alone(make_cards(3, 3, 2), 24, 4));
  CHECK_FALSE(left_alone(make_cards(3, 2, 2), 24, 3));
}

TEST_CASE("loose cards: a card with a corner that may not move is not a loose one") {
  // Nine cards, of which the other eight are enough by themselves: what the locked one changes is
  // that the group is no longer loose cards and nothing else. It is in no pair, so four are made.
  const Cards cards = make_cards(3, 3, 3);
  CHECK(left_alone(cards, 24, 4));
  Vector<u8> locked(cards.positions.size(), u8{0});
  locked[0] = 1;
  AttributeSource attributes;
  attributes.locked = std::span<const u8>(locked.data(), locked.size());
  CHECK_FALSE(left_alone(cards, 24, 4, attributes));
}

TEST_CASE("loose cards: the facings fill a volume from a quarter on") {
  // Equal cards along the three axes: 27 times the determinant is 27 a b c / 24^3 for a, b and c of
  // them, 0.2539 for 13, 10 and 1 and 0.2461 for 14, 9 and 1. One card turned is between them.
  CHECK(left_alone(make_cards(13, 10, 1), 64, 12));
  CHECK_FALSE(left_alone(make_cards(14, 9, 1), 64, 12));
}

TEST_CASE("loose cards: a card may be folded by just under 45 degrees and no more") {
  // Two equal halves about a hinge 4 m long, one of them 29/16 m deep in the card's plane and the
  // other as deep and turned out of it, by the right triangle of 20, 21 and 29: a cosine of 21/29,
  // 43.6 degrees and a flatness of 0.762, or of 20/29, 46.4 degrees and 0.738.
  for (const bool under : {true, false}) {
    CAPTURE(under);
    const f32 in = under ? 21.0f / 16.0f : 20.0f / 16.0f;
    const f32 out = under ? 20.0f / 16.0f : 21.0f / 16.0f;
    const Vec3 folded[4] = {
        {0.0f, in, 0.0f}, {2.0f, 0.0f, out}, {4.0f, in, 0.0f}, {2.0f, in + 29.0f / 16.0f, 0.0f}};
    CHECK(left_alone(make_cards(8, 8, 8, folded), 64, 12) == under);
  }
}

TEST_CASE("loose cards: what a regular level gives back to them is held to no box either") {
  // Nine quarters of a disc, the right angle in the box's own corner. The regular simplifier
  // halves their triangles by taking corners off the round side, for a few hundredths of the area,
  // so its result is kept and every card is grown back to what it had, which moves its right angle
  // out. No pair is made. Facing every way the cards pass the box by it; five and four that face
  // along two axes have no volume of facings, and are held.
  constexpr Vec3 k_quarter[11] = {
      {0.0f, 0.0f, 0.0f},     {3.75f, 0.0f, 0.0f},  {3.75f, 0.75f, 0.0f}, {3.625f, 1.375f, 0.0f},
      {3.375f, 2.0f, 0.0f},   {3.0f, 2.5f, 0.0f},   {2.5f, 3.0f, 0.0f},   {2.0f, 3.375f, 0.0f},
      {1.375f, 3.625f, 0.0f}, {0.75f, 3.75f, 0.0f}, {0.0f, 3.75f, 0.0f}};
  for (const bool every_way : {true, false}) {
    CAPTURE(every_way);
    const Cards cards = every_way ? make_cards(3, 3, 3, k_quarter) : make_cards(5, 4, 0, k_quarter);
    const ClusterLodMesh lod = build_once(cards, 72);
    REQUIRE(lod.aggregate.regular == 1);
    REQUIRE(lod.aggregate.islands_restored == 9);
    CHECK((measure_lod_reach(lod).vertices > 0) == every_way);
  }
}

TEST_CASE("loose cards: a closed part a level has opened is not a card") {
  // Three cards that span the whole box facing along each axis, and beside them two closed plates
  // of the same outline, a 64th of a metre thick, whose two faces are wound alike
  // (`closed_parts_tests.cpp` has why such a plate opens; its charts are there for the regular
  // simplifier, which moves no corner where two meet). At the finest level nothing has room, so
  // every pair is left, and the sloppy simplifier brings each plate down to a sheet of two
  // triangles, which differs from a card in nothing but what it stands for. The next level tells
  // them apart by that alone: with the closed parts bounded the group is not loose cards and its
  // cards are held to the box, and in a build that is not asked no part is known for a closed one
  // and the same group is let out.
  //
  // The numbers are the sloppy simplifier's. It counts a plate's two faces until it drops one, so
  // it sees 42 triangles at any grid that parts the planes, against a target of 45, and 8 more for
  // each plate a grid parts the faces of: it ends at a fine grid with every plate a sheet. At the
  // target exactly it would stop at the first coarse grid, where cards run together.
  constexpr Vec2 k_whole[4] = {{0.0f, 0.0f}, {6.0f, 0.0f}, {6.0f, 6.0f}, {0.0f, 6.0f}};
  constexpr u32 k_plate = 16;  // vertices
  constexpr f32 k_thick = 1.0f / 64.0f;
  Vector<Vec3> positions;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  // A corner of the outline, on a plane of its own facing along `facing`.
  const auto corner = [&](u32 facing, f32 plane, Vec2 at, Vec2 uv) {
    f32 p[3];
    p[facing] = plane;
    p[(facing + 1) % 3] = at.x;
    p[(facing + 2) % 3] = at.y;
    positions.push_back(Vec3{p[0], p[1], p[2]});
    uvs.push_back(uv);
  };
  const auto quad = [&](u32 a, u32 b, u32 c, u32 d) {
    for (const u32 v : {a, b, c, a, c, d})
      indices.push_back(v);
  };
  for (u32 facing = 0; facing < 3; ++facing) {
    for (const f32 plane : {3.5f, 4.5f}) {
      const u32 first = positions.size();
      for (u32 ring = 0; ring < 4; ++ring) {  // the lower face, the upper, the rim's two edges
        for (u32 k = 0; k < 4; ++k) {
          const Vec2 at = k_whole[k];
          const f32 r = static_cast<f32>(ring);
          corner(facing, ring % 2 == 0 ? plane : plane + k_thick, at,
                 ring < 2 ? Vec2{(at.x + 8.0f * r) / 16.0f, at.y / 16.0f}
                          : Vec2{static_cast<f32>(k) / 16.0f, r / 4.0f});
        }
      }
      quad(first, first + 1, first + 2, first + 3);
      quad(first + 4, first + 5, first + 6, first + 7);
      for (u32 k = 0; k < 4; ++k) {
        const u32 next = (k + 1) % 4;
        quad(first + 8 + k, first + 8 + next, first + 12 + next, first + 12 + k);
      }
    }
  }
  const u32 plates = positions.size() / k_plate;
  for (u32 facing = 0; facing < 3; ++facing) {
    for (const f32 plane : {0.5f, 1.5f, 5.5f}) {
      const u32 first = positions.size();
      for (const Vec2 at : k_whole)
        corner(facing, plane, at, Vec2{at.x / 16.0f, at.y / 16.0f});
      quad(first, first + 1, first + 2, first + 3);
    }
  }
  AttributeSource attributes;
  attributes.uvs = std::span<const Vec2>(uvs.data(), uvs.size());
  for (const bool bounded : {true, false}) {
    CAPTURE(bounded);
    ClusterLodOptions asked;
    asked.max_vertices = 24;
    asked.bound_closed_parts = bounded;
    ClusterLodMesh lod;
    std::string error;
    REQUIRE_MESSAGE(build_cluster_lod(positions, indices, imported_lod_options(asked), lod, &error,
                                      attributes),
                    error);
    CHECK_MESSAGE(validate_cluster_lod(lod, indices, &error), error);
    REQUIRE(lod.level_cluster_counts.size() > 2);
    REQUIRE(lod.aggregate.sloppy > 0);

    // What the first level draws of each part and in how many groups, and what the second has
    // outside the box.
    Vector<u32> drawn(plates + 9, 0u);
    u32 group = ~0u, groups = 0, outside = 0;
    for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
      const ClusterDesc& desc = lod.mesh.clusters[c];
      const u32 level = lod.lod[c].level;
      if (level == 1 && lod.lod[c].group != group) {
        group = lod.lod[c].group;
        ++groups;
      }
      for (u32 t = desc.triangle_offset;
           level == 1 && t < desc.triangle_offset + desc.triangle_count; ++t) {
        const u32 v = lod.mesh.vertex_source[desc.vertex_offset +
                                             ClusterMesh::unpack(lod.mesh.triangles[t], 0)];
        const u32 cards = plates * k_plate;
        ++drawn[v < cards ? v / k_plate : plates + (v - cards) / 4];
      }
      for (u32 v = desc.vertex_offset;
           level == 2 && v < desc.vertex_offset + desc.vertex_count; ++v) {
        const Vec3 p = lod.mesh.vertices[v];
        outside += std::min({p.x, p.y, p.z}) < 0.0f || std::max({p.x, p.y, p.z}) > 6.0f ? 1u : 0u;
      }
    }
    MESSAGE(lod.level_cluster_counts.size()
            << " levels, " << lod.aggregate.by_islands << " groups by islands, "
            << lod.aggregate.regular << " regular, " << lod.aggregate.sloppy << " sloppy; "
            << groups << " groups at the first level, " << outside
            << " vertices of the second outside");
    // The premise: one group of fifteen sheets of two triangles, six of them opened plates.
    REQUIRE(groups == 1);
    for (const u32 triangles : drawn)
      REQUIRE(triangles == 2);
    CHECK((outside > 0) == !bounded);
  }
}

TEST_CASE("loose cards: a closed part beside cards that left the box does not follow them") {
  // The closed parts bounded (geometry.md, "A closed part stays inside its group's box").
  // Thirty-two cards as above, and far along x as many tetrahedra 3 m across that stand on the
  // box's floor or hang from its ceiling. Clusters of eight vertices, so the finest level is two
  // groups: the cards are let out of theirs, below the floor and over the ceiling. The next level
  // is one group, whose own box is then larger than the source's, and a tetrahedron at the floor
  // grown inside that one alone would go through it.
  Cards parts = make_cards(11, 11, 10);
  const u32 cards = parts.positions.size();
  for (u32 i = 0; i < 32; ++i) {
    const u32 column = i / 4, row = i % 4;
    const Vec3 c{21.5f + 3.25f * static_cast<f32>(column), (column + row) % 2 == 0 ? 1.5f : 4.5f,
                 1.5f + 3.25f * static_cast<f32>(row)};
    const u32 first = parts.positions.size();
    parts.positions.push_back(Vec3{c.x + 1.5f, c.y + 1.5f, c.z + 1.5f});
    parts.positions.push_back(Vec3{c.x + 1.5f, c.y - 1.5f, c.z - 1.5f});
    parts.positions.push_back(Vec3{c.x - 1.5f, c.y + 1.5f, c.z - 1.5f});
    parts.positions.push_back(Vec3{c.x - 1.5f, c.y - 1.5f, c.z + 1.5f});
    for (const u32 v : {1u, 3u, 2u, 0u, 2u, 3u, 0u, 3u, 1u, 0u, 1u, 2u})
      parts.indices.push_back(first + v);
  }
  ClusterLodOptions options;
  options.max_vertices = 8;
  options.bound_closed_parts = true;
  ClusterLodMesh lod;
  build(parts, options, {}, lod);
  REQUIRE(lod.aggregate.closed_parts == 32);
  REQUIRE(lod.aggregate.open_parts == 32);

  Vec3 lo = parts.positions[0], hi = lo;
  for (const Vec3& p : parts.positions) {
    lo = Vec3{std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = Vec3{std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  // Of each group of the first level: whether it draws a card that is outside, and a closed part.
  Vector<u8> let_out(lod.group_count, u8{0}), holds_closed(lod.group_count, u8{0});
  u32 closed_outside = 0;
  for (u32 c = 0; c < lod.mesh.clusters.size(); ++c) {
    const ClusterDesc& desc = lod.mesh.clusters[c];
    for (u32 v = desc.vertex_offset; v < desc.vertex_offset + desc.vertex_count; ++v) {
      const Vec3 p = lod.mesh.vertices[v];
      const bool outside =
          p.x < lo.x || p.y < lo.y || p.z < lo.z || p.x > hi.x || p.y > hi.y || p.z > hi.z;
      const bool closed = lod.mesh.vertex_source[v] >= cards;
      if (closed && outside) ++closed_outside;
      if (lod.lod[c].level != 1) continue;
      if (closed) holds_closed[lod.lod[c].group] = 1;
      if (!closed && outside) let_out[lod.lod[c].group] = 1;
    }
  }
  u32 mixed = 0;
  for (u32 g = 0; g < lod.group_count; ++g)
    mixed += let_out[g] != 0 && holds_closed[g] != 0 ? 1u : 0u;
  MESSAGE(mixed << " groups hold both, " << lod.aggregate.closed_grown << " closed parts grown, "
                << closed_outside << " of their vertices outside");
  // The premise: such a group is there, and closed parts were grown past the first level's sixteen.
  REQUIRE(mixed > 0);
  REQUIRE(lod.aggregate.closed_grown > 16);
  CHECK(closed_outside == 0);
}
