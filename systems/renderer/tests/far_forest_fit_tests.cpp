// The far forest's test of a coarsest form (R537; renderer.md, "A mesh its coarsest form does not
// stand for"; ADR-0059): a mesh's roots are held to the distance the far tile begins to be drawn
// from, by the ring forms' own rule, and counted; under `renderer.far_forest.unfit_as_ring_form` a
// mesh that fails, or that is too heavy to merge, is drawn as instances of its outermost ring form,
// parked and restored with its tile.
//
// Blocks of this test's own whose coarsest level states an error the case chooses, so each case
// asks the premise it rests on first. No capability and no device; the load's case needs the
// `authored` generator, as every streamed load does.
#include "../src/far_forest_build.h"
#include "far_forest_blocks.h"

#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/far_forest.h>
#include <systems/renderer/far_forest_handoff.h>
#include <systems/renderer/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <schemas/scene.h>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;
using namespace engine::renderer::far_blocks;

namespace {

constexpr f32 k_fit_tile_m = 64.0f;
constexpr f32 k_fit_hand_off_m = 1000.0f;  // where the far tile begins, in the direct cases
constexpr f32 k_fit_ring_m = 400.0f;       // the outermost ring's inner edge, which cuts its form
constexpr f32 k_fit_true_error_m = 0.5f;   // half a pixel at the hand-off
constexpr f32 k_fit_false_error_m = 7.0f;  // seven

// The cut a 1080-line view makes its ring forms with, at `distance_m`.
geometry::LodFormCut cut_at(f32 distance_m) {
  geometry::LodFormCut cut;
  cut.distance = distance_m;
  cut.proj_scale = k_default_form_proj_scale;
  cut.threshold_px = 1.0f;
  return cut;
}

// What the roots of `dag` are, and how many the engine's rule refuses at `distance_m` for an
// instance `scale` times the mesh.
struct Roots {
  u32 count = 0;
  u32 refused = 0;
  u32 triangles = 0;
  f32 error_m = 0.0f;  // the largest, mesh space
};
Roots roots_at(const geometry::ClusterLodMesh& dag, f32 distance_m, f32 scale) {
  const geometry::LodFormCut cut = cut_at(distance_m / scale);
  Roots out;
  for (u32 c = 0; c < dag.lod.size(); ++c) {
    const geometry::ClusterLodDesc& lod = dag.lod[c];
    if (lod.parent_error < geometry::k_lod_terminal_error) continue;
    ++out.count;
    out.triangles += dag.mesh.clusters[c].triangle_count;
    out.error_m = std::max(out.error_m, lod.own_error);
    if (!geometry::lod_acceptable_from(lod.own, lod.own_error, geometry::k_lod_terminal_error, cut))
      ++out.refused;
  }
  return out;
}

// What a load hands `build_far_forest`.
struct Rig {
  Vector<std::string> meshes;
  Vector<SceneMeshInfo> mesh_info;
  Vector<SourceMesh> sources;
  Vector<geometry::ClusterLodMesh> dags;
  Vector<FarForestFit> fits;
  Vector<FarForestInstance> instances;

