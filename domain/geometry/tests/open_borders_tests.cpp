// The open borders a file asks for are held at every level (geometry.md, "A module's open borders,
// held when its file asks"; roadmap G348): what an open border of a mesh is, and that two copies of
// one mesh placed end to end meet whichever levels the two are drawn at. CPU only.
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/part_borders.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <open_border_module.h>
#include <string>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::geometry;

namespace {

// ---- hand-made parts: what is open --------------------------------------------------------------

struct Sheets {
  Vector<Vec3> positions;
  Vector<u32> indices;
  Vector<PartBorderRange> parts;

  void part(bool hold_open, bool excluded = false) {
    parts.push_back(PartBorderRange{indices.size(), 0, excluded, hold_open});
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
  // A quad of the plane z = 0, from (x0, y0) to (x1, y1).
  void flat(f32 x0, f32 y0, f32 x1, f32 y1) {
    quad(Vec3{x0, y0, 0.0f}, Vec3{x1, y0, 0.0f}, Vec3{x1, y1, 0.0f}, Vec3{x0, y1, 0.0f});
  }
  OpenBorderStats hold(Vector<u8>& locked) const {
    OpenBorderStats stats;
    lock_open_borders(positions, indices, parts, locked, stats);
    return stats;
  }
};

// Whether exactly the vertices for which `held(position)` is true are marked.
template <typename Held>
bool marks_are(const Sheets& sheets, const Vector<u8>& locked, Held&& held) {
  if (locked.size() != sheets.positions.size()) return false;
  for (u32 v = 0; v < locked.size(); ++v) {
    if ((locked[v] != 0) != held(sheets.positions[v])) return false;
  }
  return true;
}

// ---- the module, built as an import is ----------------------------------------------------------

struct Built {
  ClusterLodMesh mesh;
  OpenBorderStats open;
};

Built build_module(const test::PartBorderWall& strip, bool hold) {
  Built out;
  Vector<PartBorderRange> ranges;
  for (const test::PartBorderWallPart& part : strip.parts)
    ranges.push_back(PartBorderRange{part.first_index, part.index_count, false, hold});
  Vector<u8> locked;
  PartBorderStats shared;
  lock_part_borders(strip.positions, strip.indices, ranges, locked, shared);
  lock_open_borders(strip.positions, strip.indices, ranges, locked, out.open);
  AttributeSource attributes;
  attributes.uvs = std::span<const Vec2>(strip.uvs.data(), strip.uvs.size());
  attributes.locked = std::span<const u8>(locked.data(), locked.size());
  attributes.locked_by_import = !locked.empty();  // as `assets::part_attribute_source` says it
  const ClusterLodOptions options = imported_lod_options(ClusterLodOptions{});
  Vector<ClusterLodMesh> parts;
  std::string error;
  for (const PartBorderRange& range : ranges) {
    ClusterLodMesh part;
    REQUIRE_MESSAGE(
        build_cluster_lod(
            strip.positions,
            std::span<const u32>(strip.indices.data() + range.first_index, range.index_count),
            options, part, &error, attributes),
        error);
    parts.push_back(std::move(part));
  }
  REQUIRE_MESSAGE(merge_cluster_lod(parts, out.mesh, nullptr, &error), error);
  return out;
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

std::vector<u32> cut_at(const ClusterLodMesh& mesh, const LodView& view) {
  Vector<u32> cut;
  select_lod(mesh, view, cut);
  return std::vector<u32>(cut.begin(), cut.end());
}

// The grid's last step along the longest axis, where the far end of a strip lies.
constexpr u64 k_grid_end = 65535;

}  // namespace

TEST_CASE("open borders: an edge one triangle of the whole mesh uses is held, every copy of it") {
  Vector<u8> locked;
  {
    Sheets row;  // two quads side by side: eight sides, two of them against each other
    row.part(true);
    row.flat(0, 0, 1, 1);
    row.flat(1, 0, 2, 1);
    const OpenBorderStats stats = row.hold(locked);
    CHECK(stats.parts == 1);
    CHECK(stats.edges == 6);
    CHECK(stats.positions == 6);
    CHECK(stats.vertices == 8);  // the two ends of the seam twice, once a quad
    CHECK(marks_are(row, locked, [](Vec3) { return true; }));
  }
  {
    Sheets block;  // two by two: the point in the middle ends no open edge
    block.part(true);
    for (const f32 x : {0.0f, 1.0f}) {
      for (const f32 y : {0.0f, 1.0f})
        block.flat(x, y, x + 1.0f, y + 1.0f);
    }
    locked.clear();
    const OpenBorderStats stats = block.hold(locked);
    CHECK(stats.edges == 8);
    CHECK(stats.positions == 8);
    CHECK(stats.vertices == 12);  // sixteen less the middle's four
    CHECK(marks_are(block, locked, [](Vec3 p) { return p.x != 1.0f || p.y != 1.0f; }));

    // A triangle with no area and one naming a vertex that is not there take no part.
    block.triangle(0, 0, 1);
    block.triangle(0, 1, 999);
    CHECK(block.hold(locked).edges == 8);
  }
}

TEST_CASE("open borders: a border between two parts is not open, and a part asks for its own") {
  Vector<u8> locked;
  Sheets pair;
  pair.part(true);
  pair.flat(0, 0, 1, 1);
  pair.part(false);
  pair.flat(1, 0, 2, 1);
  OpenBorderStats stats = pair.hold(locked);
  CHECK(stats.parts == 1);
  CHECK(stats.edges == 3);      // the first's four sides less the one against the second
  CHECK(stats.positions == 4);  // whose ends the two sides beside it end at
  CHECK(stats.vertices == 6);   // and the second part's own copies of those two
  CHECK(marks_are(pair, locked, [](Vec3 p) { return p.x <= 1.0f; }));

  // Both asking: the outline of the pair, each edge counted once.
  pair.parts[1].hold_open = true;
  locked.clear();
  stats = pair.hold(locked);
  CHECK(stats.parts == 2);
  CHECK(stats.edges == 6);
  CHECK(stats.positions == 6);
  CHECK(stats.vertices == 8);

  // A part that takes no lock closes no edge: the first's side against it is open again.
  pair.parts[1].excluded = true;
  pair.parts[1].hold_open = false;
  locked.clear();
  stats = pair.hold(locked);
  CHECK(stats.parts == 1);
  CHECK(stats.edges == 4);
  CHECK(stats.positions == 4);

  // The marks that are there stay: the shared border's, found first, and the outline's beside it.
  Sheets three;
  three.part(false);
  three.flat(0, 0, 1, 1);
  three.part(false);
  three.flat(1, 0, 2, 1);
  three.part(true);
  three.flat(5, 0, 6, 1);
  PartBorderStats shared;
  lock_part_borders(three.positions, three.indices, three.parts, locked, shared);
  REQUIRE(shared.positions == 2);
  CHECK(three.hold(locked).edges == 4);
  CHECK(marks_are(three, locked, [](Vec3 p) { return p.x == 1.0f || p.x >= 5.0f; }));
}

TEST_CASE("open borders: nothing is marked where nobody asks or nothing is open") {
  Vector<u8> locked;
  {
    Sheets silent;
    silent.part(false);
    silent.flat(0, 0, 1, 1);
    const OpenBorderStats stats = silent.hold(locked);
    CHECK(stats.parts == 0);
    CHECK(stats.edges == 0);
    CHECK(locked.empty());
    locked.push_back(7);  // and what a caller had is handed back as it was
    silent.hold(locked);
    REQUIRE(locked.size() == 1);
    CHECK(locked[0] == 7);
    locked.clear();
  }
  {
    Sheets both_sides;  // a sheet and its own back: every edge used twice
    both_sides.part(true);
    both_sides.flat(0, 0, 1, 1);
    both_sides.quad(Vec3{0, 0, 0}, Vec3{0, 1, 0}, Vec3{1, 1, 0}, Vec3{1, 0, 0});
    // (The back is cut along (0, 0) to (1, 1) as the front is, an edge used four times.)
    const OpenBorderStats stats = both_sides.hold(locked);
    CHECK(stats.parts == 1);
    CHECK(stats.edges == 0);
    CHECK(locked.empty());
  }
  {
    Sheets fan;  // three triangles on one edge: it is not open, their six others are
    fan.part(true);
    const Vec3 points[] = {Vec3{0, 0, 0}, Vec3{0, 0, 1}, Vec3{1, 0, 0}, Vec3{0, 1, 0},
                           Vec3{-1, 0, 0}};
    for (const Vec3& p : points)
      fan.positions.push_back(p);
    fan.triangle(0, 1, 2);
    fan.triangle(0, 1, 3);
    fan.triangle(0, 1, 4);
    CHECK(fan.hold(locked).edges == 6);
  }
}

TEST_CASE("open borders: held, the outline is the finest level's at every cut") {
  struct Case {
    const char* name;
    u32 materials;
    bool split;
  };
  const Case cases[] = {{"one material", 1, false},
                        {"two materials", 2, false},
                        {"two materials, vertices of their own", 2, true}};
  for (const Case& c : cases) {
    CAPTURE(c.name);
    test::OpenBorderModuleOptions options;
    options.materials = c.materials;
    options.split = c.split;
    const test::PartBorderWall strip = test::make_open_border_module(options);
    const u32 outline = test::module_outline_edges(options);
    REQUIRE(outline == 288);  // 2 * (96 + 48)

    const Built held = build_module(strip, true);
    CHECK(held.open.parts == c.materials);
    CHECK(held.open.edges == outline);
    CHECK(held.open.positions == outline);  // a closed loop has as many ends as edges
    // The two materials meet at the middle of each end, a vertex each when they share none.
    CHECK(held.open.vertices == outline + (c.split ? 2u : 0u));
    const test::OpenBorderReport report = test::check_open_borders(held.mesh);
    MESSAGE(std::string(c.name) << ": " << report.cuts << " cuts, " << report.levels << " levels, "
                   << report.finest_triangles << " to " << report.fewest_triangles
                   << " triangles, held");
    REQUIRE(report.edges == outline);
    REQUIRE(report.levels >= 3);
    CHECK(report.cuts_short == 0);
    // An edge open inside the module is a crack in it: a held outline makes a group that cannot be
    // thinned commoner, and what such a group draws is held as well (`locked_by_import`).
    CHECK(report.cuts_torn == 0);

    // The same module, not asked: the check has to refuse it.
    const Built loose = build_module(strip, false);
    CHECK(loose.open.parts == 0);
    const test::OpenBorderReport moved = test::check_open_borders(loose.mesh);
    MESSAGE(std::string(c.name) << ": " << moved.cuts << " cuts, " << moved.finest_triangles
                                << " to " << moved.fewest_triangles << " triangles, not held");
    CHECK(moved.edges == outline);
    CHECK(moved.cuts_short > 0);
  }
}

// Two copies of one mesh, the second `length` along x from the first, seen from beside the first's
// outer end, so the cut takes the second coarser. They share the mesh's grid, and for this fixture,
// whose length is the largest extent, the grid's last step is the length: where the two draw one
// row of the grid's points the two rows are one. Side by side they would be up to half a step
// apart.
TEST_CASE("open borders: two copies end to end meet at whatever levels the view draws them") {
  const test::OpenBorderModuleOptions options;
  const test::PartBorderWall strip = test::make_open_border_module(options);
  const Built held = build_module(strip, true);
  const Built loose = build_module(strip, false);
  const std::vector<test::GridEdge> joint =
      test::joint_edges(held.mesh.mesh, test::finest_clusters(held.mesh), 0, true);
  REQUIRE(joint.size() == options.width);

  u32 apart = 0;  // views that draw the two at different cuts
  u32 gaps = 0;   // of the module that did not ask: views whose joint does not meet
  for (f32 scale = 16.0f; scale <= 65536.0f; scale *= 2.0f) {
    CAPTURE(scale);
    LodView first;
    first.camera = Vec3{-20.0f, 24.0f, 10.0f};
    first.proj_scale = scale;
    LodView second = first;  // the eye in the second copy's own space
    second.camera.x -= static_cast<f32>(options.length);

    const std::vector<u32> cut_first = cut_at(held.mesh, first);
    const std::vector<u32> cut_second = cut_at(held.mesh, second);
    if (cut_first != cut_second) ++apart;
    CHECK(test::joint_edges(held.mesh.mesh, cut_first, k_grid_end, false) == joint);
    CHECK(test::joint_edges(held.mesh.mesh, cut_second, 0, true) == joint);

    if (test::joint_edges(loose.mesh.mesh, cut_at(loose.mesh, first), k_grid_end, false) !=
        test::joint_edges(loose.mesh.mesh, cut_at(loose.mesh, second), 0, true)) {
      ++gaps;
    }
  }
  REQUIRE(apart > 0);
  CHECK(gaps > 0);
}

TEST_CASE("open borders: a closed mesh that asks builds the bytes it builds without") {
  test::OpenBorderModuleOptions options;
  options.materials = 1;
  options.closed = true;
  const test::PartBorderWall strip = test::make_open_border_module(options);
  const Built asked = build_module(strip, true);
  const Built plain = build_module(strip, false);
  CHECK(asked.open.parts == 1);
  CHECK(asked.open.edges == 0);
  CHECK(asked.open.vertices == 0);
  CHECK(same_mesh(asked.mesh, plain.mesh));
}

// **The limit, pinned** (geometry.md, the same section): two different meshes with one end profile.
// Held, both keep every point of it, the same floats at every cut; drawn, each rounds them to the
// 16-bit grid of its own extent, so the two are up to half a step of each apart. The profile's
// second point is a unit along y. A unit is 65535 / 32 = 2047.97 steps of the shorter's grid and
// 65535 / 48 = 1365.31 of the longer's, so it is drawn at 2048 * 32 / 65535 = 1 + 1 / 65535 in one
// and 1365 * 48 / 65535 = 1 - 15 / 65535 in the other: 16 / 65535 of a unit apart.
TEST_CASE("open borders: two different meshes keep one profile and draw it on two grids") {
  test::OpenBorderModuleOptions options;
  options.materials = 1;
  options.width = 16;
  options.length = 32;
  const Built shorter = build_module(test::make_open_border_module(options), true);
  options.length = 48;
  const Built longer = build_module(test::make_open_border_module(options), true);

  struct Point {
    Vec3 authored;
    Vec3 drawn;
    u32 grid_y;
  };
  // The points of a cut in the plane x = `at`, by y.
  const auto profile = [](const ClusterLodMesh& lod, const std::vector<u32>& cut, f32 at) {
    std::vector<Point> points;
    for (const u32 c : cut) {
      const ClusterDesc& cluster = lod.mesh.clusters[c];
      for (u32 i = 0; i < cluster.vertex_count; ++i) {
        const u32 v = cluster.vertex_offset + i;
        const Vec3 p = lod.mesh.vertices[v];
        if (p.x != at) continue;
        points.push_back(
            Point{p, dequantize_position(lod.mesh, v), u32{lod.mesh.quantized[v * 3 + 1]}});
      }
    }
    std::sort(points.begin(), points.end(),
              [](const Point& a, const Point& b) { return a.authored.y < b.authored.y; });
    points.erase(std::unique(points.begin(), points.end(),
                             [](const Point& a, const Point& b) {
                               return a.authored.y == b.authored.y;
                             }),
                 points.end());
    return points;
  };
  // Every cut at one threshold, finest first.
  const auto cuts = [](const ClusterLodMesh& lod) {
    std::vector<f32> thresholds{0.0f};
    for (const ClusterLodDesc& d : lod.lod)
      thresholds.push_back(d.own_error);
    std::sort(thresholds.begin(), thresholds.end());
    thresholds.erase(std::unique(thresholds.begin(), thresholds.end()), thresholds.end());
    std::vector<std::vector<u32>> out;
    for (const f32 threshold : thresholds) {
      Vector<u32> cut;
      select_lod_raw(lod, threshold, cut);
      out.emplace_back(cut.begin(), cut.end());
    }
    return out;
  };

  const std::vector<std::vector<u32>> cuts_shorter = cuts(shorter.mesh);
  const std::vector<std::vector<u32>> cuts_longer = cuts(longer.mesh);
  REQUIRE(cuts_shorter.size() > 1);
  REQUIRE(cuts_longer.size() > 1);
  const std::vector<Point> expected = profile(shorter.mesh, cuts_shorter[0], 32.0f);
  REQUIRE(expected.size() == 17);  // a point a cell of the width, and one
  const auto same_profile = [&](const std::vector<Point>& points) {
    if (points.size() != expected.size()) return false;
    for (usize i = 0; i < points.size(); ++i) {
      if (points[i].authored.y != expected[i].authored.y ||
          points[i].authored.z != expected[i].authored.z) {
        return false;
      }
    }
    return true;
  };
  for (const std::vector<u32>& cut : cuts_shorter)
    CHECK(same_profile(profile(shorter.mesh, cut, 32.0f)));
  for (const std::vector<u32>& cut : cuts_longer)
    CHECK(same_profile(profile(longer.mesh, cut, 0.0f)));

  const std::vector<Point> other = profile(longer.mesh, cuts_longer[0], 0.0f);
  REQUIRE(other.size() == expected.size());
  const f64 step = 1.0 / 65535.0;  // of an extent of one unit
  // Half a step of each grid, and a hundredth of the shorter's for the arithmetic of the decodes.
  const f64 bound = (32.0 + 48.0) * 0.5 * step + 0.32 * step;
  for (usize i = 0; i < expected.size(); ++i) {
    const Vec3 a = expected[i].drawn, b = other[i].drawn;
    CHECK(std::fabs(static_cast<f64>(a.y) - static_cast<f64>(b.y)) <= bound);
    CHECK(std::fabs(static_cast<f64>(a.z) - static_cast<f64>(b.z)) <= bound);
  }
  REQUIRE(expected[1].authored.y == 1.0f);
  CHECK(expected[1].grid_y == 2048);
  CHECK(other[1].grid_y == 1365);
  // Not one point: 16 steps of a unit's grid, to the arithmetic of the two decodes.
  const f64 gap = static_cast<f64>(expected[1].drawn.y) - static_cast<f64>(other[1].drawn.y);
  CHECK(std::fabs(gap - 16.0 * step) < 0.1 * step);
}
