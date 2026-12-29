// A group whose simplification comes back with no triangle (geometry.md, "A group simplified to
// nothing"; roadmap G353). It is kept as a group that could not be simplified is: terminal, its own
// clusters drawn at every cut. No device.
//
// The arm: with `simplified.empty() ||` taken out of `build_lod_groups` (cluster_lod.cpp) the group
// is given a parent error with nothing above it, and both cases below fail, the first at "every
// cluster of the studs is in the cut" and the second at "the studs' page is a root". The counts
// they require first do not depend on it.
//
// **Why the studs simplify to nothing**, from the simplifier's code (meshoptimizer v1.2) and not
// from a run. A stud is every other face of an octahedron: six corners, four triangles, each two of
// them sharing one corner and no edge. Forty stand in a row.
//  - The regular simplifier moves nothing. Every corner is in two triangles that share no edge, so
//    it has two open edges in and two out, which `classifyVertices` locks. All 480 indices come
//    back, over the 240 asked for.
//  - The sloppy one merges the corners that share a cell of a grid over the group's extent, 1 to
//    1,024 cells a side. The row is 24,964 units long and a stud 4 wide on every axis, so at the
//    finest grid a stud spans 0.164 of a cell. Across the row all of them are in cell 0; along it a
//    stud is cut at most once. Its corners are then in two cells at most, and a triangle needs
//    three to survive: no grid keeps one, and `meshopt_simplifySloppy` returns 0. No tie and no
//    order of the search has a part in it.
// The 240 corners make at least four clusters and far fewer than the sixteen a group may hold, so
// the row is one group.
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <span>
#include <string>

using namespace engine;
using namespace engine::geometry;

