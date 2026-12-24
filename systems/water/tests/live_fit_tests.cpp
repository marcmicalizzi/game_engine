// A live grid body's levels fitted to its state, on the card (roadmap W241;
// systems/renderer/live_fit.h; docs/experiments/live-grid-levels.md, "The pass, and its switch").
// The rule is live_levels.h, which live_levels_tests.cpp holds to the pool's water stage and to the
// DAG's two properties. Here the pass is held to that rule: its plan, run on the CPU, bit for bit;
// the table its three shader entries write, value for value, beside slices that are not a body's
// and must not move; and a scene drawn with it against the scene drawn at its finest level.
#include <core/math/world.h>
#include <core/memory/memory.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/device.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/water/live_levels.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::water;

namespace {

using LodTable = std::vector<geometry::ClusterLodDesc>;

// live_levels_tests.cpp's grids, as the renderer gives the stage one (`GpuScene::make_water_live`).
LiveLevelGrid fit_grid(u32 nx, u32 nz, f32 cell_m) {
  LiveLevelGrid grid;
  grid.nx = nx;
  grid.nz = nz;
  grid.cell_m = cell_m;
  grid.level_offset = -0.4f;
  grid.origin_x = static_cast<f32>(-0.5 * static_cast<f64>(cell_m) * static_cast<f64>(nx));
  grid.origin_z = static_cast<f32>(-0.5 * static_cast<f64>(cell_m) * static_cast<f64>(nz));
  grid.dry_depth_m = 1.0e-9f;
  grid.park_m = 0.05f;
  return grid;
}

gfx::WaterLiveGrid gfx_grid(const LiveLevelGrid& grid, u64 state = 0, u64 bed = 0) {
  gfx::WaterLiveGrid out{};
  out.state = state;
  out.bed = bed;
  out.nx = grid.nx;
  out.ny = grid.nz;
  out.cell_m = grid.cell_m;
  out.level_offset = grid.level_offset;
  out.origin_x = grid.origin_x;
  out.origin_z = grid.origin_z;
  out.dry_depth_m = grid.dry_depth_m;
  out.park_m = grid.park_m;
  return out;
}

// The body's rest pose, parked flat, with the levels the builder gives it.
void build_body(const LiveLevelGrid& grid, bool finest_only, geometry::ClusterLodMesh& out,
                Vector<u32>& indices) {
  Vector<Vec3> positions;
  indices.clear();
  for (u32 j = 0; j < grid.nz; ++j) {
    for (u32 i = 0; i < grid.nx; ++i) {
      positions.push_back(Vec3{grid.origin_x + (static_cast<f32>(i) + 0.5f) * grid.cell_m, -0.45f,
                               grid.origin_z + (static_cast<f32>(j) + 0.5f) * grid.cell_m});
      if (i + 1 == grid.nx || j + 1 == grid.nz) continue;
      const u32 a = j * grid.nx + i;
      for (const u32 v : {a, a + grid.nx, a + 1, a + 1, a + grid.nx, a + grid.nx + 1})
        indices.push_back(v);
    }
  }
  geometry::ClusterLodOptions options;
  options.finest_only = finest_only;
  std::string error;
  REQUIRE_MESSAGE(geometry::build_cluster_lod(positions, indices, options, out, &error), error);
}

// The three states live_levels_tests.cpp fits: a still lake, a dam's break whose water ends at
// column `front`, and a bowl whose shore crosses the grid.
struct State {
  Vector<f32> bed;
  Vector<f32> depth;
};
enum class Kind { Still, Dam, Bowl };
State state_of(const LiveLevelGrid& grid, Kind kind, u32 front = 21) {
  State s;
  for (u32 j = 0; j < grid.nz; ++j) {
    for (u32 i = 0; i < grid.nx; ++i) {
      const f32 dx = static_cast<f32>(i) - 0.5f * static_cast<f32>(grid.nx - 1);
      const f32 dz = static_cast<f32>(j) - 0.5f * static_cast<f32>(grid.nz - 1);
      const f32 bed = kind == Kind::Bowl ? 0.0008f * (dx * dx + dz * dz) : 0.0f;
      f32 depth = std::max(0.4f - bed, 0.0f);
      if (kind == Kind::Dam && i >= front) depth = 0.0f;
      s.bed.push_back(bed);
      s.depth.push_back(depth);
    }
  }
  return s;
}

std::span<const geometry::ClusterLodDesc> table_of(const geometry::ClusterLodMesh& mesh) {
  return {mesh.lod.data(), mesh.lod.size()};
}

// The rule's table for a state.
LodTable rule_table(const LiveLevelGrid& grid, const State& state,
                    const geometry::ClusterLodMesh& built) {
  LiveLevelPyramid pyramid;
  std::string error;
  REQUIRE_MESSAGE(build_live_level_pyramid(grid, state.bed, state.depth, pyramid, &error), error);
  LiveLevelIndex index;
  build_live_level_index(table_of(built), index);
  LodTable fitted(built.lod.size());
  fit_live_levels(grid, pyramid, index, table_of(built), fitted);
  return fitted;
}

// The errors equal as numbers (a device may give a zero the other sign), the rest to the byte.
u32 differing_rows(std::span<const geometry::ClusterLodDesc> a,
                   std::span<const geometry::ClusterLodDesc> b) {
  REQUIRE(a.size() == b.size());
  u32 differing = 0;
  for (usize i = 0; i < a.size(); ++i) {
    const bool same = a[i].own_error == b[i].own_error && a[i].parent_error == b[i].parent_error &&
                      a[i].level == b[i].level && a[i].group == b[i].group &&
                      std::memcmp(&a[i].own, &b[i].own, sizeof(a[i].own)) == 0 &&
                      std::memcmp(&a[i].parent, &b[i].parent, sizeof(a[i].parent)) == 0;
    differing += same ? 0u : 1u;
  }
  return differing;
}

// The dam both cut cases read: 128 columns, since a first transition's sphere here is over 32 cells
// wide and so reads texels of 64, which on a body of 64 columns are the whole body, front and all.
// On 128 the far half is its own texel, all dry, and coarsens while the front stands in the near.
LiveLevelGrid dam_grid() { return fit_grid(128, 64, 0.5f); }

// What a cut at a tenth of a metre draws of `dam`, whose water ends at column `front`: the clusters
// over the finest level, and those of them whose own sphere holds both water and dry floor.
struct FrontCut {
  u32 drawn = 0;
  u32 coarse = 0;
  u32 over_front = 0;
};
FrontCut cut_at_front(const LiveLevelGrid& grid, const geometry::ClusterLodMesh& dam, u32 front) {
  Vector<u32> cut;
  FrontCut out;
  out.drawn = geometry::select_lod_raw(dam, 0.1f, cut);
  const f32 front_x = grid.origin_x + static_cast<f32>(front) * grid.cell_m;
  for (const u32 c : cut) {
    if (dam.lod[c].level == 0) continue;
    ++out.coarse;
    const Vec4 s = dam.lod[c].own;
    if (s.x - s.w < front_x && s.x + s.w > front_x) ++out.over_front;
  }
  return out;
}

}  // namespace

