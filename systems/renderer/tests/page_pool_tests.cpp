// What a streamed scene's page pool holds on thousands of unique meshes, counted (roadmap W202;
// docs/subsystems/renderer.md, "What a streamed scene holds, counted"). The fixture is made here:
// many small patches, each a mesh of its own, beside one large field whose full pages are what a
// slot is sized for. The plan's cases have no device: the pool is arithmetic over a page table
// (page_pool.h). The last case makes the same scene on a card, streamed and whole, and holds the
// summary's `geometry` block to the plan and to the streams.
//
// Heights are small integers over powers of two, so no C library call decides a byte of the meshes
// and the figures below are the same from every toolchain.
#include "test_device.h"

#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/gfx/device.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/page_pool.h>
#include <systems/renderer/page_source.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/view_set.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

// The plan's fixture: 2,048 patches of 32 triangles and a field of 32,768, at the page target
// every container is built with.
constexpr u32 k_patches = 2048;
constexpr u32 k_patch_side = 5;
constexpr u32 k_field_side = 129;
// The field's heights, whatever stands beside it: the one behind the patches is the field alone.
constexpr u32 k_field_seed = k_patches;

// The fixture's figures, without the ray tracing chain's streams, each reached a second way in "the
// figure on two thousand unique meshes". A patch is one cluster in a page of its own, so the slots
// with no budget are a slot a patch and the field's pages; a slot's payload is the field's most
// vertices in a page and most triangles in a page; and the streams uploaded whole are the patches'
// grids and the field's pages. How the builder cuts the field into pages is the one thing here that
// is not arithmetic: that count is held on its own.
constexpr u32 k_figure_field_pages = 9;
constexpr u32 k_figure_slots = 2057;
constexpr u64 k_figure_slot_bytes = 124'252;
constexpr u64 k_figure_whole_bytes = 1'877'052;

// Grid `seed` of `side` x `side` vertices, laid out in pages: its heights are its own, so no two
// seeds are one mesh.
bool build_patch(u32 side, u32 seed, u32 page_bytes, geometry::ClusterLodMesh& lod,
                 geometry::ClusterPages& pages, std::string& error) {
  Vector<Vec3> positions;
  Vector<Vec3> normals;
  Vector<Vec2> uvs;
  Vector<u32> indices;
  for (u32 z = 0; z < side; ++z) {
    for (u32 x = 0; x < side; ++x) {
      // A saw over sixteen vertices, its slope and phase the seed's.
      const u32 saw = (x * (1u + seed % 3u) + z * (1u + seed % 5u) + seed) % 16u;
      const u32 step = saw < 8u ? saw : 16u - saw;
      const u32 height = step * (1u + seed / 16u % 8u) + seed;
      positions.push_back(Vec3{static_cast<f32>(x) * 0.25f, static_cast<f32>(height) * 0.0078125f,
                               static_cast<f32>(z) * 0.25f});
      normals.push_back(Vec3{0.0f, 1.0f, 0.0f});
      uvs.push_back(Vec2{static_cast<f32>(x) * 0.0078125f, static_cast<f32>(z) * 0.0078125f});
    }
  }
  for (u32 z = 0; z + 1 < side; ++z) {
    for (u32 x = 0; x + 1 < side; ++x) {
      const u32 a = z * side + x;
      const u32 quad[6] = {a, a + side, a + 1, a + 1, a + side, a + side + 1};
      for (const u32 index : quad)
        indices.push_back(index);
    }
  }
  geometry::AttributeSource attributes;
  attributes.normals = std::span<const Vec3>(normals.data(), normals.size());
  attributes.uvs = std::span<const Vec2>(uvs.data(), uvs.size());
  geometry::ClusterPagesOptions options;
  options.page_bytes = page_bytes;
  return geometry::build_cluster_lod(std::span<const Vec3>(positions.data(), positions.size()),
                                     std::span<const u32>(indices.data(), indices.size()),
                                     geometry::ClusterLodOptions{}, lod, &error, attributes) &&
         geometry::build_cluster_pages(lod, options, pages, &error);
}

