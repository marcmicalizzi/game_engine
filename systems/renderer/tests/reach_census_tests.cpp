// What a frame reaches (W430; reach_census.h): the scene's tables from its descriptors, and the
// count as a pure function of lists and marks made by hand. No device.
#include <core/json/json_value.h>
#include <core/memory/memory.h>
#include <domain/gfx/path_trace.h>
#include <systems/renderer/reach_census.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// A full cluster of `level` in `group`; `terminal` when nothing coarser replaces its group.
void add_cluster(geometry::ClusterLodMesh& lod, u32 level, u32 group, bool terminal) {
  geometry::ClusterDesc desc;
  desc.vertex_count = 64;
  desc.triangle_count = 124;
  lod.mesh.clusters.push_back(desc);
  geometry::ClusterLodDesc own{};
  own.level = level;
  own.group = group;
  own.parent_error = terminal ? geometry::k_lod_terminal_error : 1.0f;
  lod.lod.push_back(own);
}

// Mesh 0: a root of one cluster (its group 1) and `leaves` finer ones in groups of four from group
// 2, leaves first as a merge leaves them. Mesh 1: two clusters of one group, all root.
struct Made {
  geometry::ClusterLodMesh lod;
  Vector<geometry::ClusterMeshPart> parts;
  u32 leaves = 0;
  explicit Made(u32 leaf_count) : leaves(leaf_count) {
    for (u32 c = 0; c < leaf_count; ++c)
      add_cluster(lod, 0, 2 + c / 4, false);
    add_cluster(lod, 1, 1, true);
    const u32 second_group = 2 + (leaf_count + 3) / 4;
    add_cluster(lod, 0, second_group, true);
    add_cluster(lod, 0, second_group, true);
    geometry::ClusterMeshPart part;
    part.cluster_count = leaf_count + 1;
    parts.push_back(part);
    part.first_cluster = leaf_count + 1;
    part.cluster_count = 2;
    parts.push_back(part);
  }
  ReachTables tables(bool chain = false) const {
    ReachTables out;
    std::string error;
    REQUIRE_MESSAGE(build_reach_tables(
                        lod, std::span<const geometry::ClusterMeshPart>(parts.data(), parts.size()),
                        geometry::ClusterPages{}, chain, out, &error),
                    error);
    return out;
  }
};

ReachSum clusters_of(const ReachCount& count, ReachClass c) {
  return count.clusters[static_cast<u32>(c)];
}
ReachSum pages_of(const ReachCount& count, ReachClass c) {
  return count.pages[static_cast<u32>(c)];
}
ReachSum meshes_of(const ReachCount& count, ReachClass c) {
  return count.meshes[static_cast<u32>(c)];
}

std::span<const u32> words(const std::vector<u32>& values) {
  return std::span<const u32>(values.data(), values.size());
}

}  // namespace

TEST_CASE("reach census: a full cluster costs what the residency design counts") {
  CHECK(reach_cluster_bytes(64, 124, false) == 1492);
  CHECK(reach_cluster_bytes(64, 124, true) == 2632);
}

TEST_CASE("reach census: the tables put every cluster in its mesh and its page") {
  // 1,488 bytes a cluster in a page: 88 of them fit 131,072 and the 89th does not. The root is
  // first in its mesh's first page, with 21 whole groups of four behind it (85 clusters).
  const Made made(200);
  const ReachTables t = made.tables();
  CHECK(t.page_target == 128u * 1024u);
  CHECK_FALSE(t.streamed);
  CHECK(t.meshes_unpaged == 0);
  REQUIRE(t.pages_of_mesh.size() == 2);
  CHECK(t.pages_of_mesh[0] == 3);  // 85, then 88, then the last 28
  CHECK(t.pages_of_mesh[1] == 1);
  REQUIRE(t.bytes_of_page.size() == 4);
  CHECK(t.page_of_cluster[200] == 0);  // the root, though it stands after the leaves
  CHECK(t.page_of_cluster[0] == 0);
  CHECK(t.page_of_cluster[83] == 0);
  CHECK(t.page_of_cluster[84] == 1);
  CHECK(t.page_of_cluster[171] == 1);
  CHECK(t.page_of_cluster[172] == 2);
  CHECK(t.page_of_cluster[201] == 3);
  CHECK(t.mesh_of_page[2] == 0);
  CHECK(t.mesh_of_page[3] == 1);
  CHECK(t.bytes_of_page[0] == 85u * 1492u);
  CHECK(t.bytes_of_mesh[0] == 201u * 1492u);
  CHECK(t.bytes_of_mesh[1] == 2u * 1492u);
  CHECK(made.tables(true).bytes_of_page[0] == 85u * 2632u);  // the same page, the builders' bytes
}