// The plan the renderer finds at the load, run here as live_fit.slang runs it: every transition's
// span first, then the largest over itself and what is under it, to all its readers. The same
// bits as the rule, whose raise walks the transitions children first.
TEST_CASE("live fit: the plan's table is the rule's, bit for bit, and each word has one writer") {
  struct Body {
    const char* name;
    u32 nx, nz;
    f32 cell_m;
    Kind kind;
  };
  const Body bodies[] = {{"still", 64, 64, 0.5f, Kind::Still},
                         {"dam", 64, 64, 0.5f, Kind::Dam},
                         {"wide dam", 128, 64, 0.5f, Kind::Dam},
                         {"bowl", 64, 64, 0.5f, Kind::Bowl},
                         {"odd sides", 61, 37, 0.25f, Kind::Bowl}};
  for (const Body& body : bodies) {
    INFO(std::string(body.name));
    const LiveLevelGrid grid = fit_grid(body.nx, body.nz, body.cell_m);
    const State state = state_of(grid, body.kind);
    geometry::ClusterLodMesh built;
    Vector<u32> indices;
    build_body(grid, false, built, indices);
    constexpr u32 k_first = 1000;  // the body's slice of a scene's table
    renderer::LiveFitPlan plan;
    std::string error;
    REQUIRE_MESSAGE(renderer::build_live_fit_plan(
                        renderer::LiveFitSource{gfx_grid(grid), table_of(built), k_first}, plan,
                        &error),
                    error);
    CHECK_FALSE(plan.transitions.empty());

    // One layout of the pyramid, so a texel index means the same in both.
    LiveLevelPyramid pyramid;
    REQUIRE_MESSAGE(build_live_level_pyramid(grid, state.bed, state.depth, pyramid, &error), error);
    REQUIRE(plan.level_count == pyramid.width.size());
    for (u32 level = 0; level < plan.level_count; ++level)
      CHECK(plan.first[level] == pyramid.first[level]);
    REQUIRE(plan.texel_count == pyramid.texels.size());

    std::vector<f32> spans;
    for (const renderer::LiveFitTransition& t : plan.transitions) {
      REQUIRE(t.texel + t.step_x + t.step_z < plan.texel_count);
      LiveHeightRange range = pyramid.texels[t.texel];
      for (const u32 at : {t.texel + t.step_x, t.texel + t.step_z, t.texel + t.step_z + t.step_x}) {
        range.lo = std::min(range.lo, pyramid.texels[at].lo);
        range.hi = std::max(range.hi, pyramid.texels[at].hi);
      }
      spans.push_back(std::max(t.error, std::max(range.hi - range.lo, 0.0f)));
    }
    LodTable planned(built.lod.data(), built.lod.data() + built.lod.size());
    std::vector<u32> parent_writes(planned.size(), 0u);
    std::vector<u32> own_writes(planned.size(), 0u);
    for (u32 r = 0; r < plan.transitions.size(); ++r) {
      const renderer::LiveFitTransition& t = plan.transitions[r];
      REQUIRE(t.first + t.below + t.children + t.made <= plan.refs.size());
      f32 value = spans[r];
      for (u32 k = 0; k < t.below; ++k) {
        const u32 under = plan.refs[t.first + k];
        REQUIRE(under < plan.transitions.size());
        CHECK(under != r);
        value = std::max(value, spans[under]);
      }
      for (u32 k = 0; k < t.children; ++k) {
        const u32 c = plan.refs[t.first + t.below + k] - k_first;
        REQUIRE(c < planned.size());
        planned[c].parent_error = value;
        ++parent_writes[c];
      }
      for (u32 k = 0; k < t.made; ++k) {
        const u32 c = plan.refs[t.first + t.below + t.children + k] - k_first;
        REQUIRE(c < planned.size());
        planned[c].own_error = value;
        ++own_writes[c];
      }
    }
    // Every word a transition names is written once, by it; a terminal parent and original
    // geometry's own error by nobody.
    for (u32 c = 0; c < built.lod.size(); ++c) {
      const geometry::ClusterLodDesc& lod = built.lod[c];
      CHECK(parent_writes[c] == (lod.parent_error < geometry::k_lod_terminal_error ? 1u : 0u));
      CHECK(own_writes[c] ==
            (lod.level != 0 && lod.own_error < geometry::k_lod_terminal_error ? 1u : 0u));
    }
    const LodTable rule = rule_table(grid, state, built);
    CHECK(std::memcmp(planned.data(), rule.data(),
                      planned.size() * sizeof(geometry::ClusterLodDesc)) == 0);
    MESSAGE(std::string(body.name) << ": " << built.lod.size() << " clusters, "
                                   << plan.transitions.size() << " transitions, "
                                   << plan.refs.size() << " refs");
  }
}