// The page table of `patches` patches and one field, merged as the load merges a scene's.
bool build_table(u32 patches, geometry::ClusterPages& table, std::string& error) {
  const u32 page_bytes = geometry::ClusterPagesOptions{}.page_bytes;
  Vector<geometry::ClusterLodMesh> meshes(patches + 1);
  Vector<geometry::ClusterPages> pages(patches + 1);
  for (u32 m = 0; m < patches; ++m) {
    if (!build_patch(k_patch_side, m, page_bytes, meshes[m], pages[m], error)) return false;
  }
  if (!build_patch(k_field_side, k_field_seed, page_bytes, meshes[patches], pages[patches], error))
    return false;
  geometry::ClusterLodMesh merged;
  Vector<geometry::ClusterMeshPart> parts;
  return geometry::merge_paged_cluster_meshes(
      std::span<const geometry::ClusterLodMesh>(meshes.data(), meshes.size()),
      std::span<const geometry::ClusterPages>(pages.data(), pages.size()), merged, parts, table,
      &error);
}

std::span<const geometry::ClusterPageDesc> pages_of(const geometry::ClusterPages& table) {
  return std::span<const geometry::ClusterPageDesc>(table.pages.data(), table.pages.size());
}

// The rule written the long way: the most pages any set within the budget can have, found by
// taking the smallest page left each time, and never fewer than the pinned ones.
u32 slots_by_hand(const geometry::ClusterPages& table, u64 budget) {
  Vector<u8> taken(table.pages.size(), u8{0});
  u64 spent = 0;
  u32 slots = 0;
  u32 roots = 0;
  for (const geometry::ClusterPageDesc& page : table.pages)
    roots += (page.flags & geometry::k_page_root) != 0 ? 1u : 0u;
  for (;;) {
    u32 smallest = ~0u;
    for (u32 p = 0; p < table.pages.size(); ++p) {
      if (taken[p] != 0) continue;
      if (smallest == ~0u || table.pages[p].bytes < table.pages[smallest].bytes) smallest = p;
    }
    if (smallest == ~0u || spent + table.pages[smallest].bytes > budget) break;
    taken[smallest] = 1;
    spent += table.pages[smallest].bytes;
    ++slots;
  }
  return std::max(std::max(slots, roots), 1u);
}

}  // namespace

TEST_CASE("page pool: the plan is the largest set of pages a budget holds, roots included") {
  geometry::ClusterPages table;
  std::string error;
  REQUIRE_MESSAGE(build_table(24, table, error), error);
  const PagePoolPlan all = plan_page_pool(pages_of(table), 0);
  REQUIRE(all.page_bytes > 0);
  CHECK(all.slots == table.pages.size());
  CHECK(all.budget_bytes == all.page_bytes);
  CHECK(plan_page_pool(pages_of(table), all.page_bytes * 2).budget_bytes == all.page_bytes);
  for (u64 parts = 1; parts <= 64; parts *= 2) {
    const u64 budget = all.page_bytes / parts;
    const PagePoolPlan plan = plan_page_pool(pages_of(table), budget);
    CAPTURE(budget);
    CHECK(plan.budget_bytes == budget);
    CHECK(plan.slots == slots_by_hand(table, budget));
    // The slot is the table's, never the budget's.
    CHECK(plan.slot_vertices == all.slot_vertices);
    CHECK(plan.slot_triangles == all.slot_triangles);
  }
  // Every page fits the slot, and the payload is the page's own bytes less its descriptors.
  for (const geometry::ClusterPageDesc& page : table.pages) {
    CHECK(page.vertex_count <= all.slot_vertices);
    CHECK(page.triangle_count <= all.slot_triangles);
    CHECK(pool_payload_bytes(page.vertex_count, page.triangle_count, false) +
              u64{page.cluster_count} *
                  (sizeof(geometry::ClusterDesc) + sizeof(geometry::ClusterLodDesc)) ==
          page.bytes);
  }
  const PagePoolPlan none = plan_page_pool({}, 0);
  CHECK(none.slots == 0);
  CHECK(none.pool_bytes(true) == 0);
}