  u32 add_mesh(const std::string& name, geometry::ClusterLodMesh dag) {
    const u32 index = dags.size();
    SourceMesh source;
    source.data.materials.push_back(assets::Material{});
    source.part_material.push_back(0);
    source.part_of_cluster.assign(dag.mesh.clusters.size(), 0u);
    SceneMeshInfo info;
    info.name = name;
    meshes.push_back(name);
    mesh_info.push_back(std::move(info));
    sources.push_back(std::move(source));
    dags.push_back(std::move(dag));
    fits.push_back(FarForestFit{});
    return index;
  }
  // `mesh`'s form for a ring whose inner edge is `k_fit_ring_m` out, as a mesh after the others.
  u32 add_ring_form(u32 mesh) {
    geometry::ClusterLodMesh form;
    Vector<u32> coverage;
    geometry::LodFormMap map;
    std::string error;
    REQUIRE_MESSAGE(geometry::extract_lod_form(dags[mesh], std::span<const u32>(),
                                               cut_at(k_fit_ring_m), form, coverage, map, &error),
                    error);
    const u32 index = add_mesh(mesh_info[mesh].name + " (ring)", std::move(form));
    fits[mesh].ring_form = index;
    return index;
  }
  // An instance of `mesh` in the world tile (x, 0), turned a little by its number.
  void place(u32 mesh, i32 x, u32 tint = 0) {
    const f32 n = static_cast<f32>(instances.size());
    FarForestInstance instance;
    instance.mesh = mesh;
    instance.transform = Transform3::identity();
    instance.transform.rotation = quat_from_axis_angle(Vec3::unit_y(), 0.3f * n);
    instance.tint = tint;
    instance.origin = WorldPos{static_cast<f64>(x) * static_cast<f64>(k_fit_tile_m) + 10.0 +
                                   7.0 * static_cast<f64>(instances.size()),
                               1.0, 20.0};
    instances.push_back(instance);
  }
};

struct Built {
  Vector<SceneInstance> prefix;
  FarForestData data;
  Vector<std::string> tiles;  // each tile's mesh, as its entry holds it
  Vector<SourceMesh> sources;
};
// Builds `rig`'s far forest behind a prefix of three instances, the rig left as it was.
void build(const Rig& rig, bool unfit_as_ring_form, const std::string& ddc, Built& out) {
  Vector<std::string> meshes = rig.meshes;
  Vector<SceneMeshInfo> mesh_info = rig.mesh_info;
  Vector<geometry::ClusterLodMesh> dags = rig.dags;
  Vector<u32> form_source;
  Vector<u8> form_rigid;
  out = Built{};
  out.sources = rig.sources;
  out.prefix.resize(3);
  FarForestOptions options;
  options.tile_size = k_fit_tile_m;
  options.ddc = ddc;
  options.cache = !ddc.empty();
  options.hand_off = cut_at(k_fit_hand_off_m);
  options.unfit_as_ring_form = unfit_as_ring_form;
  std::string error;
  REQUIRE_MESSAGE(
      build_far_forest(std::span<const FarForestInstance>(rig.instances.data(),
                                                          rig.instances.size()),
                       std::span<const FarForestFit>(rig.fits.data(), rig.fits.size()), options,
                       FarForestScene{meshes, mesh_info, out.sources, dags, form_source, form_rigid,
                                      out.prefix},
                       out.data, error),
      error);
  for (const FarForestTile& tile : out.data.tiles) {
    const Vector<u32>& parts = out.sources[tile.mesh].part_of_cluster;
    std::string bytes;
    far_tile_bytes(dags[tile.mesh], std::span<const u32>(parts.data(), parts.size()), bytes);
    out.tiles.push_back(std::move(bytes));
  }
}

bool parked(const SceneInstance& placement) {
  return instance_translation(placement, Mat4::identity()).y < 0.5 * k_far_park_depth_m;
}

// The mixed forest the cases share: tile 10 holds one of the block that passes and two of the one
// that fails, tile 11 one that fails, tile 12 one that passes.
struct Mixed {
  Rig rig;
  u32 passing = 0;
  u32 failing = 0;
  u32 form = 0;
};
void make_mixed(Mixed& out) {
  geometry::ClusterLodMesh passing;
  geometry::ClusterLodMesh failing;
  make_block(1, k_fit_true_error_m, passing);
  make_block(1, k_fit_false_error_m, failing);
  const Roots good = roots_at(passing, k_fit_hand_off_m, 1.0f);
  const Roots bad = roots_at(failing, k_fit_hand_off_m, 1.0f);
  REQUIRE_MESSAGE(good.count > 0, "the passing block has roots");
  REQUIRE_MESSAGE(good.error_m == k_fit_true_error_m, "whose error is the one it was built with");
  REQUIRE_MESSAGE(good.refused == 0, "every root of the passing block passes at the hand-off");
  REQUIRE_MESSAGE(bad.error_m == k_fit_false_error_m, "the failing block's root error is its own");
  REQUIRE_MESSAGE(bad.count > 0, "the failing block has roots");
  REQUIRE_MESSAGE(bad.refused == bad.count, "every root of the failing block fails there");
  REQUIRE_MESSAGE(good.triangles <= k_far_max_triangles, "the passing block is light enough");
  REQUIRE_MESSAGE(bad.triangles <= k_far_max_triangles, "and so is the failing one");
  out.passing = out.rig.add_mesh("passing", std::move(passing));
  out.failing = out.rig.add_mesh("failing", std::move(failing));
  (void)out.rig.add_ring_form(out.passing);
  out.form = out.rig.add_ring_form(out.failing);
  out.rig.place(out.passing, 10);
  out.rig.place(out.failing, 10);
  out.rig.place(out.failing, 11, 0x00400000u);
  out.rig.place(out.failing, 10);
  out.rig.place(out.passing, 12);
}

}  // namespace