TEST_CASE("live fit: a body built at one level has nothing to fit, and a plan's refusals") {
  const LiveLevelGrid grid = fit_grid(32, 32, 0.5f);
  geometry::ClusterLodMesh built;
  Vector<u32> indices;
  build_body(grid, true, built, indices);
  renderer::LiveFitPlan plan;
  std::string error;
  REQUIRE_MESSAGE(renderer::build_live_fit_plan(
                      renderer::LiveFitSource{gfx_grid(grid), table_of(built), 0}, plan, &error),
                  error);
  CHECK(plan.transitions.empty());
  CHECK(plan.refs.empty());
  gfx::WaterLiveGrid none = gfx_grid(grid);
  none.nx = 0;
  const renderer::LiveFitSource no_cells{none, table_of(built), 0};
  CHECK_FALSE(renderer::build_live_fit_plan(no_cells, plan, &error));
  CHECK(error.find("no cells") != std::string::npos);
  gfx::WaterLiveGrid wide = gfx_grid(grid);
  wide.nx = 40000;
  wide.ny = 2;
  const renderer::LiveFitSource too_wide{wide, table_of(built), 0};
  CHECK_FALSE(renderer::build_live_fit_plan(too_wide, plan, &error));
  CHECK(error.find("over 32768 cells") != std::string::npos);
}

// The texels each transition reads, against the rule's own cover of the same sphere. No cover of
// the bodies above is as wide as a texel exactly, where one level more or less is the boundary, so
// these spheres are made to be: at a cell's middle with a radius of k and a half cells, a cover
// that meets no edge is 2k + 4 cells wide.
TEST_CASE("live fit: a transition reads the rule's own cover, one a texel wide exactly too") {
  for (const LiveLevelGrid& grid : {dam_grid(), fit_grid(61, 37, 0.25f)}) {
    CAPTURE(grid.nx);
    const State state = state_of(grid, Kind::Still);
    LiveLevelPyramid pyramid;
    std::string error;
    REQUIRE_MESSAGE(build_live_level_pyramid(grid, state.bed, state.depth, pyramid, &error), error);
    // One cluster a sphere, its parent's: a transition with one child each.
    LodTable table;
    u32 exact = 0;
    for (u32 k = 0; k < 40; ++k) {
      const bool power = std::has_single_bit(2 * k + 4);
      for (u32 z = 0; z < grid.nz; z += 5) {
        for (u32 x = 0; x < grid.nx; x += 7) {
          geometry::ClusterLodDesc lod{};
          lod.parent = Vec4{grid.origin_x + (static_cast<f32>(x) + 0.5f) * grid.cell_m, 0.0f,
                            grid.origin_z + (static_cast<f32>(z) + 0.5f) * grid.cell_m,
                            (static_cast<f32>(k) + 0.5f) * grid.cell_m};
          lod.parent_error = 0.01f;
          table.push_back(lod);
          if (power && x > k && x + k + 2 < grid.nx && z > k && z + k + 2 < grid.nz) ++exact;
        }
      }
    }
    CHECK(exact > 0u);
    renderer::LiveFitPlan plan;
    const renderer::LiveFitSource source{gfx_grid(grid), {table.data(), table.size()}, 0};
    REQUIRE_MESSAGE(renderer::build_live_fit_plan(source, plan, &error), error);
    REQUIRE(plan.transitions.size() == table.size());
    u32 differing = 0;
    for (const renderer::LiveFitTransition& t : plan.transitions) {
      REQUIRE(t.children == 1u);
      const Vec4 sphere = table[plan.refs[t.first + t.below]].parent;
      const LiveLevelCover cover = live_level_cover(grid, pyramid, sphere);
      const u32 width = pyramid.width[cover.level];
      const bool same = t.texel == pyramid.first[cover.level] + cover.z0 * width + cover.x0 &&
                        t.step_x == cover.x1 - cover.x0 &&
                        t.step_z == (cover.z1 - cover.z0) * width;
      differing += same ? 0u : 1u;
    }
    MESSAGE(table.size() << " covers, " << exact << " of them a texel wide exactly");
    CHECK(differing == 0u);
  }
}