TEST_CASE("reach census: a scene's own page table is taken as it is") {
  const Made made(8);
  geometry::ClusterPages pages;
  pages.page_bytes_target = 4096;
  geometry::ClusterPageDesc page;
  page.cluster_count = 5;
  pages.pages.push_back(page);
  page.first_cluster = 5;
  page.cluster_count = 6;
  pages.pages.push_back(page);
  ReachTables t;
  std::string error;
  const std::span<const geometry::ClusterMeshPart> parts(made.parts.data(), made.parts.size());
  REQUIRE_MESSAGE(build_reach_tables(made.lod, parts, pages, false, t, &error), error);
  CHECK(t.streamed);
  CHECK(t.page_target == 4096);
  CHECK(t.page_of_cluster[4] == 0);
  CHECK(t.page_of_cluster[5] == 1);
  // A table that names clusters the scene does not have is refused.
  pages.pages[1].cluster_count = 7;
  CHECK_FALSE(build_reach_tables(made.lod, parts, pages, false, t, &error));
}

TEST_CASE("reach census: a frame's classes, by cluster, page and mesh") {
  const Made made(200);
  ReachCounter counter;
  counter.reset(made.tables(), 210);  // seven clusters of the device's are no mesh's of the scene
  REQUIRE(counter.device_clusters() == 210);
  counter.begin_frame();
  // Cluster 0 by two instances and as a caster of a third; 1 a caster; 84 a caster and a cascade's;
  // 201 a cascade's alone; 205 a tile's, past the scene's own.
  const std::vector<u32> drawn = {0, 0, 1, 0, 5, 205};
  const std::vector<u32> casters = {2, 0, 0, 1, 0, 84};
  const std::vector<u32> cascades = {0, 84, 3, 201};
  counter.add(words(drawn), k_reach_drawn);
  counter.add(words(casters), k_reach_caster);
  counter.add(words(cascades), k_reach_cascade);
  std::vector<u32> marks(210, 0u);
  marks[0] = gfx::k_pt_reach_camera | gfx::k_pt_reach_bounce;
  marks[1] = gfx::k_pt_reach_shadow;
  marks[172] = gfx::k_pt_reach_bounce;  // in no list: a static form's
  counter.add_marks(words(marks));
  const ReachFrame& f = counter.end_frame();

  CHECK(f.drawn_entries == 3);
  CHECK(f.caster_entries == 3);
  CHECK(f.cascade_entries == 2);
  CHECK(f.rays);
  CHECK(clusters_of(f.reach, ReachClass::drawn).count == 1);  // 0, once
  CHECK(clusters_of(f.reach, ReachClass::drawn).bytes == 1492);
  CHECK(clusters_of(f.reach, ReachClass::caster_only).count == 3);        // 1, 84, 201
  CHECK(clusters_of(f.reach, ReachClass::caster_only_unhit).count == 2);  // 84, 201
  CHECK(clusters_of(f.reach, ReachClass::hit).count == 3);                // 0, 1, 172
  CHECK(clusters_of(f.reach, ReachClass::hit_unlisted).count == 1);       // 172
  CHECK(clusters_of(f.reach, ReachClass::hit_camera).count == 1);
  CHECK(clusters_of(f.reach, ReachClass::hit_shadow).count == 1);
  CHECK(clusters_of(f.reach, ReachClass::hit_bounce).count == 2);
  CHECK(f.outside[static_cast<u32>(ReachClass::drawn)] == 1);  // 205
  // Page 0 holds the drawn cluster, so cluster 1 does not make it a caster's; page 1 holds 84 and
  // page 3 holds 201; page 2 is the static form's.
  CHECK(pages_of(f.reach, ReachClass::drawn).count == 1);
  CHECK(pages_of(f.reach, ReachClass::drawn).bytes == 85u * 1492u);
  CHECK(pages_of(f.reach, ReachClass::caster_only).count == 2);
  CHECK(pages_of(f.reach, ReachClass::caster_only_unhit).count == 2);
  CHECK(pages_of(f.reach, ReachClass::hit_unlisted).count == 1);
  CHECK(meshes_of(f.reach, ReachClass::drawn).count == 1);
  CHECK(meshes_of(f.reach, ReachClass::caster_only).count == 1);  // mesh 1
  CHECK(meshes_of(f.reach, ReachClass::hit_unlisted).count == 0);
}