TEST_CASE("far forest fit: a mesh whose roots pass is merged to the same bytes either way") {
  const test::TempDir tmp("renderer_far_fit_pass");
  REQUIRE(tmp.ok());
  geometry::ClusterLodMesh block;
  make_block(1, k_fit_true_error_m, block);
  const Roots roots = roots_at(block, k_fit_hand_off_m, 1.0f);
  REQUIRE_MESSAGE(roots.count > 0, "the block has roots");
  REQUIRE_MESSAGE(roots.refused == 0, "and every one passes at the hand-off's distance");
  Rig rig;
  const u32 mesh = rig.add_mesh("passing", std::move(block));
  (void)rig.add_ring_form(mesh);
  for (i32 x = 10; x < 13; ++x) {
    rig.place(mesh, x);
    rig.place(mesh, x);
  }
  Built off;
  Built on;
  build(rig, false, tmp.file("ddc"), off);
  build(rig, true, tmp.file("ddc"), on);
  REQUIRE(off.tiles.size() == 3u);
  CHECK(off.data.stats.cache_misses == 3u);
  // The setting is in no tile's key: the second build reads back what the first wrote.
  CHECK(on.data.stats.cache_hits == 3u);
  // And builds the same bytes itself.
  Built fresh;
  build(rig, true, std::string(), fresh);
  REQUIRE(on.tiles.size() == off.tiles.size());
  REQUIRE(fresh.tiles.size() == off.tiles.size());
  for (u32 t = 0; t < off.tiles.size(); ++t) {
    CAPTURE(t);
    CHECK(on.tiles[t] == off.tiles[t]);
    CHECK(fresh.tiles[t] == off.tiles[t]);
    CHECK(on.data.tiles[t].key == off.data.tiles[t].key);
    CHECK(on.data.tiles[t].instance == off.data.tiles[t].instance);
  }
  CHECK(on.prefix.size() == off.prefix.size());
  CHECK(on.data.stand_ins.empty());
  CHECK(on.data.stand_in_tiles.empty());
  for (const Built* built : {&off, &on}) {
    CHECK(built->data.stats.trees == 6u);
    CHECK(built->data.stats.unfit_meshes == 0u);
    CHECK(built->data.stats.unfit_instances == 0u);
    CHECK(built->data.stats.heavy_meshes == 0u);
    CHECK(built->data.stats.stand_ins == 0u);
  }
}

TEST_CASE("far forest fit: a mesh whose roots fail is counted, and stands for itself when asked") {
  Mixed mixed;
  make_mixed(mixed);
  Built off;
  Built on;
  build(mixed.rig, false, std::string(), off);
  build(mixed.rig, true, std::string(), on);
  for (const Built* built : {&off, &on}) {
    CHECK(built->data.stats.unfit_meshes == 1u);
    CHECK(built->data.stats.unfit_instances == 3u);
    CHECK(built->data.stats.heavy_meshes == 0u);
    CHECK(built->data.stats.skipped_heavy == 0u);
    CHECK(built->data.stats.worst_mesh == mixed.failing);
    CHECK(built->data.stats.worst_error_m == k_fit_false_error_m);
  }
  // Off: every instance is merged, as it always was.
  CHECK(off.data.stats.trees == 5u);
  CHECK(off.tiles.size() == 3u);
  CHECK(off.data.stand_ins.empty());
  CHECK(off.prefix.size() == 3u + 3u);
  // On: the three that fail follow the tiles in the prefix, each where the scene placed it.
  CHECK(on.data.stats.trees == 2u);
  CHECK(on.data.stats.stand_ins == 3u);
  CHECK(on.data.stats.left_merged == 0u);
  CHECK(on.data.stats.left_undrawn == 0u);
  REQUIRE(on.data.tiles.size() == 2u);
  CHECK(on.data.tiles[0].key == far_tile_key(10, 0));
  CHECK(on.data.tiles[1].key == far_tile_key(12, 0));
  REQUIRE(on.data.stand_ins.size() == 3u);
  REQUIRE(on.prefix.size() == 3u + 2u + 3u);
  const u32 placed[3] = {1, 3, 2};  // tile 10's two in the scene's order, then tile 11's
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    const FarStandIn& stand = on.data.stand_ins[k];
    const FarForestInstance& source = mixed.rig.instances[placed[k]];
    CHECK(stand.instance == 5u + k);
    CHECK(stand.mesh == mixed.form);
    CHECK(stand.tint == source.tint);
    const SceneInstance& drawn = on.prefix[stand.instance];
    CHECK(drawn.mesh == mixed.form);
    CHECK(drawn.transform == source.transform);
    CHECK(drawn.origin.x == source.origin.x);
    CHECK(drawn.origin.y == source.origin.y);
    CHECK(drawn.origin.z == source.origin.z);
    CHECK(drawn.collider == 0u);
  }
  REQUIRE(on.data.stand_in_tiles.size() == 2u);
  CHECK(on.data.stand_in_tiles[0].key == far_tile_key(10, 0));
  CHECK(on.data.stand_in_tiles[0].first == 0u);
  CHECK(on.data.stand_in_tiles[0].count == 2u);
  CHECK(on.data.stand_in_tiles[1].key == far_tile_key(11, 0));
  CHECK(on.data.stand_in_tiles[1].first == 2u);
  CHECK(on.data.stand_in_tiles[1].count == 1u);
  // The tiles that stay hold the passing block alone: what a scene without the other would merge.
  Rig alone = mixed.rig;
  alone.instances.clear();
  for (const FarForestInstance& instance : mixed.rig.instances)
    if (instance.mesh == mixed.passing) alone.instances.push_back(instance);
  Built expected;
  build(alone, false, std::string(), expected);
  REQUIRE(expected.tiles.size() == 2u);
  CHECK(on.tiles[0] == expected.tiles[0]);
  CHECK(on.tiles[1] == expected.tiles[1]);
  CHECK(on.tiles[0] != off.tiles[0]);
}