// The rule's own cut of a dam's break, which the device case below asks of the card's table: coarse
// where the ground is one height, the finest level under the front, wherever it has got to.
TEST_CASE("live fit: a dam's cut is coarse away from its front and never over it") {
  const LiveLevelGrid grid = dam_grid();
  for (const u32 front : {21u, 45u}) {
    CAPTURE(front);
    geometry::ClusterLodMesh dam;
    Vector<u32> indices;
    build_body(grid, false, dam, indices);
    const LodTable rule = rule_table(grid, state_of(grid, Kind::Dam, front), dam);
    for (u32 c = 0; c < dam.lod.size(); ++c)
      dam.lod[c] = rule[c];
    const FrontCut cut = cut_at_front(grid, dam, front);
    MESSAGE("front at column " << front << ": " << cut.drawn << " clusters drawn of "
                               << dam.level_cluster_counts[0] << " finest, " << cut.coarse
                               << " coarse, " << cut.over_front << " of those over the front");
    CHECK(cut.coarse > 0u);
    CHECK(cut.over_front == 0u);
  }
}

// One mesh drawn as two live bodies has one slice of the table and two states to fit it to. It is
// fitted to neither: its plan writes the terminal error to every transition, so its cut is the
// finest level at any threshold, which is what the switch off draws. A body with a mesh of its own
// beside them is fitted as ever.
TEST_CASE("live fit: two bodies on one mesh draw its finest level, and a third is still fitted") {
  const LiveLevelGrid grid = fit_grid(64, 64, 0.5f);
  geometry::ClusterLodMesh built;
  Vector<u32> indices;
  build_body(grid, false, built, indices);
  const u32 count = built.lod.size();
  Vector<renderer::LiveFitSource> sources;
  Vector<u32> live;
  for (const u32 first : {0u, count, 0u}) {
    live.push_back(sources.size() + 4u);
    sources.push_back(renderer::LiveFitSource{gfx_grid(grid), table_of(built), first});
  }
  CHECK(renderer::share_live_fit_sources(sources, live) == 1u);
  REQUIRE(sources.size() == 2u);
  REQUIRE(live.size() == 2u);
  CHECK(live[0] == 4u);
  CHECK(live[1] == 5u);
  CHECK(sources[0].finest);
  CHECK_FALSE(sources[1].finest);
  CHECK(sources[1].first_cluster == count);
  // Nothing shared: nothing moves.
  CHECK(renderer::share_live_fit_sources(sources, live) == 0u);
  CHECK(sources.size() == 2u);

  renderer::LiveFitPlan plan;
  std::string error;
  REQUIRE_MESSAGE(renderer::build_live_fit_plan(sources[0], plan, &error), error);
  CHECK_FALSE(plan.transitions.empty());
  for (const renderer::LiveFitTransition& t : plan.transitions) {
    // The shader's value is the larger of this and any span, so it is this.
    CHECK(t.error == geometry::k_lod_terminal_error);
    for (u32 k = 0; k < t.children; ++k)
      built.lod[plan.refs[t.first + t.below + k]].parent_error = t.error;
    for (u32 k = 0; k < t.made; ++k)
      built.lod[plan.refs[t.first + t.below + t.children + k]].own_error = t.error;
  }
  for (const f32 threshold : {1e-30f, 1.0f, 1e30f}) {
    Vector<u32> cut;
    CHECK(geometry::select_lod_raw(built, threshold, cut) == built.level_cluster_counts[0]);
    for (const u32 c : cut)
      CHECK(built.lod[c].level == 0u);
  }
}