TEST_CASE("page pool: the figure on two thousand unique meshes") {
  geometry::ClusterPages table;
  std::string error;
  REQUIRE_MESSAGE(build_table(k_patches, table, error), error);
  const PagePoolPlan all = plan_page_pool(pages_of(table), 0);
  const PagePoolPlan quarter = plan_page_pool(pages_of(table), all.page_bytes / 4);
  MESSAGE("meshes " << (k_patches + 1) << ", pages " << table.pages.size() << ", " << all.roots
                    << " pinned; slots " << all.slots << ", at a quarter budget " << quarter.slots
                    << "; a slot " << all.slot_bytes(false) << " B (" << all.slot_bytes(true)
                    << " traced); pool " << all.pool_bytes(false) << " B (" << all.pool_bytes(true)
                    << "), at a quarter " << quarter.pool_bytes(false) << " ("
                    << quarter.pool_bytes(true) << "); whole " << all.whole_bytes(false) << " B ("
                    << all.whole_bytes(true) << ")");
  // Pages never span meshes, and every mesh pins one.
  REQUIRE(all.roots >= k_patches + 1);
  CHECK(quarter.slots >= all.roots);

  // **The count this row is for**: the pool is many times the streams uploaded whole, and a quarter
  // of the budget gives almost none of it back. A slot holds the field's largest page, which is
  // over half the 128 KiB target, and a patch is under 1 KiB, so the factor is far past eight.
  CHECK(all.pool_bytes(false) > 8 * all.whole_bytes(false));
  CHECK(all.pool_bytes(true) > 8 * all.whole_bytes(true));
  CHECK(quarter.pool_bytes(false) * 10 >= all.pool_bytes(false) * 9);

  CHECK(all.slots == k_figure_slots);
  CHECK(all.slot_bytes(false) == k_figure_slot_bytes);
  CHECK(all.whole_bytes(false) == k_figure_whole_bytes);

  // The field alone, which is what paging had been measured on: its pool is near its own bytes.
  geometry::ClusterPages alone;
  REQUIRE_MESSAGE(build_table(0, alone, error), error);
  const PagePoolPlan one = plan_page_pool(pages_of(alone), 0);
  MESSAGE("the field alone: " << alone.pages.size() << " pages, pool " << one.pool_bytes(false)
                              << " B, whole " << one.whole_bytes(false) << " B");
  CHECK(one.pool_bytes(false) < 3 * one.whole_bytes(false));

  // **Each figure by hand**, from the fixture's own numbers and the field's pages, and from nothing
  // the plan or the patches' table says. A vertex is six bytes of position and eight of attributes,
  // a triangle four.
  const auto payload = [](u64 vertices, u64 triangles) { return 14 * vertices + 4 * triangles; };
  u64 field_vertices = 0;
  u64 field_triangles = 0;
  u64 most_vertices = 0;
  u64 most_triangles = 0;
  for (const geometry::ClusterPageDesc& page : alone.pages) {
    field_vertices += page.vertex_count;
    field_triangles += page.triangle_count;
    most_vertices = std::max(most_vertices, u64{page.vertex_count});
    most_triangles = std::max(most_triangles, u64{page.triangle_count});
  }
  constexpr u64 k_patch_vertices = u64{k_patch_side} * k_patch_side;
  constexpr u64 k_patch_triangles = u64{2} * (k_patch_side - 1) * (k_patch_side - 1);
  MESSAGE("the field's fullest page " << most_vertices << " vertices and " << most_triangles
                                      << " triangles; in all " << field_vertices << " and "
                                      << field_triangles << "; a patch " << k_patch_vertices
                                      << " and " << k_patch_triangles);
  CHECK(alone.pages.size() == k_figure_field_pages);
  CHECK(k_patches + alone.pages.size() == k_figure_slots);
  CHECK(payload(most_vertices, most_triangles) == k_figure_slot_bytes);
  CHECK(k_patches * payload(k_patch_vertices, k_patch_triangles) +
            payload(field_vertices, field_triangles) ==
        k_figure_whole_bytes);
}