TEST_CASE("far forest fit: a mesh over the triangle limit is counted, and drawn only when asked") {
  geometry::ClusterLodMesh block;
  make_block(8, k_fit_true_error_m, block);
  const Roots roots = roots_at(block, k_fit_hand_off_m, 1.0f);
  REQUIRE_MESSAGE(roots.triangles > k_far_max_triangles, "the coarsest form is over the limit");
  REQUIRE_MESSAGE(roots.refused == 0, "and its error is no reason to leave it out");
  Rig rig;
  const u32 mesh = rig.add_mesh("heavy", std::move(block));
  const u32 form = rig.add_ring_form(mesh);
  rig.place(mesh, 10);
  rig.place(mesh, 11);
  Built off;
  Built on;
  build(rig, false, std::string(), off);
  build(rig, true, std::string(), on);
  for (const Built* built : {&off, &on}) {
    CHECK(built->data.stats.heavy_meshes == 1u);
    CHECK(built->data.stats.skipped_heavy == 2u);  // the count means what it meant
    CHECK(built->data.stats.unfit_meshes == 0u);
    CHECK(built->data.stats.trees == 0u);
    CHECK(built->data.tiles.empty());
  }
  // Off: nothing of it past the ring.
  CHECK(off.data.empty());
  CHECK(off.prefix.size() == 3u);
  // On: two stand-ins and no tile, which is a far forest all the same.
  CHECK_FALSE(on.data.empty());
  REQUIRE(on.data.stand_ins.size() == 2u);
  CHECK(on.data.stand_ins[0].mesh == form);
  CHECK(on.data.stand_ins[1].mesh == form);
  CHECK(on.prefix.size() == 5u);
  // What stands in is not left: a mesh drawn by its form and counted undrawn too would say both.
  CHECK(on.data.stats.left_undrawn == 0u);
  CHECK(on.data.stats.left_merged == 0u);
  FarForestHandOff handoff;
  handoff.reset(&on.data);
  REQUIRE(handoff.active());
  CHECK(handoff.drawn_count() == 0u);
  const DynamicBlock held[] = {{far_tile_key(11, 0), 0, 1, 2}};
  REQUIRE(handoff.hand_over(std::span<const DynamicBlock>(held, 1)) == 1u);
  CHECK(handoff.indices()[0] == on.data.stand_ins[1].instance);
  CHECK(parked(handoff.placements()[0]));
  // With no form to stand in with it draws nothing, as with the setting off, and is counted so.
  rig.fits[mesh].ring_form = k_no_stand_in_form;
  Built left;
  build(rig, true, std::string(), left);
  CHECK(left.data.empty());
  CHECK(left.data.stats.left_undrawn == 2u);
  CHECK(left.data.stats.left_merged == 0u);
}

TEST_CASE("far forest fit: the distance is taken into the mesh's units by its largest instance") {
  // Half a metre passes at 1,000 m; on a mesh placed at three times its size it is a metre and a
  // half, and does not.
  geometry::ClusterLodMesh block;
  make_block(1, k_fit_true_error_m, block);
  REQUIRE_MESSAGE(roots_at(block, k_fit_hand_off_m, 1.0f).refused == 0, "it passes at its size");
  const Roots large = roots_at(block, k_fit_hand_off_m, 3.0f);
  REQUIRE_MESSAGE(large.refused == large.count, "and fails at three times it");
  Rig rig;
  const u32 mesh = rig.add_mesh("block", std::move(block));
  (void)rig.add_ring_form(mesh);
  rig.place(mesh, 10);
  rig.place(mesh, 11);
  rig.instances[1].transform.scale = Vec3{3.0f, 3.0f, 3.0f};
  rig.fits[mesh].scale_max = 3.0f;
  Built off;
  build(rig, false, std::string(), off);
  CHECK(off.data.stats.unfit_meshes == 1u);
  CHECK(off.data.stats.unfit_instances == 2u);  // the verdict is the mesh's, as a ring form's is
  CHECK(off.data.stats.worst_error_m == 3.0f * k_fit_true_error_m);
  CHECK(off.data.stats.trees == 2u);
}