// The shader against the rule: two bodies of different sides in one table, between slices that
// belong to neither (a rigid mesh's), under two states each, the second recorded over what the
// first left. The pass alone, on a table the case can read; no scene and no picture.
TEST_CASE("live fit: the card's table is the rule's, and a rigid mesh's slice does not move") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  constexpr u32 k_bodies = 2;
  constexpr u32 k_rigid = 24;  // rows in front of, between and behind the bodies'
  const LiveLevelGrid grids[k_bodies] = {dam_grid(), fit_grid(61, 37, 0.25f)};
  const State states[2][k_bodies] = {
      {state_of(grids[0], Kind::Dam, 21), state_of(grids[1], Kind::Bowl)},
      {state_of(grids[0], Kind::Dam, 45), state_of(grids[1], Kind::Still)}};
  geometry::ClusterLodMesh built[k_bodies];
  Vector<u32> indices[k_bodies];
  LodTable table;
  const auto add_rigid = [&table] {
    for (u32 i = 0; i < k_rigid; ++i) {
      geometry::ClusterLodDesc row{};
      const f32 f = static_cast<f32>(i + 1);
      row.own = Vec4{f, 2.0f * f, 3.0f * f, 0.5f};
      row.parent = Vec4{f, f, f, 1.5f};
      row.own_error = 0.01f * f;
      row.parent_error = 0.02f * f;
      row.level = i % 3;
      row.group = i;
      table.push_back(row);
    }
  };
  u32 first[k_bodies] = {};
  add_rigid();
  for (u32 b = 0; b < k_bodies; ++b) {
    build_body(grids[b], false, built[b], indices[b]);
    first[b] = static_cast<u32>(table.size());
    table.insert(table.end(), built[b].lod.data(), built[b].lod.data() + built[b].lod.size());
    add_rigid();
  }

  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const u64 table_bytes = u64{table.size()} * sizeof(geometry::ClusterLodDesc);
  gfx::BufferResource lods;
  REQUIRE_MESSAGE(gfx::create_buffer(device, table_bytes, k_usage, true, lods, &error), error);
  std::memcpy(lods.mapped, table.data(), table_bytes);
  gfx::BufferResource planes[k_bodies];
  gfx::BufferResource records;
  REQUIRE_MESSAGE(gfx::create_buffer(device, k_bodies * sizeof(gfx::WaterLiveGrid), k_usage, true,
                                     records, &error),
                  error);
  std::vector<renderer::LiveFitSource> sources;
  u64 addresses[k_bodies] = {};
  for (u32 b = 0; b < k_bodies; ++b) {
    const u64 cells = u64{grids[b].nx} * grids[b].nz;
    REQUIRE_MESSAGE(gfx::create_buffer(device, 2 * cells * sizeof(f32), k_usage, true, planes[b],
                                       &error),
                    error);
    const gfx::WaterLiveGrid record =
        gfx_grid(grids[b], planes[b].address, planes[b].address + cells * sizeof(f32));
    std::memcpy(static_cast<u8*>(records.mapped) + b * sizeof(record), &record, sizeof(record));
    addresses[b] = records.address + b * sizeof(record);
    sources.push_back(renderer::LiveFitSource{record, table_of(built[b]), first[b]});
  }

  gfx::ShaderLibrary shaders;
  REQUIRE_MESSAGE(shaders.create(&device, &error), error);
  renderer::add_live_fit_shader(shaders);
  const gfx::Shader* module = shaders.get("live_fit", &error);
  REQUIRE_MESSAGE(module != nullptr, error);
  renderer::LiveFitPipelines pipelines;
  struct Entry {
    const char* name;
    gfx::ComputePipeline* out;
  };
  for (const Entry& e : {Entry{"live_fit_pyramid_main", &pipelines.pyramid},
                         Entry{"live_fit_spans_main", &pipelines.spans},
                         Entry{"live_fit_write_main", &pipelines.write}}) {
    REQUIRE_MESSAGE(gfx::create_compute_pipeline(device, module->module, e.name, {},
                                                 sizeof(renderer::LiveFitPush), *e.out, &error),
                    error);
  }
  renderer::LiveFitPass pass;
  REQUIRE_MESSAGE(pass.create(device, {sources.data(), sources.size()}, &error), error);
  REQUIRE(pass.body_count() == k_bodies);
  MESSAGE("two bodies' plans and scratch: " << pass.device_bytes() << " bytes");
  {
    gfx::RenderGraph graph(device);
    // The third recording repeats the second: a steady one, which allocates nothing.
    for (u32 round = 0; round < 3; ++round) {
      CAPTURE(round);
      const State(&now)[k_bodies] = states[std::min(round, 1u)];
      for (u32 b = 0; b < k_bodies; ++b) {
        const u64 bytes = u64{now[b].depth.size()} * sizeof(f32);
        std::memcpy(planes[b].mapped, now[b].depth.data(), bytes);
        std::memcpy(static_cast<u8*>(planes[b].mapped) + bytes, now[b].bed.data(), bytes);
      }
      renderer::LiveFitPass::Frame frame;
      frame.graph = &graph;
      frame.pipelines = pipelines;
      frame.grids = {addresses, k_bodies};
      frame.lods = &lods;
      const u64 allocations = mem::allocations_on_thread();
      const u64 buffers = gfx::buffers_created_on_thread();
      const gfx::RgBuffer written = pass.record(frame);
      if (round == 2) {
        CHECK(mem::allocations_on_thread() == allocations);
        CHECK(gfx::buffers_created_on_thread() == buffers);
      }
      CHECK(written.valid());
      REQUIRE_MESSAGE(graph.compile(&error), error);
      REQUIRE_MESSAGE(gfx::submit_immediate(
                          device, [&graph](gfx::CommandList cb) { graph.execute(cb); }, &error),
                      error);
      graph.reset();

      LodTable got(table.size());
      std::memcpy(got.data(), lods.mapped, table_bytes);
      const std::span<const geometry::ClusterLodDesc> all(got);
      for (u32 b = 0; b < k_bodies; ++b) {
        CAPTURE(b);
        const LodTable rule = rule_table(grids[b], now[b], built[b]);
        const auto slice = all.subspan(first[b], rule.size());
        CHECK(differing_rows(slice, rule) == 0u);
        // Crack-free and in order by the table's own words, whatever the floats: the geometry's
        // check, over the card's errors.
        geometry::ClusterLodMesh fitted;
        build_body(grids[b], false, fitted, indices[b]);
        for (u32 c = 0; c < fitted.lod.size(); ++c)
          fitted.lod[c] = slice[c];
        CHECK_MESSAGE(geometry::validate_cluster_lod(fitted, indices[b], &error), error);
      }
      // Every row that is no body's, to the byte.
      u32 moved = 0;
      for (u32 i = 0; i < table.size(); ++i) {
        const bool of_a_body = (i >= first[0] && i < first[0] + built[0].lod.size()) ||
                               (i >= first[1] && i < first[1] + built[1].lod.size());
        if (!of_a_body && std::memcmp(&got[i], &table[i], sizeof(table[i])) != 0) ++moved;
      }
      CHECK(moved == 0u);
      // The dam's front keeps its cells wherever it has got to: no cluster a tenth of a metre's
      // cut draws above the finest level has water and dry floor under its own sphere.
      geometry::ClusterLodMesh dam;
      build_body(grids[0], false, dam, indices[0]);
      for (u32 c = 0; c < dam.lod.size(); ++c)
        dam.lod[c] = got[first[0] + c];
      const FrontCut cut = cut_at_front(grids[0], dam, round == 0 ? 21u : 45u);
      CHECK(cut.drawn > 0u);
      CHECK(cut.coarse > 0u);
      CHECK(cut.over_front == 0u);
    }
  }
  pass.destroy(device);
  CHECK(pass.body_count() == 0u);
  for (gfx::ComputePipeline* p : {&pipelines.pyramid, &pipelines.spans, &pipelines.write})
    gfx::destroy_compute_pipeline(device, *p);
  shaders.destroy();
  for (gfx::BufferResource& plane : planes)
    gfx::destroy_buffer(device, plane);
  gfx::destroy_buffer(device, records);
  gfx::destroy_buffer(device, lods);
  device.destroy();
}