namespace {

// Every coordinate is a whole number of these, so it is the same float on every toolchain.
constexpr f32 k_unit = 1.0f / 64.0f;
constexpr u32 k_studs = 40;
constexpr i32 k_stud_spacing = 640;  // 10 m
constexpr i32 k_stud_half = 2;       // about 3 cm
constexpr u32 k_ground_quads = 32;
constexpr i32 k_ground_spacing = 64;  // 1 m

struct Source {
  Vector<Vec3> positions;
  Vector<u32> indices;
};

Vec3 at(i32 x, i32 y, i32 z) {
  return Vec3{static_cast<f32>(x) * k_unit, static_cast<f32>(y) * k_unit,
              static_cast<f32>(z) * k_unit};
}

Source make_studs() {
  Source out;
  constexpr u32 faces[4][3] = {{0, 2, 4}, {0, 3, 5}, {1, 2, 5}, {1, 3, 4}};
  for (u32 s = 0; s < k_studs; ++s) {
    const u32 base = out.positions.size();
    const i32 x = static_cast<i32>(s) * k_stud_spacing;
    out.positions.push_back(at(x + k_stud_half, 0, 0));
    out.positions.push_back(at(x - k_stud_half, 0, 0));
    out.positions.push_back(at(x, k_stud_half, 0));
    out.positions.push_back(at(x, -k_stud_half, 0));
    out.positions.push_back(at(x, 0, k_stud_half));
    out.positions.push_back(at(x, 0, -k_stud_half));
    for (const auto& face : faces) {
      for (const u32 corner : face)
        out.indices.push_back(base + corner);
    }
  }
  return out;
}

// The neighbour that does simplify: a patch of uneven ground 20 m beside the row.
Source make_ground() {
  Source out;
  constexpr u32 side = k_ground_quads + 1;
  for (u32 z = 0; z < side; ++z) {
    for (u32 x = 0; x < side; ++x) {
      out.positions.push_back(at(static_cast<i32>(x) * k_ground_spacing,
                                 static_cast<i32>((x * 7 + z * 3) % 11),
                                 1280 + static_cast<i32>(z) * k_ground_spacing));
    }
  }
  for (u32 z = 0; z < k_ground_quads; ++z) {
    for (u32 x = 0; x < k_ground_quads; ++x) {
      const u32 a = z * side + x;
      for (const u32 v : {a, a + side, a + 1, a + 1, a + side, a + side + 1})
        out.indices.push_back(v);
    }
  }
  return out;
}

// The two as one mesh of two parts, the ground part 0 and the studs part 1, joined as the content
// build joins a mesh's primitives.
struct Joined {
  ClusterLodMesh mesh;
  Vector<u32> part_of;  // one per cluster
  Vector<u32> indices;  // the source's, over both parts' vertices
  u32 studs = 0;        // clusters of part 1
};

constexpr u32 k_studs_part = 1;

// Builds the joined mesh and requires the premise: the studs came back empty, once, and the ground
// did not. `heightfield` builds the studs with `up` set, which takes the other simplifier.
void build_joined(bool heightfield, Joined& out) {
  const Source ground = make_ground();
  const Source studs = make_studs();
  ClusterLodMesh parts[2];
  std::string error;
  REQUIRE_MESSAGE(
      build_cluster_lod(ground.positions, ground.indices, ClusterLodOptions{}, parts[0], &error),
      error);
  // `loose_islands` stays at its default, off. With it on, as in an import, the studs are forty
  // free islands the regular simplifier cannot move: they would be thinned as islands, one of each
  // pair kept, and never reach the simplifier that returns nothing (`simplify_loose`).
  ClusterLodOptions options;
  if (heightfield) options.up = Vec3{0.0f, 1.0f, 0.0f};
  REQUIRE_MESSAGE(build_cluster_lod(studs.positions, studs.indices, options, parts[1], &error),
                  error);
  MESSAGE("ground: " << parts[0].mesh.clusters.size() << " clusters in "
                     << parts[0].level_cluster_counts.size() << " levels, "
                     << parts[0].aggregate.emptied
                     << " groups to nothing; studs: " << parts[1].mesh.clusters.size()
                     << " clusters in " << parts[1].level_cluster_counts.size() << " levels, "
                     << parts[1].aggregate.emptied << " groups to nothing");
  REQUIRE(parts[1].aggregate.emptied >= 1);
  REQUIRE(parts[1].group_count == 1);
  REQUIRE(parts[1].mesh.clusters.size() > 1);
  REQUIRE(parts[1].leaf_triangle_count == 4 * k_studs);
  REQUIRE(parts[0].aggregate.emptied == 0);
  REQUIRE(parts[0].level_cluster_counts.size() > 1);

  REQUIRE_MESSAGE(
      merge_cluster_lod(std::span<const ClusterLodMesh>(parts, 2), out.mesh, &out.part_of, &error),
      error);
  REQUIRE(out.part_of.size() == out.mesh.mesh.clusters.size());
  out.studs = parts[1].mesh.clusters.size();
  out.indices = ground.indices;
  for (const u32 v : studs.indices)
    out.indices.push_back(ground.positions.size() + v);
}

// The view both cases cut by: 1 km back from the row's middle, 1080 lines at 60 degrees.
LodView view_at(f32 threshold_px) {
  LodView view;
  view.camera = Vec3{195.0f, 50.0f, 1000.0f};
  view.proj_scale = 935.0f;
  view.threshold_px = threshold_px;
  return view;
}

bool same_bits(const Vec4& a, const Vec4& b) { return std::memcmp(&a, &b, sizeof(Vec4)) == 0; }

// Whether `coarse` was made by simplifying the group `fine` is in: the group's bound and error to
// the bit, one level up (geometry.md, "Pages and streaming").
bool is_parent(const ClusterLodDesc& coarse, const ClusterLodDesc& fine) {
  return fine.parent_error < k_lod_terminal_error && coarse.level == fine.level + 1 &&
         coarse.own_error == fine.parent_error && same_bits(coarse.own, fine.parent);
}

void check_every_cut(bool heightfield) {
  CAPTURE(heightfield);
  Joined joined;
  build_joined(heightfield, joined);
  const ClusterLodMesh& mesh = joined.mesh;
  const u32 count = mesh.lod.size();

  // The cuts, finest first: every threshold doubles the one before, to one past every error the
  // DAG replaces a cluster at.
  Vector<f32> thresholds;
  thresholds.push_back(0.0f);
  f32 step = 1.0f / 1024.0f;
  for (u32 i = 0; i <= 30; ++i) {
    thresholds.push_back(step);
    step *= 2.0f;
  }
  f32 last_replaced = 0.0f;
  for (const ClusterLodDesc& lod : mesh.lod) {
    if (lod.parent_error < k_lod_terminal_error)
      last_replaced =
          std::max(last_replaced, projected_error(lod.parent, lod.parent_error, view_at(0.0f)));
  }
  REQUIRE(last_replaced > 0.0f);
  REQUIRE(thresholds.back() > last_replaced);

  u32 finest = 0;
  u32 coarsest = 0;
  u32 pairs = 0;
  for (u32 t = 0; t < thresholds.size(); ++t) {
    const LodView view = view_at(thresholds[t]);
    u32 studs = 0;
    u32 ground_triangles = 0;
    for (u32 c = 0; c < count; ++c) {
      if (!lod_selects(mesh.lod[c], view)) continue;
      if (joined.part_of[c] == k_studs_part)
        ++studs;
      else
        ground_triangles += mesh.mesh.clusters[c].triangle_count;
    }
    CAPTURE(thresholds[t]);
    // Every cluster of the studs is in the cut: nothing above them can stand in for one.
    CHECK(studs == joined.studs);
    CHECK(ground_triangles > 0);
    if (t == 0) finest = ground_triangles;
    coarsest = ground_triangles;

    u32 doubled = 0;
    for (u32 fine = 0; fine < count; ++fine) {
      for (u32 coarse = 0; coarse < count; ++coarse) {
        if (joined.part_of[fine] != joined.part_of[coarse] ||
            !is_parent(mesh.lod[coarse], mesh.lod[fine]))
          continue;
        ++pairs;
        if (lod_selects(mesh.lod[fine], view) && lod_selects(mesh.lod[coarse], view)) ++doubled;
      }
    }
    CHECK(doubled == 0);
  }
  // The ladder did coarsen what can be coarsened, and there were parents to select twice.
  CHECK(coarsest < finest);
  CHECK(pairs > 0);
  // The validator reads the whole mesh's cut, and the ground keeps that from being empty, so it
  // passes with the studs lost as well: it is not what holds this.
  std::string error;
  CHECK_MESSAGE(validate_cluster_lod(mesh, joined.indices, &error), error);
}

}  // namespace