TEST_CASE("far forest fit: a mesh with no form that may stand still is left as it was") {
  Mixed mixed;
  make_mixed(mixed);
  Built off;
  build(mixed.rig, false, std::string(), off);
  // Its ring form carries the motion contract, which the prefix would pose; or it has none.
  for (u32 way = 0; way < 2; ++way) {
    CAPTURE(way);
    Rig rig = mixed.rig;
    if (way == 0) {
      rig.sources[mixed.form].motion_parts.resize(1);
      rig.sources[mixed.form].motion_vertices.resize(1);
      REQUIRE_MESSAGE(rig.sources[mixed.form].has_motion(), "the form carries the contract");
    } else {
      rig.fits[mixed.failing].ring_form = k_no_stand_in_form;
    }
    Built on;
    build(rig, true, std::string(), on);
    CHECK(on.data.stats.unfit_instances == 3u);
    CHECK(on.data.stats.left_merged == 3u);
    CHECK(on.data.stats.left_undrawn == 0u);
    CHECK(on.data.stand_ins.empty());
    CHECK(on.prefix.size() == off.prefix.size());
    REQUIRE(on.tiles.size() == off.tiles.size());
    for (u32 t = 0; t < off.tiles.size(); ++t)
      CHECK(on.tiles[t] == off.tiles[t]);
  }
}

TEST_CASE("far forest fit: the hand-off parks and restores a tile's stand-ins whole, with it") {
  Mixed mixed;
  make_mixed(mixed);
  Built on;
  build(mixed.rig, true, std::string(), on);
  REQUIRE(on.data.tiles.size() == 2u);
  REQUIRE(on.data.stand_in_tiles.size() == 2u);
  REQUIRE(on.data.stand_in_tiles[0].key == on.data.tiles[0].key);
  FarForestHandOff handoff;
  handoff.reset(&on.data);
  CHECK(handoff.drawn_count() == 2u);
  CHECK(handoff.stand_ins_drawn(0));
  CHECK(handoff.stand_ins_drawn(1));
  CHECK_FALSE(handoff.stand_ins_drawn(2));
  // The tail holds tile 10 with instances, and tile 11 with none.
  const DynamicBlock ten[] = {{far_tile_key(10, 0), 0, 3, 2}, {far_tile_key(11, 0), 3, 0, 2}};
  REQUIRE(handoff.hand_over(std::span<const DynamicBlock>(ten, 2)) == 3u);
  CHECK(handoff.indices()[0] == on.data.tiles[0].instance);
  CHECK(handoff.indices()[1] == on.data.stand_ins[0].instance);
  CHECK(handoff.indices()[2] == on.data.stand_ins[1].instance);
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    CHECK(handoff.placements()[k].mesh == on.prefix[handoff.indices()[k]].mesh);
    CHECK(parked(handoff.placements()[k]));
  }
  handoff.commit();
  CHECK_FALSE(handoff.drawn(0));
  CHECK_FALSE(handoff.stand_ins_drawn(0));
  CHECK(handoff.stand_ins_drawn(1));
  CHECK(handoff.hand_over(std::span<const DynamicBlock>(ten, 2)) == 0u);
  // A move that is not committed, as a refused one is not, leaves what is drawn as it was.
  const DynamicBlock eleven[] = {{far_tile_key(11, 0), 0, 1, 2}};
  CHECK(handoff.hand_over(std::span<const DynamicBlock>(eleven, 1)) == 4u);
  CHECK_FALSE(handoff.stand_ins_drawn(0));
  CHECK(handoff.stand_ins_drawn(1));
  // And with an empty tail the whole run is back where the scene placed it.
  REQUIRE(handoff.hand_over(std::span<const DynamicBlock>()) == 3u);
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    const SceneInstance& was = on.prefix[handoff.indices()[k]];
    const SceneInstance& back = handoff.placements()[k];
    CHECK(back.mesh == was.mesh);
    CHECK(back.transform == was.transform);
    CHECK(back.origin.x == was.origin.x);
    CHECK(back.origin.y == was.origin.y);
    CHECK(back.origin.z == was.origin.z);
  }
  handoff.commit();
  CHECK(handoff.drawn_count() == 2u);
  CHECK(handoff.stand_ins_drawn(0));
}

namespace {

// The triangles of every cluster of a loaded mesh, all its levels.
u32 triangles_of(const SceneData& scene, u32 mesh) {
  const geometry::ClusterMeshPart& part = scene.parts[mesh];
  u32 triangles = 0;
  for (u32 c = part.first_cluster; c < part.first_cluster + part.cluster_count; ++c)
    triangles += scene.lod.mesh.clusters[c].triangle_count;
  return triangles;
}

}  // namespace