#if ENGINE_WATER_TESTS_DUNES

namespace {

// A tunable set for a scope and put back.
struct FitSwitch {
  tunables::Tunable* tunable = tunables::find("renderer.water.live_levels");
  std::string previous;
  explicit FitSwitch(bool on) {
    REQUIRE(tunable != nullptr);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(on ? "true" : "false"));
  }
  ~FitSwitch() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  FitSwitch(const FitSwitch&) = delete;
  FitSwitch& operator=(const FitSwitch&) = delete;
};

constexpr u32 k_cells = 64;  // a side of either body, half a metre each
constexpr u32 k_width = 320;
constexpr u32 k_height = 200;

// Flat ground at y = 0 with two grid bodies on it, 32 m a side and 8 m apart: a west one the case
// keeps still and an east one a front crosses.
constexpr const char* k_two_bodies = R"({
  "format": "engine.scene.v1",
  "name": "live-fit-two",
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "west", "level_m": 0.4,
             "shape": {"grid": {"corner": [-36, 0, -16], "nx": 64, "nz": 64, "cell_m": 0.5}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0},
            {"name": "east", "level_m": 0.4,
             "shape": {"grid": {"corner": [4, 0, -16], "nx": 64, "nz": 64, "cell_m": 0.5}},
             "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}]
})";

// Reads and loads that scene as the switch stands, its built meshes under the case's own root.
void load_two_bodies(const test::TempDir& tmp, renderer::SceneData& data) {
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << k_two_bodies;
  }
  renderer::SceneDesc desc;
  desc.ddc = tmp.file("ddc");
  std::string error;
  REQUIRE_MESSAGE(renderer::read_scene_file(path, desc, error), error);
  REQUIRE_MESSAGE(renderer::load_scene(desc, data, error), error);
}

// What one frame drew.
struct Drawn {
  renderer::CapturedFrame frame;
  u32 vertices = 0;  // the deformed-vertex pool's, for the cut
};