TEST_CASE("emptied groups: a group simplified to nothing is drawn at every cut") {
  check_every_cut(false);
  check_every_cut(true);
}

// A mesh streamed by pages. A page is held from the start where a group on it has no coarser
// version (`k_page_root`); a missing page of any other group is asked for by the clusters above the
// group. A group with a parent error and nothing above it has neither, so with a page to itself it
// is never asked for. `PageResidencyManager` and `select_lod_streaming` are the rule the GPU's cull
// pass and the renderer's streamer follow, and answer it with no device.
TEST_CASE("emptied groups: a streamed mesh holds the page of a group simplified to nothing") {
  Joined joined;
  build_joined(false, joined);
  ClusterPages pages;
  Vector<u32> source;
  std::string error;
  ClusterPagesOptions options;
  options.page_bytes = 1;  // no two groups fit, so every group has a page to itself
  REQUIRE_MESSAGE(build_cluster_pages(joined.mesh, options, pages, &error, &source), error);
  CHECK_MESSAGE(validate_cluster_pages(joined.mesh, pages, &error), error);
  permute_cluster_array(std::span<const u32>(source.data(), source.size()), joined.part_of);

  u32 page = ~u32{0};
  for (u32 c = 0; c < joined.part_of.size(); ++c) {
    if (joined.part_of[c] != k_studs_part) continue;
    if (page == ~u32{0}) page = pages.page_of_cluster[c];
    REQUIRE(pages.page_of_cluster[c] == page);
  }
  REQUIRE(page < pages.pages.size());
  REQUIRE(pages.pages[page].cluster_count == joined.studs);  // and nothing else is on it

  // The studs' page is a root.
  CHECK((pages.pages[page].flags & k_page_root) != 0);

  // Asked for its finest cut, the mesh streams in: each round draws what is resident, and what it
  // lacks is there for the next. The studs are drawn in every one of them.
  u64 total = 0;
  for (const ClusterPageDesc& desc : pages.pages)
    total += desc.bytes;
  PageResidencyManager manager;
  REQUIRE_MESSAGE(manager.reset(pages, total, &error), error);
  CHECK(manager.page_residency().is_resident(page));
  const LodView view = view_at(0.0f);
  u32 fewest = joined.studs;
  u32 asked = 0;
  u32 rounds = 0;
  bool settled = false;
  while (!settled && rounds < 64) {
    ++rounds;
    Vector<u32> cut;
    Vector<u32> requests;
    select_lod_streaming(joined.mesh, view, pages, manager.page_residency(), cut, requests);
    u32 studs = 0;
    for (const u32 c : cut)
      studs += joined.part_of[c] == k_studs_part ? 1u : 0u;
    fewest = std::min(fewest, studs);
    asked += requests.size();
    settled = requests.empty();
    manager.request(std::span<const u32>(requests.data(), requests.size()));
    manager.admit(~u32{0});
  }
  MESSAGE(rounds << " rounds, " << asked << " pages asked for of " << pages.pages.size()
                 << ", at the fewest " << fewest << " of the studs' " << joined.studs
                 << " clusters drawn");
  REQUIRE(settled);
  REQUIRE(asked > 0);  // the ground was streamed, so asking works
  CHECK(fewest == joined.studs);
}