TEST_CASE("far forest fit: a streamed load stands in the outermost ring's form, off by default") {
  if (scene_gen::GeneratorRegistry::global().find_placement("authored") == nullptr) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_fit_load");
  REQUIRE(tmp.ok());
  // Rings to nine tiles of 32 m: the nearest an observer comes to an origin past them is nine
  // tiles less half a tile's diagonal and the quarter tile of a step between two updates
  // (`ring_floor_m`).
  constexpr f32 k_edge_m = (9.0f - 0.70710678f - 0.25f) * 32.0f;
  constexpr f32 k_last_ring_m = (4.0f - 0.70710678f - 0.25f) * 32.0f;  // that ring's own floor
  geometry::ClusterLodMesh passing;
  geometry::ClusterLodMesh failing;
  make_block(1, 0.15f, passing);
  // Five centimetres are half a pixel from the outermost ring and several from the one inside it,
  // so the outermost draws the block from its middle level up and the inner ones draw it finer.
  const BlockLevel failing_levels[] = {{8, 0.05f}, {1, 3.0f}};
  make_block(std::span<const BlockLevel>(failing_levels, 2), failing);
  REQUIRE_MESSAGE(roots_at(passing, k_edge_m, 1.0f).refused == 0, "fifteen centimetres pass");
  REQUIRE_MESSAGE(roots_at(passing, k_last_ring_m, 1.0f).refused > 0,
                  "and would not at the outermost ring's inner edge");
  const Roots bad = roots_at(failing, k_edge_m, 1.0f);
  REQUIRE_MESSAGE(bad.count > 0, "the other block has roots");
  REQUIRE_MESSAGE(bad.refused == bad.count, "and three metres fail");
  write_block(tmp, "passing.clusters", passing);
  write_block(tmp, "failing.clusters", failing);
  {
    std::ofstream file(tmp.file("scene.json"), std::ios::binary);
    file << R"({"format":"engine.scene.v1","name":"far-fit",)"
            R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0},)"
            R"("meshes":[{"name":"passing","path":"passing.clusters"},)"
            R"({"name":"failing","path":"failing.clusters"}],)"
            R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
            R"({"mesh":1,"translation":[20,0,20]},)"
            R"({"mesh":1,"translation":[50,0,10],"tint":[1,0.5,0.25]}],)"
            R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":4},{"radius":9}]}})";
    REQUIRE(file.good());
  }
  const auto load = [&](SceneData& out) {
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
    desc.cache = false;
    desc.load_jobs = 1;
    desc.authored.far_forest = true;
    desc.authored.proj_scale = k_default_form_proj_scale;
    REQUIRE_MESSAGE(load_scene(desc, out, error), error);
  };
  SceneData off;
  load(off);
  REQUIRE(off.authored.streamed == 3u);
  CHECK(off.far_forest.stats.trees == 3u);
  CHECK(off.far_forest.stats.unfit_meshes == 1u);
  CHECK(off.far_forest.stats.unfit_instances == 2u);
  CHECK(off.far_forest.stats.stand_ins == 0u);
  CHECK(off.far_forest.stand_ins.empty());
  REQUIRE(off.far_forest.tiles.size() == 2u);

  const ScopedSetting setting("renderer.far_forest.unfit_as_ring_form", "true");
  SceneData on;
  load(on);
  REQUIRE(on.authored.streamed == 3u);
  CHECK(on.far_forest.stats.trees == 1u);
  CHECK(on.far_forest.stats.unfit_instances == 2u);
  REQUIRE(on.far_forest.tiles.size() == 1u);
  REQUIRE(on.far_forest.stand_ins.size() == 2u);
  // One tile fewer and two stand-ins more, with no mesh added for them.
  CHECK(on.instances.size() == off.instances.size() + 1u);
  CHECK(on.parts.size() + 1u == off.parts.size());
  REQUIRE(on.streamed.size() == 1u);
  // What each ring draws the failing block as, from the set the world streams: the file's second
  // instance (id 2) is one of it.
  const StreamedPlacements& entry = on.streamed[0];
  scene::AuthoredSet set;
  schema::ReadContext context;
  REQUIRE(schema::from_json(set, entry.params, context));
  REQUIRE(set.instances.size() == 3u);
  REQUIRE(set.instances[1].id == 2u);
  REQUIRE(set.instances[1].forms < set.forms.size());
  const auto& ring_forms = set.forms[set.instances[1].forms].rings;
  REQUIRE(ring_forms.size() == 3u);
  u32 ring_mesh[3] = {};
  for (u32 r = 0; r < 3; ++r) {
    REQUIRE(ring_forms[r] < entry.meshes.size());
    ring_mesh[r] = entry.meshes[ring_forms[r]];
    REQUIRE(ring_mesh[r] < on.parts.size());
  }
  REQUIRE_MESSAGE(ring_mesh[0] == 1u, "the innermost ring draws the block itself");
  REQUIRE_MESSAGE(ring_mesh[2] != ring_mesh[0], "the outermost ring's form is a cut of its own");
  REQUIRE_MESSAGE(ring_mesh[2] != ring_mesh[1], "and not the form of the ring inside it");
  REQUIRE_MESSAGE(triangles_of(on, ring_mesh[2]) < triangles_of(on, ring_mesh[0]),
                  "the outermost ring's form has fewer triangles than the innermost's");
  REQUIRE_MESSAGE(triangles_of(on, ring_mesh[2]) < triangles_of(on, ring_mesh[1]),
                  "and than the ring's inside it");
  u32 tinted = 0;
  for (const FarStandIn& stand : on.far_forest.stand_ins) {
    CAPTURE(stand.instance);
    REQUIRE(stand.instance < on.instances.size());
    CHECK(on.instances[stand.instance].mesh == stand.mesh);
    // The form is the outermost ring's, of the failing block: no other ring's.
    CHECK(stand.mesh == ring_mesh[2]);
    REQUIRE(stand.mesh < on.form_source.size());
    CHECK(on.form_source[stand.mesh] == 1u);
    CHECK(gfx::instance_tint_code(on.instances[stand.instance]) == stand.tint);
    tinted += stand.tint != 0 ? 1u : 0u;
  }
  CHECK(tinted == 1u);
}