// The scene drawn once per east state, in turn, by one renderer: a later picture is one whose
// state changed under the levels the earlier one fitted. False with `why` where the device cannot.
struct Rig {
  bool on = false;
  renderer::FrameDesc frame;
  std::vector<State> east;
};
bool draw(const gfx::Device& device, const test::TempDir& tmp, const Rig& rig,
          std::vector<Drawn>& out, std::string& why) {
  const FitSwitch levels(rig.on);
  renderer::SceneData data;
  load_two_bodies(tmp, data);
  renderer::RenderSettings settings;
  settings.shadows = renderer::ShadowMode::Off;
  renderer::ResolvedSettings resolved;
  renderer::resolve_settings(settings, device.features(), &data, resolved);
  const renderer::RenderAvailability availability =
      renderer::check_availability(resolved, device.features());
  if (availability != renderer::RenderAvailability::Ok) {
    why = renderer::unavailable_reason(availability, device);
    return false;
  }
  std::string error;
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  const LiveLevelGrid grid = fit_grid(k_cells, k_cells, 0.5f);
  const State west = state_of(grid, Kind::Still);
  constexpr u64 k_bytes = u64{k_cells} * k_cells * sizeof(f32);
  gfx::BufferResource west_depth;
  gfx::BufferResource bed;
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, west.depth.data(), k_bytes, k_usage, west_depth, &error), error);
  REQUIRE_MESSAGE(gfx::upload_buffer(device, west.bed.data(), k_bytes, k_usage, bed, &error),
                  error);
  std::vector<gfx::BufferResource> east(rig.east.size());
  for (usize s = 0; s < east.size(); ++s)
    REQUIRE_MESSAGE(gfx::upload_buffer(device, rig.east[s].depth.data(), k_bytes, k_usage, east[s],
                                       &error),
                    error);
  {
    renderer::GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.water_live_count() == 2);
    REQUIRE(scene.set_water_live_source(0, west_depth.address, bed.address));
    renderer::SceneRenderer scene_renderer;
    renderer::SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    REQUIRE_MESSAGE(scene_renderer.create(device, scene, resolved, rd, &error), error);
    // The switch as the scene was read decides, and it decides everything: with it off no body is
    // fitted, and no pipeline of the pass is among those the renderer made.
    CHECK(renderer::live_fit_bodies(scene, nullptr, nullptr) == (rig.on ? 2u : 0u));
    CHECK(scene_renderer.pipeline_facts().live_fit == rig.on);
    u32 listed = 0;
    for (const renderer::ScenePipeline& p : scene_renderer.pipeline_list())
      listed += p.shader == "live_fit" ? 1u : 0u;
    CHECK(listed == (rig.on ? 3u : 0u));
    renderer::FrameDesc frame = rig.frame;
    for (usize s = 0; s < east.size(); ++s) {
      REQUIRE(scene.set_water_live_source(1, east[s].address, bed.address));
      // The pool's count is one frame late, so the state is drawn a few times before it is read.
      for (u32 k = 0; k < 3; ++k) {
        REQUIRE_MESSAGE(scene_renderer.render_offscreen(frame, &error), error);
        ++frame.frame_index;
      }
      renderer::CaptureChannels channels;
      channels.ids = true;
      channels.depth = true;
      Drawn drawn;
      REQUIRE_MESSAGE(scene_renderer.capture(frame, channels, drawn.frame, &error), error);
      ++frame.frame_index;
      CHECK(scene_renderer.stats().deform_overflow_entries == 0u);
      drawn.vertices = scene_renderer.stats().deform_vertices;
      out.push_back(std::move(drawn));
    }
  }
  for (gfx::BufferResource& buffer : east)
    gfx::destroy_buffer(device, buffer);
  gfx::destroy_buffer(device, bed);
  gfx::destroy_buffer(device, west_depth);
  return true;
}

// The bodies are the scene's first two instances, west then east (the ground is the last).
struct Apart {
  u32 body = 0;    // pixels the finest picture gives the instance
  u32 moved = 0;   // pixels one picture gives it and the other does not
  u32 beyond = 0;  // pixels both give it, their distances further apart than the threshold allows
  f64 worst = 0.0;  // the largest distance apart, over what is allowed
};
Apart compare(const renderer::CapturedFrame& finest, const renderer::CapturedFrame& fitted,
              u32 instance, f32 znear, f32 fov_y) {
  Apart out;
  const f64 pixel = 2.0 * std::tan(0.5 * static_cast<f64>(fov_y)) / static_cast<f64>(k_height);
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const bool a = finest.depth[p] > 0.0f && finest.ids[p * renderer::k_id_words] == instance;
    const bool b = fitted.depth[p] > 0.0f && fitted.ids[p * renderer::k_id_words] == instance;
    out.body += a ? 1u : 0u;
    if (a != b) ++out.moved;
    if (!a || !b) continue;
    const f64 da = static_cast<f64>(znear) / static_cast<f64>(finest.depth[p]);
    const f64 db = static_cast<f64>(znear) / static_cast<f64>(fitted.depth[p]);
    // A pixel's own size there is what the threshold lets a height be wrong by, and at the cases'
    // slants (about 30 degrees over the water) twice that along the ray; twice again for the slope
    // of the water itself.
    const f64 over = std::abs(da - db) / (4.0 * pixel * std::max(da, db));
    out.worst = std::max(out.worst, over);
    if (over > 1.0) ++out.beyond;
  }
  return out;
}

}  // namespace