namespace {

// The device case's scene: fewer meshes and 16 KiB pages, so its pool is megabytes.
constexpr u32 k_device_patches = 256;
constexpr u32 k_device_field_side = 65;
constexpr u32 k_device_page_bytes = 16 * 1024;

bool write_scene(const test::TempDir& tmp, SceneDesc& desc, std::string& error) {
  for (u32 m = 0; m <= k_device_patches; ++m) {
    const bool field = m == k_device_patches;
    geometry::ClusterFileData file;
    if (!build_patch(field ? k_device_field_side : k_patch_side, m, k_device_page_bytes, file.mesh,
                     file.pages, error)) {
      return false;
    }
    const std::string path = tmp.file("mesh" + std::to_string(m) + ".clusters");
    if (!geometry::write_cluster_file(path, file, &error)) return false;
    desc.meshes.push_back(path);
    SceneInstance instance;
    instance.mesh = m;
    instance.transform.position =
        Vec3{static_cast<f32>(m % 16u) * 1.5f, 0.0f, static_cast<f32>(m / 16u) * 1.5f};
    desc.instances.push_back(instance);
  }
  desc.cache = false;
  return true;
}

using Block = scene::FlythroughGeometry;

// One session over the scene, flown a few frames; `block` is what its summary would carry.
struct Session {
  SceneData data;
  GpuScene scene;
  FilePageSource source;
  SceneRenderer renderer;
  Block block;
  std::string skip;

  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session() {
    renderer.destroy();
    source.destroy();
    scene.destroy();
  }

  // `jobs` non-null reads the pages from the containers. False with `skip` where the device cannot.
  bool fly(const gfx::Device& device, SceneDesc desc, const RenderSettings& settings,
           jobs::JobSystem* jobs) {
    std::string error;
    desc.stream = settings.stream;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    const RenderAvailability availability = check_availability(resolved, device.features());
    if (availability != RenderAvailability::Ok) {
      skip = unavailable_reason(availability, device);
      return false;
    }
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneRenderer::Desc rd;
    rd.width = 160;
    rd.height = 120;
    if (jobs != nullptr) {
      REQUIRE_MESSAGE(attach_page_source(data, scene, *jobs, source, &error), error);
      rd.page_source = &source;
    }
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    for (u32 f = 0; f < 8; ++f) {
      FrameDesc frame;
      frame.camera = orbit_camera(data.center, data.radius, 6.0f, 0);
      frame.frame_index = f;
      REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
    }
    summarize_geometry(scene, std::as_const(renderer).streamer(), block);
    return true;
  }
};

// The block against the counters that read the same buffers: `place_bytes` for any scene, and the
// plain summary's stream bytes and the streamer's own page counts for a streamed one. Two figures
// for one buffer that part are a fault in one of them.
void check_agrees(const Session& s) {
  const Block& g = s.block;
  const PlaceBytes place = s.scene.place_bytes();
  CHECK(g.arena_bytes == 0);  // nothing arrives by tile here, so `geometry` has no arenas left out
  CHECK(place.geometry + s.scene.indices8.size == g.table_bytes + g.payload_bytes);
  CHECK(place.pages == g.page_table_bytes + s.scene.page_stage.size);
  // `place` counts the host's vertex ids too, which no page is copied from.
  CHECK(place.host_geometry >= g.host_table_bytes + g.host_payload_bytes);
  if (!g.streamed) return;
  CHECK(s.scene.stream_bytes() == g.payload_bytes + s.scene.page_stage.size +
                                      s.scene.page_table.size + s.scene.page_of_cluster.size +
                                      s.scene.page_children.size);
  const StreamStats& stats = s.renderer.streamer().stats();
  CHECK(stats.pages_total == g.pages);
  CHECK(stats.pages_pinned == g.pinned_pages);
  CHECK(stats.page_slots == g.slots);
}

// The block of a streamed session against the plan over its own page table. The plan is arithmetic
// and the block reads the buffers' sizes, so this is what holds the one to the other.
void check_streamed(const Session& s, u64 budget, bool traced) {
  const Block& g = s.block;
  const PagePoolPlan plan = plan_page_pool(pages_of(s.data.pages), budget);
  MESSAGE("streamed" << std::string(traced ? ", traced" : "") << ", budget " << budget << ": "
                     << g.pages << " pages, " << g.pinned_pages << " pinned, " << g.slots
                     << " slots of " << g.slot_bytes << " B; payload " << g.payload_bytes
                     << " B, used " << g.payload_used_bytes << ", whole " << g.payload_whole_bytes
                     << "; tables " << g.table_bytes << " and " << g.page_table_bytes
                     << ", staging " << g.staging_bytes << "; host " << g.host_table_bytes << ", "
                     << g.host_payload_bytes << ", " << g.host_source_bytes);
  CHECK(g.streamed);
  CHECK(g.meshes == k_device_patches + 1);
  CHECK(g.pages == s.data.pages.pages.size());
  CHECK(g.pinned_pages == plan.roots);
  CHECK(g.pinned_pages >= g.meshes);
  CHECK(g.slots == plan.slots);
  CHECK(g.slot_bytes == plan.slot_bytes(traced));
  CHECK(g.payload_bytes == plan.pool_bytes(traced));
  CHECK(g.payload_whole_bytes == plan.whole_bytes(traced));
  CHECK(g.payload_used_bytes > 0);
  CHECK(g.payload_used_bytes <= g.payload_whole_bytes);
  CHECK(g.payload_bytes > 4 * g.payload_whole_bytes);
  CHECK(g.page_table_bytes > 0);
  CHECK(g.staging_bytes > s.scene.page_stage.size);
  CHECK(g.host_table_bytes > 0);
  check_agrees(s);
}

}  // namespace