TEST_CASE("reach census: the walk joins its frames, and a frame leaves nothing to the next") {
  const Made made(200);
  ReachCounter counter;
  counter.reset(made.tables(), 203);
  const std::vector<u32> one = {0, 0};
  const std::vector<u32> other = {0, 90};
  counter.begin_frame();
  counter.add(words(one), k_reach_caster);
  counter.end_frame();
  const std::vector<u32> marks(203, gfx::k_pt_reach_camera);  // every cluster there is
  const u64 allocations = mem::allocations_on_thread();
  counter.begin_frame();
  counter.add_marks(words(marks));
  counter.end_frame();
  counter.begin_frame();
  counter.add(words(one), k_reach_drawn);
  counter.add(words(other), k_reach_caster);
  const ReachFrame second = counter.end_frame();
  CHECK(mem::allocations_on_thread() == allocations);  // `reset` made it all
  // This frame's own: cluster 0 is drawn, 90 alone is a caster's, the last frame's hits are gone.
  CHECK(clusters_of(second.reach, ReachClass::hit).count == 0);
  CHECK(clusters_of(second.reach, ReachClass::drawn).count == 1);
  CHECK(clusters_of(second.reach, ReachClass::caster_only).count == 1);
  counter.begin_frame();
  const ReachFrame empty = counter.end_frame();
  CHECK(clusters_of(empty.reach, ReachClass::drawn).count == 0);
  CHECK(pages_of(empty.reach, ReachClass::caster_only).count == 0);
  CHECK(meshes_of(empty.reach, ReachClass::drawn).count == 0);
  // Over the walk cluster 0, a caster's at first, is drawn; 90 stays a caster's alone.
  const ReachCount walk = counter.walk();
  CHECK(clusters_of(walk, ReachClass::drawn).count == 1);
  CHECK(clusters_of(walk, ReachClass::caster_only).count == 1);
  CHECK(pages_of(walk, ReachClass::drawn).count == 1);
  CHECK(pages_of(walk, ReachClass::caster_only).count == 1);
  CHECK(clusters_of(walk, ReachClass::hit_camera).count == 203);
  CHECK(counter.frames() == 4);
  CHECK(counter.frames_with_rays() == 1);
  CHECK(counter.kept().size() == 4);
}