// Off is the scene as it was: the body's file at one level, its generator's word. On, the same
// file is built with its levels under another key, so one derived-data root holds both and neither
// load is handed the other's. No device.
TEST_CASE("live fit: the switch is read with the scene and decides the body's build") {
  const test::TempDir tmp("live_fit_reader");
  REQUIRE(tmp.ok());
  u32 finest_clusters[2] = {};
  for (const bool on : {false, true, false}) {
    CAPTURE(on);
    const FitSwitch levels(on);
    renderer::SceneData data;
    load_two_bodies(tmp, data);
    u32 bodies = 0;
    for (u32 m = 0; m < data.mesh_info.size(); ++m) {
      if (!data.mesh_info[m].water.has_value()) continue;
      REQUIRE(bodies < 2u);
      CHECK(data.mesh_info[m].water->live_levels == on);
      CHECK(data.mesh_info[m].finest_only == !on);
      const geometry::ClusterMeshPart& part = data.parts[m];
      u32 finest = 0;
      u32 coarser = 0;
      f32 least = geometry::k_lod_terminal_error;  // the builder's own errors, which a still body
      f32 most = 0.0f;                             // keeps: how near it still draws every cell
      for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c) {
        const geometry::ClusterLodDesc& lod = data.lod.lod[c];
        ++(lod.level == 0 ? finest : coarser);
        if (lod.level == 0) continue;
        least = std::min(least, lod.own_error);
        most = std::max(most, lod.own_error);
      }
      if (on)
        MESSAGE("W241 figure built-errors: " << finest << " finest clusters, " << coarser
                                             << " coarser, their errors " << least << " to " << most
                                             << " m");
      CHECK((coarser > 0u) == on);
      // The finest level is the same clusters either way (geometry's cluster_lod_tests.cpp, "a mesh
      // built at one level draws its leaves at any threshold").
      if (finest_clusters[bodies] == 0) finest_clusters[bodies] = finest;
      CHECK(finest == finest_clusters[bodies]);
      ++bodies;
    }
    CHECK(bodies == 2u);
  }
}

// Far off, where a pixel is over a metre and no state of these bodies spans as much, both bodies
// coarsen, and the still one is the same surface where the finest level draws it. The east body's
// shoreline is a crossing of two surfaces, which a height wrong by less than a pixel may move by
// more than one along a shallow bed, so what it moved is said and not held.
TEST_CASE("live fit: far bodies draw fewer pool vertices, and the still one the same surface") {
  const test::TempDir tmp("live_fit_far");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  Rig rig;
  rig.frame.camera.position = WorldPos{0.0, 120.0, 200.0};
  rig.frame.camera.target = WorldPos{0.0, 0.4, 0.0};
  rig.east.push_back(state_of(fit_grid(k_cells, k_cells, 0.5f), Kind::Dam, 30));
  std::vector<Drawn> off;
  std::vector<Drawn> on;
  std::string why;
  bool drew = draw(device, tmp, rig, off, why);
  rig.on = true;
  drew = drew && draw(device, tmp, rig, on, why);
  device.destroy();
  if (!drew) {
    MESSAGE("not drawn here: " << why);
    return;
  }
  const f32 znear = rig.frame.camera.znear;
  const f32 fov_y = rig.frame.camera.fov_y;
  const Apart west = compare(off[0].frame, on[0].frame, 0, znear, fov_y);
  const Apart east = compare(off[0].frame, on[0].frame, 1, znear, fov_y);
  MESSAGE("W241 figure far-bodies-pool: " << off[0].vertices << " vertices off, "
                                          << on[0].vertices << " on");
  MESSAGE("W241 figure far-bodies-moved: west " << west.moved << " of " << west.body
                                                << " px, worst " << west.worst << "; east "
                                                << east.moved << " of " << east.body
                                                << " px, worst " << east.worst);
  // The rule gives fewer and not how many fewer: the still body spans nothing, so it coarsens.
  CHECK(on[0].vertices > 0u);
  CHECK(on[0].vertices < off[0].vertices);
  // Some of the west body is compared: 32 m a side at 233 m under a pixel of 1.2 m or so is about
  // 27 by 14 pixels.
  CHECK(west.body > 200u);
  // Its surface is one height in both, so no pixel both pictures give it is further than allowed;
  // what the outline's rounding moves is the figure above.
  CHECK(west.beyond == 0u);
}

// Near, where a pixel is a few centimetres: the east body's front, 0.35 m and more of height over
// one cell, keeps its cells where it stands, and keeps them where it stands next, twenty columns
// on, under one renderer. A table left at the first state's would call the second front's ground
// flat and cut it into ledges.
TEST_CASE("live fit: a front keeps its cells near the eye, and where it goes next") {
  const test::TempDir tmp("live_fit_front");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("renderer unavailable here: " << error);
    return;
  }
  Rig rig;
  rig.frame.camera.position = WorldPos{20.0, 9.0, 20.0};
  rig.frame.camera.target = WorldPos{20.0, 0.2, 2.0};
  for (const u32 front : {20u, 40u})
    rig.east.push_back(state_of(fit_grid(k_cells, k_cells, 0.5f), Kind::Dam, front));
  std::vector<Drawn> off;
  std::vector<Drawn> on;
  std::string why;
  bool drew = draw(device, tmp, rig, off, why);
  rig.on = true;
  drew = drew && draw(device, tmp, rig, on, why);
  device.destroy();
  if (!drew) {
    MESSAGE("not drawn here: " << why);
    return;
  }
  for (u32 s = 0; s < 2; ++s) {
    CAPTURE(s);
    const Apart east = compare(off[s].frame, on[s].frame, 1, rig.frame.camera.znear,
                               rig.frame.camera.fov_y);
    MESSAGE("W241 figure front-" << s << ": pool vertices " << off[s].vertices << " off, "
                                 << on[s].vertices << " on; " << east.moved << " of " << east.body
                                 << " px moved, worst " << east.worst);
    // The water is in view: ten metres of it or twenty across, from under twenty away.
    CHECK(east.body > k_width * k_height / 20u);
    CHECK(east.beyond == 0u);
  }
}

#endif  // ENGINE_WATER_TESTS_DUNES