TEST_CASE("page pool: the summary's block counts a scene of many meshes, streamed and whole") {
  const test::TempDir tmp("engine_renderer_pagepool");
  std::string error;
  gfx::Device device;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  SceneDesc desc;
  REQUIRE_MESSAGE(write_scene(tmp, desc, error), error);
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::Off;

  {
    Session whole;
    if (!whole.fly(device, desc, settings, nullptr)) {
      MESSAGE("unavailable here: " << whole.skip);
      return;
    }
    Session streamed;
    settings.stream = true;
    REQUIRE_MESSAGE(streamed.fly(device, desc, settings, nullptr), streamed.skip);
    check_streamed(streamed, 0, false);
    // Pages are copied out of host memory, which so holds the streams whole.
    CHECK(streamed.block.host_payload_bytes >= streamed.block.payload_whole_bytes);
    CHECK(streamed.block.host_source_bytes == 0);

    const Block& g = whole.block;
    MESSAGE("whole: payload " << g.payload_bytes << " B, tables " << g.table_bytes << ", host "
                              << g.host_payload_bytes);
    CHECK_FALSE(g.streamed);
    CHECK(g.meshes == k_device_patches + 1);
    CHECK(g.pages == 0);
    CHECK(g.slots == 0);
    CHECK(g.page_table_bytes == 0);
    CHECK(g.staging_bytes == 0);
    CHECK(g.payload_used_bytes == g.payload_whole_bytes);
    CHECK(g.payload_whole_bytes == streamed.block.payload_whole_bytes);
    CHECK(g.payload_bytes >= g.payload_whole_bytes);
    CHECK(g.payload_bytes < streamed.block.payload_bytes);
    check_agrees(whole);
  }
  {
    // A quarter of the budget, its pages read from the containers: the pool hardly shrinks, and the
    // host's copy is the load buffers alone.
    jobs::JobSystemConfig config;
    config.performance_workers = 2;
    config.efficiency_workers = 2;
    config.pin_threads = false;
    jobs::JobSystem js(config);
    Session starved;
    SceneData probe;
    desc.stream = true;
    REQUIRE_MESSAGE(load_scene(desc, probe, error), error);
    settings.page_budget_bytes = plan_page_pool(pages_of(probe.pages), 0).page_bytes / 4;
    REQUIRE_MESSAGE(starved.fly(device, desc, settings, &js), starved.skip);
    check_streamed(starved, settings.page_budget_bytes, false);
    CHECK(starved.block.host_payload_bytes == 0);
    CHECK(starved.block.host_source_bytes > 0);
  }
  settings.page_budget_bytes = 0;
  settings.shadows = ShadowMode::RayTraced;
  Session traced;
  if (!traced.fly(device, desc, settings, nullptr)) {
    MESSAGE("no traced leg here: " << traced.skip);
    return;
  }
  // A device that cannot trace was turned away above, so here the pool has the chain's two streams.
  REQUIRE(traced.scene.indices8.buffer.valid());
  check_streamed(traced, 0, true);
}