namespace {

// Every index the far forest hands on, of a load that left `omitted` instances out before its
// tiles: the instance it names is the tile's or the stand-in's own, and the hand-off's moves are
// ones `GpuScene::place_instances` takes.
void check_far_indices(const SceneData& scene, u32 omitted) {
  REQUIRE_MESSAGE(left_out_of(scene) == omitted,
                  "the classified instances were left out for their class");
  REQUIRE_MESSAGE(scene.authored.kept_actors == omitted, "and were in the prefix, not in the tail");
  REQUIRE_MESSAGE(!scene.far_forest.tiles.empty(), "the far forest built a tile");
  REQUIRE(scene.motion_keys.size() == scene.instances.size());
  for (const FarForestTile& tile : scene.far_forest.tiles) {
    CAPTURE(tile.instance);
    // A tile's mesh is its own, so its instance is the one that draws it.
    u32 at = k_not_loaded;
    u32 drawing = 0;
    for (u32 i = 0; i < scene.instances.size(); ++i) {
      if (scene.instances[i].mesh != tile.mesh) continue;
      at = i;
      ++drawing;
    }
    REQUIRE_MESSAGE(drawing == 1u, "one instance draws the tile's mesh");
    // An instance with no key of its own takes its place in the prefix as its key.
    REQUIRE_MESSAGE(scene.motion_keys[at] == at + omitted,
                    "the tile followed every omitted instance in the prefix");
    CHECK(tile.instance == at);
  }
  for (const FarStandIn& stand : scene.far_forest.stand_ins) {
    CAPTURE(stand.instance);
    const bool loaded = stand.instance < scene.instances.size();
    CHECK(loaded);
    if (!loaded) continue;
    // Two stand-ins may be of one mesh, so its place and its tint as well.
    const gfx::InstanceDesc& named = scene.instances[stand.instance];
    CHECK(named.mesh == stand.mesh);
    CHECK(gfx::instance_tint_code(named) == stand.tint);
    REQUIRE(stand.mesh < scene.mesh_fit.size());
    gfx::InstanceDesc stands{};
    place_scene_instance(stands, far_stand_in_placement(stand, true), scene.mesh_fit[stand.mesh]);
    CHECK(named.cell == stands.cell);
    CHECK(std::memcmp(named.rows, stands.rows, sizeof(named.rows)) == 0);
  }
  // The ring takes every tile: each move names an instance of the mesh it places.
  Vector<DynamicBlock> blocks;
  const auto hold = [&blocks](u64 key) {
    DynamicBlock block;
    block.key = key;
    block.count = 1;
    blocks.push_back(block);
  };
  for (const FarForestTile& tile : scene.far_forest.tiles)
    hold(tile.key);
  for (const FarStandInTile& run : scene.far_forest.stand_in_tiles)
    hold(run.key);
  FarForestHandOff handoff;
  handoff.reset(&scene.far_forest);
  const u32 moves = handoff.hand_over(std::span<const DynamicBlock>(blocks.data(), blocks.size()));
  REQUIRE(moves == scene.far_forest.tiles.size() + scene.far_forest.stand_ins.size());
  for (u32 k = 0; k < moves; ++k) {
    CAPTURE(k);
    const u32 index = handoff.indices()[k];
    const u32 mesh = index < scene.instances.size() ? scene.instances[index].mesh : ~0u;
    CHECK(mesh == handoff.placements()[k].mesh);
  }
}

}  // namespace

// R538: an instance left out for its content class goes from the prefix after the far forest was
// built behind it, so every index the far forest wrote is one too high for each unless the load
// carries it. One left out and two, since the far forest follows the whole scene: a carry that took
// the same number off every index would pass either alone.
TEST_CASE("far forest fit: tiles and stand-ins name their own instances past an omitted one") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_fit_omitted");
  REQUIRE(tmp.ok());
  write_omitted_blocks(tmp);
  for (const u32 omitted : {1u, 2u}) {
    CAPTURE(omitted);
    {
      SceneData off;
      load_omitted_scene(tmp, omitted, off);
      REQUIRE(off.authored.streamed == 3u);
      REQUIRE(off.far_forest.tiles.size() == 2u);
      check_far_indices(off, omitted);
    }
    const ScopedSetting setting("renderer.far_forest.unfit_as_ring_form", "true");
    SceneData on;
    load_omitted_scene(tmp, omitted, on);
    REQUIRE(on.authored.streamed == 3u);
    REQUIRE_MESSAGE(on.far_forest.stand_ins.size() == 2u, "with it on, two blocks stand in");
    check_far_indices(on, omitted);
  }
}