TEST_CASE("reach census: the most in one frame is of every frame, not of those kept") {
  const Made made(8);
  ReachCounter counter;
  counter.reset(made.tables(), 11);
  const std::vector<u32> one = {0, 0};
  const std::vector<u32> more = {0, 0, 0, 1, 0, 9};
  for (u32 f = 0; f < k_reach_frames_kept; ++f) {
    counter.begin_frame();
    counter.add(words(one), k_reach_drawn);
    counter.end_frame();
  }
  CHECK(clusters_of(counter.most(), ReachClass::drawn).count == 1);
  // The busiest frame of the walk comes after the last one kept, and a quiet one after it.
  counter.begin_frame();
  counter.add(words(more), k_reach_drawn);
  counter.end_frame();
  counter.begin_frame();
  counter.add(words(one), k_reach_drawn);
  counter.end_frame();
  REQUIRE(counter.kept().size() == k_reach_frames_kept);
  CHECK(clusters_of(counter.most(), ReachClass::drawn).count == 3);
  CHECK(clusters_of(counter.most(), ReachClass::drawn).bytes == 3u * 1492u);
  CHECK(pages_of(counter.most(), ReachClass::drawn).count == 2);
  CHECK(meshes_of(counter.most(), ReachClass::drawn).count == 2);
  const JsonValue block = reach_summary(counter, 1);
  const JsonValue* kept_out = block.find("frames_not_kept");
  REQUIRE(kept_out != nullptr);
  CHECK(kept_out->as_uint() == 2);
  const JsonValue* most = block.find("most");
  REQUIRE(most != nullptr);
  const JsonValue* drawn = most->find("drawn");
  REQUIRE(drawn != nullptr);
  REQUIRE(drawn->find("clusters") != nullptr);
  REQUIRE(drawn->find("clusters")->find("count") != nullptr);
  CHECK(drawn->find("clusters")->find("count")->as_uint() == 3);
  counter.reset(made.tables(), 11);  // the next scene's frames are its own
  CHECK(clusters_of(counter.most(), ReachClass::drawn).count == 0);
}

TEST_CASE("reach census: the summary is null with no frame, and its ray classes with no ray") {
  const Made made(8);
  ReachCounter counter;
  CHECK(reach_summary(counter, 1).is_null());
  counter.reset(made.tables(), 11);
  CHECK(reach_summary(counter, 1).is_null());
  const std::vector<u32> drawn = {0, 0, 0, 9};
  counter.begin_frame();
  counter.add(words(drawn), k_reach_drawn);
  counter.end_frame();
  const JsonValue block = reach_summary(counter, 1);
  REQUIRE(block.is_object());
  const JsonValue* walk = block.find("walk");
  REQUIRE(walk != nullptr);
  const JsonValue* reached = walk->find("drawn");
  REQUIRE(reached != nullptr);
  REQUIRE(reached->find("clusters") != nullptr);
  REQUIRE(reached->find("clusters")->find("count") != nullptr);
  CHECK(reached->find("clusters")->find("count")->as_uint() == 2);
  const JsonValue* hit = walk->find("hit");
  REQUIRE(hit != nullptr);
  CHECK(hit->is_null());  // no ray was traced: not a count of nothing
  const JsonValue* unhit = walk->find("caster_only_unhit");
  REQUIRE(unhit != nullptr);
  CHECK(unhit->is_null());
  const JsonValue* by_mesh = block.find("by_mesh");
  REQUIRE(by_mesh != nullptr);
  CHECK(by_mesh->size() == 2);  // cluster 0 is mesh 0's, 9 is mesh 1's
  const JsonValue* by_frame = block.find("by_frame");
  REQUIRE(by_frame != nullptr);
  CHECK(by_frame->size() == 1);

  counter.begin_frame();
  const std::vector<u32> marks(11, 0u);
  counter.add_marks(words(marks));
  counter.end_frame();
  const JsonValue traced = reach_summary(counter, 1);
  const JsonValue* traced_walk = traced.find("walk");
  REQUIRE(traced_walk != nullptr);
  REQUIRE(traced_walk->find("hit") != nullptr);
  CHECK_FALSE(traced_walk->find("hit")->is_null());  // traced, and nothing hit: a zero
}