// R544: an instance grid's copies of mesh 0 replace every placed instance, the far forest's among
// them, so a load that took both would hand on far tiles and stand-ins that name copies. The scene
// is read and loaded as a host's `render.load` does, with a grid asked for beside a scene file;
// without one the same scene's far forest names its own instances.
TEST_CASE("far forest fit: an instance grid over a streamed world's instances is refused") {
  if (!authored_generator_present()) {
    MESSAGE("no authored generator in this build");
    return;
  }
  const test::TempDir tmp("renderer_far_fit_grid");
  REQUIRE(tmp.ok());
  write_omitted_blocks(tmp);
  {
    std::ofstream file(tmp.file("scene.json"), std::ios::binary);
    file << R"({"format":"engine.scene.v1","name":"far-grid",)"
            R"("terrain":{"size":17,"extent":40,"seed":3,"dune_height":0.0},)"
            R"("meshes":[{"name":"passing","path":"passing.clusters"},)"
            R"({"name":"failing","path":"failing.clusters"}],)"
            R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
            R"({"mesh":1,"translation":[20,0,20]},)"
            R"({"mesh":1,"translation":[50,0,10]}],"world":{"tile_size":32,)"
            R"("rings":[{"radius":1.5},{"radius":4},{"radius":9}]}})";
    REQUIRE(file.good());
  }
  const ScopedSetting setting("renderer.far_forest.unfit_as_ring_form", "true");
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  desc.cache = false;
  desc.load_jobs = 1;
  desc.authored.far_forest = true;
  desc.authored.proj_scale = k_default_form_proj_scale;
  // How many of a load's far instances name none of the table's, or one of another mesh.
  const auto astray = [](const SceneData& scene) {
    const auto names = [&scene](u32 instance, u32 mesh) {
      return instance < scene.instances.size() && scene.instances[instance].mesh == mesh;
    };
    u32 count = 0;
    for (const FarForestTile& tile : scene.far_forest.tiles)
      count += names(tile.instance, tile.mesh) ? 0u : 1u;
    for (const FarStandIn& stand : scene.far_forest.stand_ins)
      count += names(stand.instance, stand.mesh) ? 0u : 1u;
    return count;
  };
  {
    SceneData plain;
    REQUIRE_MESSAGE(load_scene(desc, plain, error), error);
    REQUIRE(plain.far_forest.tiles.size() == 1u);
    REQUIRE(plain.far_forest.stand_ins.size() == 2u);
    CHECK(astray(plain) == 0u);
  }
  desc.grid_instances = 2;
  SceneData gridded;
  error.clear();
  const bool loaded = load_scene(desc, gridded, error);
  CHECK_FALSE(loaded);
  CHECK(error.find("grid") != std::string::npos);
  // What the refusal keeps from a frame: with it taken out, all three of them name another mesh's
  // instance or none (3 == 0, seen on MSVC in debug).
  if (loaded) CHECK(astray(gridded) == 0u);
}

// R544, the other side: a scene file with no `world` streams nothing, so nothing names its
// instances by their places, and a grid over it still loads, its copies in their stead. The same
// description with a world is refused, so the world is what is asked, and not the instances alone.
TEST_CASE("far forest fit: an instance grid over a scene file with no world still loads") {
  const test::TempDir tmp("renderer_far_fit_grid_still");
  REQUIRE(tmp.ok());
  write_omitted_blocks(tmp);
  {
    std::ofstream file(tmp.file("scene.json"), std::ios::binary);
    file << R"({"format":"engine.scene.v1","name":"still-grid",)"
            R"("meshes":[{"name":"passing","path":"passing.clusters"},)"
            R"({"name":"failing","path":"failing.clusters"}],)"
            R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
            R"({"mesh":1,"translation":[20,0,20]},)"
            R"({"mesh":1,"translation":[50,0,10]}]})";
    REQUIRE(file.good());
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("scene.json"), desc, error), error);
  REQUIRE_FALSE(desc.world.enabled);
  REQUIRE(desc.authored_count == 3u);
  desc.cache = false;
  desc.load_jobs = 1;
  desc.authored.far_forest = true;
  desc.authored.proj_scale = k_default_form_proj_scale;
  desc.grid_instances = 2;
  SceneData gridded;
  REQUIRE_MESSAGE(load_scene(desc, gridded, error), error);
  CHECK(gridded.far_forest.tiles.size() == 0u);
  CHECK(gridded.far_forest.stand_ins.size() == 0u);
  CHECK(gridded.instances.size() == 4u);
  for (const auto& instance : gridded.instances)
    CHECK(instance.mesh == 0u);
  desc.world.enabled = true;
  CHECK_FALSE(check_instance_grid(desc, error));
}
