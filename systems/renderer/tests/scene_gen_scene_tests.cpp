// The scene reader through the scene-generator registry (docs/subsystems/scene_gen.md; renderer.md,
// "Scenes, camera paths and flythroughs"; ADR-0046), with generators of this test's own registered
// from this file and no capability needed: compiled in every configuration, the minimal one
// included, where it is the proof that the reader expands placements and draws a terrain through
// the registry alone. A test ground and two test placement generators log what they are asked, in
// the order they are asked; a scene naming them reads as instances of their meshes standing on the
// test ground; the ground is made before any placement entry is opened, and the entries are
// expanded in the scene's order — swapping them swaps the log and not the ground's place in it; a
// streamed read opens each entry and expands nothing; and names the executable does not carry are
// refused with the registry's sentence. Far from the origin: a placement lands where its generator
// put it, two pieces laid to touch leave no gap, and a scene file's scatter is its twin by the
// origin, moved by its centre.
#include <core/math/world.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/scene_gen/scene_gen.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>
#include <test_left_files.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// What the test generators were asked, in order.
std::string g_log;

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// A plane at the entry's dune height, with a floor half a metre under it.
struct Plane {
  f32 level = 0.0f;
};
f32 plane_height(const void* state, f32, f32) noexcept {
  return static_cast<const Plane*>(state)->level;
}
f32 plane_floor(const void* state, f32, f32) noexcept {
  return static_cast<const Plane*>(state)->level - 0.5f;
}
void plane_destroy(void* state) noexcept { delete static_cast<Plane*>(state); }
constexpr scene_gen::GroundOps k_plane_ops{
    .destroy = &plane_destroy, .height = &plane_height, .floor = &plane_floor};
bool plane_make(const scene::Terrain& entry, const scene_gen::Context&,
                scene_gen::GroundProvider& out, std::string*) {
  g_log += "ground;";
  out = scene_gen::GroundProvider(&k_plane_ops, new Plane{entry.dune_height});
  return true;
}
constexpr scene_gen::GroundProviderDesc k_plane{.name = "scene-gen-test-plane",
                                                .make = &plane_make};
const scene_gen::Registrar k_plane_registrar{k_plane};

// A placement generator of one mesh placed `count` times along x at `step`, on the ground's floor;
// its name is its tag, so two of them tell themselves apart in the log.
struct Row {
  std::string name;
  u32 count = 0;
  f32 step = 1.0f;
};
bool row_open(const JsonValue& params, const scene_gen::Context& context, void** state,
              std::string* error) {
  auto* row = new Row;
  const JsonValue* name = params.find("name");
  const JsonValue* count = params.find("count");
  std::string_view text;
  u64 n = 0;
  if (name == nullptr || !name->get_string(text) || count == nullptr || !count->get_u64(n)) {
    delete row;
    if (error != nullptr) *error = std::string(context.where) + ": a row needs a name and a count";
    return false;
  }
  row->name = std::string(text);
  row->count = static_cast<u32>(n);
  g_log += "open " + row->name + ";";
  *state = row;
  return true;
}
void row_close(void* state) noexcept { delete static_cast<Row*>(state); }
bool row_expand(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
                std::string*) {
  const Row& row = *static_cast<const Row*>(state);
  g_log += "expand " + row.name + ";";
  out.meshes.push_back(
      scene_gen::PlacementMesh{"rows/" + row.name + ".glb", "rows/" + row.name, 0, {}, 0.0f});
  for (u32 i = 0; i < row.count; ++i) {
    scene_gen::Placement p;
    p.mesh = 0;
    p.position = WorldPos{static_cast<f64>(row.step) * static_cast<f64>(i), 0.0, 0.0};
    p.position.y = context.ground.floor(p.position);
    p.tag = static_cast<u8>(i % 2);
    out.instances.push_back(p);
  }
  out.things = row.count;
  return true;
}
bool row_meshes(void* state, const scene_gen::Context&, Vector<scene_gen::PlacementMesh>& out,
                std::string*) {
  const Row& row = *static_cast<const Row*>(state);
  out.push_back(
      scene_gen::PlacementMesh{"rows/" + row.name + ".glb", "rows/" + row.name, 0, {}, 0.0f});
  return true;
}
bool row_tile(void*, scene_gen::TileCoord, const scene_gen::Context&, scene_gen::Placements&,
              std::string*) {
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_row{.name = "scene-gen-test-row",
                                                  .open = &row_open,
                                                  .close = &row_close,
                                                  .expand = &row_expand,
                                                  .meshes = &row_meshes,
                                                  .tile = &row_tile};
const scene_gen::Registrar k_row_registrar{k_row};

// A row that also **plans for the ground** (scene_gen.md, "What an entry plans for the ground"): a
// round opening of two metres about the origin, and for a whole read the opening's disc as the
// shape it occupies.
bool opening_plan(void* state, const scene_gen::Context& context, scene_gen::GroundPlan& out,
                  std::string*) {
  const Row& row = *static_cast<const Row*>(state);
  // The hook's ground is the scene's, before anything was opened in it.
  g_log += "plan " + row.name + (context.excluded_mm(0, 0) ? " in-hole;" : ";");
  scene::TerrainHole hole;
  hole.name = row.name;
  hole.radius_m = 2.0f;
  out.holes.push_back(hole);
  return true;
}
bool opening_expand(void* state, const scene_gen::Context& context, scene_gen::Placements& out,
                    std::string* error) {
  out.shapes.add_disc(0, 0, 3.0);
  return row_expand(state, context, out, error);
}
constexpr scene_gen::PlacementGeneratorDesc k_opening{.name = "scene-gen-test-opening",
                                                      .open = &row_open,
                                                      .close = &row_close,
                                                      .expand = &opening_expand,
                                                      .meshes = &row_meshes,
                                                      .tile = &row_tile,
                                                      .plan_ground = &opening_plan};
const scene_gen::Registrar k_opening_registrar{k_opening};

// **A house that places nothing and occupies its footprint** (need 153 (f)): the polygon x and z
// in [10, 18] m and a lane's band along z = 30 m, 1 m either side, handed by the whole read and by
// every tile alike (a shape is world-placed, and the reader asks whether it covers a point).
const scene_gen::FootprintPoint k_house_corners[] = {
    {10000, 10000}, {18000, 10000}, {18000, 18000}, {10000, 18000}};
bool house_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = nullptr;
  return true;
}
void house_close(void*) noexcept {}
bool house_shapes(scene_gen::Placements& out) {
  out.shapes.add(scene_gen::Footprint::polygon(k_house_corners));
  out.shapes.add(scene_gen::Footprint::band(0, 30000, 20000, 30000, 1000));
  return true;
}
bool house_expand(void*, const scene_gen::Context&, scene_gen::Placements& out, std::string*) {
  g_log += "house whole;";
  return house_shapes(out);
}
bool house_tile(void*, scene_gen::TileCoord, const scene_gen::Context&, scene_gen::Placements& out,
                std::string*) {
  g_log += "house tile;";
  return house_shapes(out);
}
constexpr scene_gen::PlacementGeneratorDesc k_house{.name = "scene-gen-test-house",
                                                    .open = &house_open,
                                                    .close = &house_close,
                                                    .expand = &house_expand,
                                                    .tile = &house_tile};
const scene_gen::Registrar k_house_registrar{k_house};

// **A house across a tile's edge** (a review of P45; scene_gen.h, `Placements`, "The shapes it
// occupies"): the polygon x in [-10, 2] m and z in [10, 18] m, its centre on the tile west of x = 0
// and its east end on the tile east of it. `keeps` hands it, as the contract says, from every tile
// it reaches (the village's `footprints` does: `wanted`); `breaks` only from the tile holding its
// centre, which the contract forbids. Each logs the tiles it was asked.
const scene_gen::FootprintPoint k_wide_corners[] = {
    {-10000, 10000}, {2000, 10000}, {2000, 18000}, {-10000, 18000}};
bool wide_keeps_tile(void*, scene_gen::TileCoord at, const scene_gen::Context& context,
                     scene_gen::Placements& out, std::string*) {
  g_log += "wide tile " + std::to_string(at.x) + ";";
  const i64 tile_mm = scene_gen::nearest_mm(static_cast<f64>(context.tile_size));
  const i64 x0 = static_cast<i64>(at.x) * tile_mm, z0 = static_cast<i64>(at.z) * tile_mm;
  if (-10000 < x0 + tile_mm && 2000 >= x0 && 10000 < z0 + tile_mm && 18000 >= z0)
    out.shapes.add(scene_gen::Footprint::polygon(k_wide_corners));
  return true;
}
bool wide_breaks_tile(void*, scene_gen::TileCoord at, const scene_gen::Context& context,
                      scene_gen::Placements& out, std::string*) {
  g_log += "wide tile " + std::to_string(at.x) + ";";
  const i64 tile_mm = scene_gen::nearest_mm(static_cast<f64>(context.tile_size));
  if (scene_gen::mask_floor_div(-4000, tile_mm) == at.x &&
      scene_gen::mask_floor_div(14000, tile_mm) == at.z)
    out.shapes.add(scene_gen::Footprint::polygon(k_wide_corners));
  return true;
}
bool wide_expand(void*, const scene_gen::Context&, scene_gen::Placements& out, std::string*) {
  out.shapes.add(scene_gen::Footprint::polygon(k_wide_corners));
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_wide_keeps{.name = "scene-gen-test-wide-keeps",
                                                         .open = &house_open,
                                                         .close = &house_close,
                                                         .expand = &wide_expand,
                                                         .tile = &wide_keeps_tile};
const scene_gen::Registrar k_wide_keeps_registrar{k_wide_keeps};
constexpr scene_gen::PlacementGeneratorDesc k_wide_breaks{.name = "scene-gen-test-wide-breaks",
                                                          .open = &house_open,
                                                          .close = &house_close,
                                                          .expand = &wide_expand,
                                                          .tile = &wide_breaks_tile};
const scene_gen::Registrar k_wide_breaks_registrar{k_wide_breaks};

std::string scene_with(const std::string& placements, const std::string& world = std::string()) {
  return R"({"format":"engine.scene.v1","name":"rows",)"
         R"("meshes":[{"name":"marker","path":"marker.glb"}],)"
         R"("instances":[{"mesh":0,"translation":[0,1,0],"ground":true}],)"
         R"("terrain":{"size":17,"extent":20,"dune_height":3,"provider":"scene-gen-test-plane"},)"
         R"("placements":[)" +
         placements + "]" + world + "}";
}

const char* k_a = R"({"generator":"scene-gen-test-row","params":{"name":"a","count":3}})";
const char* k_b = R"({"generator":"scene-gen-test-row","params":{"name":"b","count":2}})";

}  // namespace

TEST_CASE("renderer: a scene's placements expand through the registry, standing on its ground") {
  const test::TempDir tmp("renderer_scene_gen");
  const std::string path = tmp.file("scene.json");
  REQUIRE(write_text(path, scene_with(std::string(k_a) + "," + k_b)));
  g_log.clear();
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  // The file's mesh, each generator's, then the terrain's.
  REQUIRE(desc.meshes.size() == 4);
  CHECK(desc.mesh_info[1].name == "rows/a");
  CHECK(desc.mesh_info[2].name == "rows/b");
  CHECK(desc.meshes[1] == "rows/a.glb");  // a generator's path is taken as it gives it
  CHECK(std::string(desc.mesh_info[3].origin) == "terrain");
  CHECK(desc.placed_buildings == 5);
  CHECK(desc.placed_instances == 5);
  // The file's instance on the ground's surface, the rows on its floor, the terrain last.
  REQUIRE(desc.instances.size() == 1 + 3 + 2 + 1);
  // The file's translation is the instance's f64 origin (Instance version 3).
  CHECK(desc.instances[0].origin.y == 4.0);
  CHECK(desc.instances[0].transform.position == Vec3{});
  for (u32 i = 0; i < 3; ++i) {
    // A placement's place is the instance's origin, in f64; its transform is its turn alone.
    CHECK(desc.instances[1 + i].mesh == 1);
    CHECK(desc.instances[1 + i].origin == WorldPos{static_cast<f64>(i), 2.5, 0.0});
    CHECK(desc.instances[1 + i].transform.position == Vec3{});
  }
  CHECK(desc.instances[4].mesh == 2);
  CHECK(desc.instances.back().mesh == 3);
  // The terrain's provider is the test's, and the terrain's hash names it.
  CHECK(terrain_provider(desc.terrain) == "scene-gen-test-plane");
  CHECK(terrain_height(desc.terrain, 5.0f, -7.0f) == 3.0f);
  TerrainDesc waves = desc.terrain;
  waves.provider.clear();
  CHECK(terrain_hash(waves) != terrain_hash(desc.terrain));
}

TEST_CASE("renderer: instances off the ground are counted at the read, grounded ones never") {
  // The test ground is a plane at 3 m (T74; renderer.md, "Instances off the ground"). A
  // `ground: false` instance at y 11 floats (8 m over the plane), one at -2.5 m is buried by 5.5 m,
  // two within half a metre of the plane count nothing; the same positions with `ground: true`
  // are relative and count nothing.
  const test::TempDir tmp("renderer_off_ground");
  const auto scene = [](const char* instances) {
    return std::string(R"({"format":"engine.scene.v1","name":"off",)"
                       R"("meshes":[{"name":"marker","path":"marker.glb"}],"instances":[)") +
           instances +
           R"(],"terrain":{"size":17,"extent":20,"dune_height":3,"provider":"scene-gen-test-plane"}})";
  };
  const std::string path = tmp.file("scene.json");
  SceneDesc desc;
  std::string error;
  REQUIRE(write_text(
      path,
      scene(R"({"mesh":0,"translation":[0,3.5,0]},{"mesh":0,"translation":[1,11,0],"name":"high"},)"
            R"({"mesh":0,"translation":[2,-2.5,0],"name":"low"},)"
            R"({"mesh":0,"translation":[3,12,0]},{"mesh":0,"translation":[4,3.4,0]})")));
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  CHECK(desc.instances_floating == 2);
  CHECK(desc.instances_buried == 1);
  CHECK(desc.floating_first == 1);
  CHECK(desc.floating_max_m == doctest::Approx(9.0));  // 12 over the plane at 3
  CHECK(desc.buried_first == 2);
  CHECK(desc.buried_max_m == doctest::Approx(5.5));
  // The same positions with `ground: true` are heights above the surface: none is counted.
  SceneDesc grounded;
  REQUIRE(write_text(path, scene(R"({"mesh":0,"translation":[0,5,0],"ground":true},)"
                                 R"({"mesh":0,"translation":[1,-5,0],"ground":true})")));
  REQUIRE_MESSAGE(read_scene_file(path, grounded, error), error);
  CHECK(grounded.instances_floating == 0);
  CHECK(grounded.instances_buried == 0);
}

TEST_CASE("renderer: an instance in a declared space is not counted buried") {
  // W323 (renderer.md, "Instances off the ground"): the test ground is the plane at 3 m, and a hall
  // under it from -8 to -2 m holds a bench at -7 m, 10 m under the surface. A second bench at the
  // same height outside the hall is buried whatever the scene declares, and a crate 1.5 m under the
  // surface over the hall's roof is in the ground and not in the hall.
  const test::TempDir tmp("renderer_under_space");
  const std::string path = tmp.file("scene.json");
  const auto scene = [](const char* spaces) {
    return std::string(
               R"({"format":"engine.scene.v1","name":"hall",)"
               R"("meshes":[{"name":"marker","path":"marker.glb"}],"instances":[)"
               R"({"mesh":0,"translation":[1,-7,1],"name":"bench"},)"
               R"({"mesh":0,"translation":[12,-7,1],"name":"lost"},)"
               R"({"mesh":0,"translation":[1,1.5,1],"name":"crate"}],)"
               R"("terrain":{"size":17,"extent":20,"dune_height":3,)"
               R"("provider":"scene-gen-test-plane")") +
           spaces + "}}";
  };
  SceneDesc bare;
  std::string error;
  REQUIRE(write_text(path, scene("")));
  REQUIRE_MESSAGE(read_scene_file(path, bare, error), error);
  CHECK(bare.instances_buried == 3);
  CHECK(bare.instances_under_space == 0);
  CHECK(bare.buried_first == 0);
  SceneDesc desc;
  REQUIRE(write_text(path, scene(R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5],)"
                                 R"([5,0,5],[-5,0,5]],"floor_m":-8,"roof_m":-2}])")));
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  CHECK(desc.instances_under_space == 1);
  CHECK(desc.instances_buried == 2);
  CHECK(desc.instances_floating == 0);
  CHECK(desc.buried_first == 1);
  CHECK(desc.buried_max_m == doctest::Approx(10.0));
  // Counted apart and moved nowhere.
  REQUIRE(desc.instances.size() == bare.instances.size());
  for (u32 i = 0; i < 3; ++i)
    CHECK(desc.instances[i].origin == bare.instances[i].origin);
}

TEST_CASE("renderer: an instance over a building's footprint stands in it and does not float") {
  // Need 153 (f): the forest's chests on an upper floor and flitches hung from a joist, 1 to 3.5 m
  // over the ground, were 53 `floating`. Over the test plane at 3 m: one 3.5 m up inside the
  // house's polygon stands in it; one 9 m up over the lane's band and one outside both float. The
  // same in a streamed world, where the house's tile is asked only because a lifted instance
  // stands on it — and a scene with nothing lifted asks no tile.
  const test::TempDir tmp("renderer_in_structures");
  const std::string path = tmp.file("scene.json");
  const auto scene = [](const char* instances, const char* world) {
    return std::string(R"({"format":"engine.scene.v1","name":"house",)"
                       R"("meshes":[{"name":"marker","path":"marker.glb"}],"instances":[)") +
           instances +
           R"(],"terrain":{"size":17,"extent":20,"dune_height":3,"provider":"scene-gen-test-plane"},)"
           R"("placements":[{"generator":"scene-gen-test-house","params":{}}])" +
           world + "}";
  };
  const char* lifted = R"({"mesh":0,"translation":[14,6.5,14],"name":"chest"},)"
                       R"({"mesh":0,"translation":[10,12,30],"name":"sign"},)"
                       R"({"mesh":0,"translation":[-8,9,-8],"name":"kite"})";
  for (const char* world : {"", R"(,"world":{})"}) {
    CAPTURE(world);
    g_log.clear();
    SceneDesc desc;
    std::string error;
    REQUIRE(write_text(path, scene(lifted, world)));
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    CHECK(desc.instances_in_structures == 1);
    CHECK(desc.instances_floating == 2);
    CHECK(desc.floating_first == 1);  // the sign over the lane: a band holds nothing up
    CHECK(desc.floating_max_m == doctest::Approx(9.0));
    CHECK(g_log.find(world[0] == '\0' ? "house whole;" : "house tile;") != std::string::npos);
    // Nothing lifted: a streamed read asks the house for no tile.
    g_log.clear();
    SceneDesc low;
    REQUIRE(write_text(path, scene(R"({"mesh":0,"translation":[14,3.5,14]})", world)));
    REQUIRE_MESSAGE(read_scene_file(path, low, error), error);
    CHECK(low.instances_in_structures == 0);
    CHECK(low.instances_floating == 0);
    CHECK(g_log.find("house tile;") == std::string::npos);
  }
}

TEST_CASE(
    "renderer: a lifted instance over a footprint from the next tile is held by its own tile's "
    "answer") {
  // A review of P45 (2026-11-18) thought it plausible that a streamed read asks only the tile
  // holding a lifted instance's point, so a house whose footprint crosses into that tile from its
  // neighbour would leave the instance counted floating. It does not, for a generator that keeps
  // the contract of `scene_gen::Placements::shapes` — `tile` hands every shape that reaches the
  // tile — as the village does: the chest at x 1.5 m, on the tile east of x = 0, stands in the
  // house centred on the tile west of it, and only its own tile is asked. A generator that breaks
  // the contract (hands a shape only from the tile of its centre) leaves it floating, and the
  // reader does not ask the neighbours to make up for it (renderer.md, "Instances off the ground").
  const test::TempDir tmp("renderer_across_tiles");
  const std::string path = tmp.file("scene.json");
  const auto scene = [](const char* generator) {
    return std::string(R"({"format":"engine.scene.v1","name":"wide",)"
                       R"("meshes":[{"name":"marker","path":"marker.glb"}],"instances":[)"
                       R"({"mesh":0,"translation":[1.5,6.5,14],"name":"chest"}],)"
                       R"("terrain":{"size":17,"extent":20,"dune_height":3,)"
                       R"("provider":"scene-gen-test-plane"},"placements":[{"generator":")") +
           generator + R"(","params":{}}],"world":{}})";
  };
  struct Row {
    const char* generator;
    u32 held;
  };
  for (const Row row :
       {Row{"scene-gen-test-wide-keeps", 1}, Row{"scene-gen-test-wide-breaks", 0}}) {
    CAPTURE(std::string(row.generator));
    g_log.clear();
    SceneDesc desc;
    std::string error;
    REQUIRE(write_text(path, scene(row.generator)));
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    CHECK(desc.instances_in_structures == row.held);
    CHECK(desc.instances_floating == 1 - row.held);
    CHECK(g_log == "ground;wide tile 0;");  // the chest's own tile, and no other
  }
}

TEST_CASE("renderer: the ground is made first, and the placements follow in the scene's order") {
  const test::TempDir tmp("renderer_scene_gen_order");
  std::string error;
  const std::string ab = tmp.file("ab.json");
  const std::string ba = tmp.file("ba.json");
  REQUIRE(write_text(ab, scene_with(std::string(k_a) + "," + k_b)));
  REQUIRE(write_text(ba, scene_with(std::string(k_b) + "," + k_a)));
  g_log.clear();
  SceneDesc first;
  REQUIRE_MESSAGE(read_scene_file(ab, first, error), error);
  CHECK(g_log == "ground;open a;expand a;open b;expand b;");
  // Swapped in the file: the entries swap, the ground is still made before either.
  g_log.clear();
  SceneDesc second;
  REQUIRE_MESSAGE(read_scene_file(ba, second, error), error);
  CHECK(g_log == "ground;open b;expand b;open a;expand a;");
  // And the meshes follow the entries: b's is appended first now.
  CHECK(second.mesh_info[1].name == "rows/b");
  CHECK(second.mesh_info[2].name == "rows/a");
}

TEST_CASE("renderer: an entry that plans for the ground is asked before the ground is made") {
  // With no capability linked (this file is compiled in the minimal build): the hook is the
  // reader's and the registry's. An entry whose generator plans is opened on the ground as it was,
  // asked, closed, and opened again on the ground the read makes after it; one that plans nothing
  // is opened once, as it always was. The opening joins the terrain's holes and the exclusion, and
  // the shape the entry hands joins the exclusion for the entries after it.
  const test::TempDir tmp("renderer_scene_gen_plan");
  const std::string path = tmp.file("scene.json");
  const char* opening = R"({"generator":"scene-gen-test-opening","params":{"name":"o","count":1}})";
  REQUIRE(write_text(path, scene_with(std::string(k_a) + "," + opening + "," + k_b)));
  g_log.clear();
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  CHECK(g_log == "ground;open o;plan o;ground;open a;expand a;open o;expand o;open b;expand b;");
  CHECK(desc.terrain.holes.count() == 1);
  CHECK(desc.terrain.holes.contains_mm(1000.0, -1000.0));
  CHECK(desc.terrain.exclusion.hole_count() == 1);
  CHECK(desc.terrain.exclusion.footprint_count() == 1);
  const scene_gen::Ground flat;
  CHECK(desc.terrain.exclusion.excluded_mm(flat, 2500, 0, scene_gen::k_exclude_footprints));
  CHECK_FALSE(desc.terrain.exclusion.excluded_mm(flat, 3500, 0));
  // The terrain's hash is the hole's: the same scene with the hole written into it.
  TerrainDesc bare = desc.terrain;
  REQUIRE(bare.holes.build({}, &error));
  CHECK(terrain_hash(bare) != terrain_hash(desc.terrain));
  scene::TerrainHole written;
  written.name = "o";
  written.radius_m = 2.0f;
  REQUIRE(bare.holes.build({&written, 1}, &error));
  CHECK(terrain_hash(bare) == terrain_hash(desc.terrain));
  // Streamed, the plan is still the read's: before the ground, once.
  REQUIRE(write_text(path, scene_with(std::string(opening) + "," + k_a, R"(,"world":{})")));
  g_log.clear();
  SceneDesc streamed;
  REQUIRE_MESSAGE(read_scene_file(path, streamed, error), error);
  CHECK(g_log == "ground;open o;plan o;ground;open o;open a;");
  CHECK(streamed.terrain.holes.count() == 1);
  // Edits of the heights have nowhere to go on a ground with no tile set, and the reader says so
  // (apps/engine_view/tests/ground_plan_tests.cpp holds the sentence, and the edits themselves).
}

TEST_CASE("renderer: a scene's spaces are read with its terrain, and a malformed one is refused") {
  // W323 (terrain.md, "Spaces under the ground"): the file's `spaces` compiled beside its holes,
  // with every sentence's case in domain/scene_gen/tests/terrain_spaces_tests.cpp; here, that a
  // file reaches them, that the refusal names the file and the space, and that a scene naming none
  // has none.
  const test::TempDir tmp("renderer_terrain_spaces");
  const std::string path = tmp.file("scene.json");
  const auto scene = [](const char* spaces) {
    return std::string(R"({"format":"engine.scene.v1","name":"under",)"
                       R"("meshes":[{"name":"marker","path":"marker.glb"}],)"
                       R"("instances":[{"mesh":0,"translation":[0,3,0]}],)"
                       R"("terrain":{"size":17,"extent":20,"dune_height":3,)"
                       R"("provider":"scene-gen-test-plane")") +
           spaces + "}}";
  };
  SceneDesc none;
  std::string error;
  REQUIRE(write_text(path, scene("")));
  REQUIRE_MESSAGE(read_scene_file(path, none, error), error);
  CHECK(none.terrain.spaces.empty());
  SceneDesc desc;
  REQUIRE(write_text(path, scene(R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5],)"
                                 R"([5,0,5],[-5,0,5]],"floor_m":-8,"roof_m":-2}])")));
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.terrain.spaces.count() == 1u);
  CHECK(std::string(desc.terrain.spaces.name(0)) == "hall");
  CHECK(desc.terrain.spaces.contains(WorldPos{0.0, -5.0, 0.0}));
  CHECK_FALSE(desc.terrain.spaces.contains(WorldPos{0.0, 3.0, 0.0}));
  CHECK(terrain_hash(desc.terrain) == terrain_hash(none.terrain));
  struct Bad {
    const char* spaces;
    const char* says;
  };
  const Bad bad[] = {
      {R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5]],"floor_m":-8,"roof_m":-2}])",
       "fewer than three points"},
      {R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,5],[5,0,-5],[-5,0,5]],)"
       R"("floor_m":-8,"roof_m":-2}])",
       "crosses itself"},
      {R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5],[5,0,5]],)"
       R"("floor_m":-2,"roof_m":-8}])",
       "floor_m is not under its roof_m"},
      {R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5],[5,0,5]]}])",
       "floor_m is not under its roof_m"},  // neither height given
      {R"(,"spaces":[{"name":"hall","polygon":[[-5,0,-5],[5,0,-5],[5,0,5]],)"
       R"("floor_m":-8,"roof_m":-2,"water":["sump"]}])",
       "\"sump\", which the scene does not have"},
  };
  for (const Bad& b : bad) {
    INFO(std::string(b.says));
    SceneDesc refused;
    error.clear();
    REQUIRE(write_text(path, scene(b.spaces)));
    CHECK_FALSE(read_scene_file(path, refused, error));
    MESSAGE(error);
    CHECK(error.find(path) == 0);
    CHECK(error.find("terrain space 0 (\"hall\")") != std::string::npos);
    CHECK(error.find(b.says) != std::string::npos);
  }
  // A key the type does not have is the grammar's to refuse, as everywhere in a scene file.
  SceneDesc typo;
  REQUIRE(write_text(path, scene(R"(,"spaces":[{"name":"hall","ceiling_m":-2}])")));
  CHECK_FALSE(read_scene_file(path, typo, error));
  CHECK(error.find("ceiling_m") != std::string::npos);
}

TEST_CASE("renderer: a streamed scene opens each entry and expands none") {
  const test::TempDir tmp("renderer_scene_gen_streamed");
  const std::string path = tmp.file("scene.json");
  REQUIRE(write_text(path, scene_with(std::string(k_a) + "," + k_b, R"(,"world":{})")));
  g_log.clear();
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  CHECK(g_log == "ground;open a;open b;");
  REQUIRE(desc.streamed.size() == 2);
  CHECK(desc.streamed[0].generator == "scene-gen-test-row");
  CHECK(desc.streamed[0].meshes.size() == 1);
  CHECK(desc.streamed[0].meshes[0] == 1);
  CHECK(desc.streamed[1].meshes[0] == 2);
  CHECK(desc.placed_instances == 0);
  CHECK(desc.instances.size() == 2);  // the file's and the terrain's
}

TEST_CASE(
    "renderer: a name this executable does not carry is refused with the registry's sentence") {
  const test::TempDir tmp("renderer_scene_gen_unknown");
  std::string error;
  const std::string placement = tmp.file("placement.json");
  REQUIRE(
      write_text(placement, scene_with(R"({"generator":"scene-gen-test-nothing","params":{}})")));
  SceneDesc desc;
  CHECK_FALSE(read_scene_file(placement, desc, error));
  CHECK(error.find("placements 0 names the placement generator \"scene-gen-test-nothing\", which "
                   "this build does not have") != std::string::npos);
  const std::string ground = tmp.file("ground.json");
  REQUIRE(write_text(ground, R"({"terrain":{"size":17,"extent":20,"provider":"snowfield"}})"));
  CHECK_FALSE(read_scene_file(ground, desc, error));
  CHECK(error.find("the terrain names the ground provider \"snowfield\", which this build does "
                   "not have") != std::string::npos);
  // A generator's own refusal comes back with where the entry is.
  const std::string bad = tmp.file("bad.json");
  REQUIRE(write_text(bad, scene_with(R"({"generator":"scene-gen-test-row","params":{}})")));
  CHECK_FALSE(read_scene_file(bad, desc, error));
  CHECK(error.find("placements 0: a row needs a name and a count") != std::string::npos);
}

// ---- a placement's footprint, measured from its mesh (G210) -------------------------------------

namespace {

void put_le(std::string& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}

// A flat square 4 m a side about its origin as a GLB: four corners with an up normal, two
// triangles, no material. Its ground radius is the corner's, 2.83 m.
bool write_square_glb(const std::string& path) {
  std::string bin;
  const f32 corners[4][2] = {{-2.0f, -2.0f}, {2.0f, -2.0f}, {2.0f, 2.0f}, {-2.0f, 2.0f}};
  for (const auto& c : corners) {
    const f32 xyz[3] = {c[0], 0.0f, c[1]};
    for (const f32 v : xyz) {
      u32 bits = 0;
      std::memcpy(&bits, &v, 4);
      put_le(bin, bits);
    }
  }
  for (u32 i = 0; i < 4; ++i) {
    const f32 up[3] = {0.0f, 1.0f, 0.0f};
    for (const f32 v : up) {
      u32 bits = 0;
      std::memcpy(&bits, &v, 4);
      put_le(bin, bits);
    }
  }
  // Counter-clockwise seen from above (+y).
  const u16 tris[6] = {0, 2, 1, 0, 3, 2};
  for (const u16 t : tris) {
    bin.push_back(static_cast<char>(t & 0xffu));
    bin.push_back(static_cast<char>(t >> 8));
  }
  while (bin.size() % 4 != 0)
    bin.push_back('\0');
  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2}]}],)"
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
      R"("min":[-2,0,-2],"max":[2,0,2]},)"
      R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":48,"byteLength":48},{"buffer":0,"byteOffset":96,"byteLength":12}],)"
      R"("buffers":[{"byteLength":)" +
      std::to_string(bin.size()) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::string glb;
  put_le(glb, 0x46546c67u);
  put_le(glb, 2u);
  put_le(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_le(glb, static_cast<u32>(json.size()));
  put_le(glb, 0x4e4f534au);
  glb += json;
  put_le(glb, static_cast<u32>(bin.size()));
  put_le(glb, 0x004e4942u);
  glb += bin;
  return write_text(path, glb);
}

// A generator that names its mesh as a scene file's generator does (scatter's `resolve`): against
// the scene's directory, `context.dir`, which is relative when the scene's path is.
bool relative_expand(void*, const scene_gen::Context& context, scene_gen::Placements& out,
                     std::string*) {
  const std::string dir(context.dir);
  const std::string mesh = dir.empty() ? "rel/square.glb" : dir + "/rel/square.glb";
  out.meshes.push_back(scene_gen::PlacementMesh{mesh, "rel/square", 0, {}, 0.0f});
  scene_gen::Placement p;
  p.mesh = 0;
  p.position = WorldPos{3.0, context.ground.floor(WorldPos{3.0, 0.0, 0.0}), 0.0};
  out.instances.push_back(p);
  out.things = 1;
  return true;
}
bool nothing_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = nullptr;
  return true;
}
void nothing_close(void*) noexcept {}
constexpr scene_gen::PlacementGeneratorDesc k_relative{.name = "scene-gen-test-relative",
                                                       .open = &nothing_open,
                                                       .close = &nothing_close,
                                                       .expand = &relative_expand};
const scene_gen::Registrar k_relative_registrar{k_relative};

// A generator that places nothing and keeps the largest footprint it was handed.
f64 g_earlier_radius = -1.0;
bool earlier_expand(void*, const scene_gen::Context& context, scene_gen::Placements&,
                    std::string*) {
  g_earlier_radius = -1.0;
  for (const scene_gen::Footprint& f : context.earlier)
    g_earlier_radius = std::max(g_earlier_radius, f.radius);
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_earlier{.name = "scene-gen-test-earlier",
                                                      .open = &nothing_open,
                                                      .close = &nothing_close,
                                                      .expand = &earlier_expand};
const scene_gen::Registrar k_earlier_registrar{k_earlier};

// The working directory for one scope: the scene reader resolves a relative scene path against it.
struct WorkingDirectory {
  std::filesystem::path was;
  explicit WorkingDirectory(const std::string& to) : was(std::filesystem::current_path()) {
    std::filesystem::current_path(to);
  }
  ~WorkingDirectory() {
    std::error_code ec;
    std::filesystem::current_path(was, ec);
  }
};

}  // namespace

// **A placement's mesh is measured at the path the load holds** (G210; renderer.md, "Scenes,
// camera paths and flythroughs"): a generator names its mesh against the scene's directory, so a
// scene read by a relative path hands `sub/rel/square.glb`, and the footprint measure joined the
// directory again and read `sub/sub/rel/square.glb` — every placement of the village test scene's
// cover went unmeasured that way, and the entries after it were handed points. Read by an absolute
// path the two agreed, which is why only a scene named from the checkout's root showed it.
TEST_CASE("renderer: a placement's footprint is measured from the mesh its generator named") {
  const test::TempDir tmp("renderer_scene_gen_footprint");
  REQUIRE(tmp.ok());
  std::error_code ec;
  std::filesystem::create_directories(tmp.file("sub/rel"), ec);
  REQUIRE(write_square_glb(tmp.file("sub/rel/square.glb")));
  REQUIRE(write_text(tmp.file("sub/scene.json"),
                     scene_with(R"({"generator":"scene-gen-test-relative","params":{}},)"
                                R"({"generator":"scene-gen-test-earlier","params":{}})")));
  std::string error;
  {
    const WorkingDirectory here(tmp.path());
    SceneDesc desc;
    desc.cache = false;  // the measure builds the square in memory and writes nothing
    g_earlier_radius = -1.0;
    REQUIRE_MESSAGE(read_scene_file("sub/scene.json", desc, error), error);
    CHECK(desc.meshes[1] == "sub/rel/square.glb");
    CHECK(g_earlier_radius == doctest::Approx(2.0 * std::sqrt(2.0)).epsilon(0.02));
  }
  // And by its absolute path, the same.
  SceneDesc desc;
  desc.cache = false;
  g_earlier_radius = -1.0;
  REQUIRE_MESSAGE(read_scene_file(tmp.file("sub/scene.json"), desc, error), error);
  CHECK(g_earlier_radius == doctest::Approx(2.0 * std::sqrt(2.0)).epsilon(0.02));
}

namespace {

// A generator that makes the square itself, as one that solves its mesh does (W459): it keeps the
// file under the root it is handed, or hands the file's bytes to a host that keeps nothing. It
// plans nothing for the ground but is asked, so its log says what each of the reader's two opens
// of it was told.
std::string g_told;
bool maker_open(const JsonValue&, const scene_gen::Context& context, void** state, std::string*) {
  g_told += context.keep ? "keep;" : "none;";
  *state = nullptr;
  return true;
}
bool maker_plan(void*, const scene_gen::Context&, scene_gen::GroundPlan&, std::string*) {
  return true;
}
bool maker_expand(void*, const scene_gen::Context& context, scene_gen::Placements& out,
                  std::string* error) {
  const std::string root(context.ddc);
  scene_gen::PlacementMesh mesh{root + "/maker/square.glb", "maker/square", 0, {}, 0.0f};
  if (context.keep) {
    std::error_code ec;
    std::filesystem::create_directories(root + "/maker", ec);
    if (!write_square_glb(mesh.path)) {
      if (error != nullptr) *error = "cannot write " + mesh.path;
      return false;
    }
  } else {
    // The bytes come from a file of the scene's own, which is not derived data.
    std::ifstream in(std::string(context.dir) + "/square.glb", std::ios::binary);
    mesh.stand_for_file(
        std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()));
  }
  out.meshes.push_back(std::move(mesh));
  scene_gen::Placement p;
  p.position = WorldPos{3.0, context.ground.floor(WorldPos{3.0, 0.0, 0.0}), 0.0};
  out.instances.push_back(p);
  out.things = 1;
  return true;
}
bool maker_tile(void*, scene_gen::TileCoord, const scene_gen::Context&, scene_gen::Placements&,
                std::string*) {
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_maker{.name = "scene-gen-test-maker",
                                                    .open = &maker_open,
                                                    .close = &nothing_close,
                                                    .expand = &maker_expand,
                                                    .tile = &maker_tile,
                                                    .plan_ground = &maker_plan};
const scene_gen::Registrar k_maker_registrar{k_maker};

}  // namespace

// **A load that keeps nothing says so wherever it opens a generator** (W459; scene_gen.md, "The
// derived-data root"): to the ground's plan, to the expansion, and on a streamed entry for whoever
// opens it again. And the bytes handed in place of a file are measured as the file is, so the
// entries after this one are handed the same footprint either way.
TEST_CASE("renderer: a load that keeps nothing tells every open and measures what it is handed") {
  const test::TempDir tmp("renderer_scene_gen_keeps_nothing");
  REQUIRE(tmp.ok());
  REQUIRE(write_square_glb(tmp.file("square.glb")));
  const std::string path = tmp.file("scene.json");
  const std::string maker = R"({"generator":"scene-gen-test-maker","params":{}})";
  REQUIRE(write_text(
      path, scene_with(maker + R"(,{"generator":"scene-gen-test-earlier","params":{}})")));
  std::string error;

  SceneDesc cached;
  cached.ddc = tmp.file("kept");
  g_told.clear();
  g_earlier_radius = -1.0;
  REQUIRE_MESSAGE(read_scene_file(path, cached, error), error);
  CHECK(g_told == "keep;keep;");
  const f64 radius = g_earlier_radius;
  REQUIRE(test::left_under(cached.ddc, ".glb") == 1u);  // the premise: a keeping load's file
  REQUIRE(radius == doctest::Approx(2.0 * std::sqrt(2.0)).epsilon(0.02));
  CHECK(cached.recipes.empty());

  SceneDesc bare;
  bare.ddc = tmp.file("none");
  bare.cache = false;
  g_told.clear();
  g_earlier_radius = -1.0;
  REQUIRE_MESSAGE(read_scene_file(path, bare, error), error);
  CHECK(g_told == "none;none;");
  CHECK(bare.recipes.size() == 1u);
  CHECK(g_earlier_radius == radius);
  CHECK(test::left_under(bare.ddc) == 0u);

  // Streamed, the entry carries the word beside its root.
  REQUIRE(write_text(path, scene_with(maker, R"(,"world":{})")));
  for (const bool cache : {true, false}) {
    CAPTURE(cache);
    SceneDesc streamed;
    streamed.ddc = tmp.file("none");
    streamed.cache = cache;
    REQUIRE_MESSAGE(read_scene_file(path, streamed, error), error);
    REQUIRE(streamed.streamed.size() == 1);
    CHECK(streamed.streamed[0].keep == cache);
  }
}

// The grove test scene's trees are the file's own meshes, resolved once as the file is read: twelve
// instances of four recipes, each a file that exists (the cover the load is handed; whether a GPU
// draws them is the renderer's flora cases').
TEST_CASE("renderer: the grove scene's trees resolve to its four recipes") {
  const std::string path =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/grove/scene.json",
                      "content/test-scenes/grove/scene.json");
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.meshes.size() >= 4);
  u32 trees[4] = {};
  for (const SceneInstance& instance : desc.instances) {
    if (instance.mesh < 4) ++trees[instance.mesh];
  }
  CHECK(trees[0] == 4);
  CHECK(trees[1] == 4);
  CHECK(trees[2] == 3);
  CHECK(trees[3] == 1);
  for (u32 m = 0; m < 4; ++m) {
    INFO(desc.meshes[m]);
    CHECK(std::filesystem::exists(desc.meshes[m]));
  }
}

// ---- far from the origin (ADR-0053; scene_gen.md, "Far from the origin") ------------------------

namespace {

// A ground that speaks millimetres: a sawtooth a metre long along x for its surface and its floor,
// so a placement stands on the height of the millimetre it is asked at, and a neighbour's
// millimetre is another height.
f32 saw_of(i64 x_mm) noexcept { return static_cast<f32>(((x_mm % 1000) + 1000) % 1000) * 0.001f; }
f32 saw_height(const void*, f32 x, f32) noexcept {
  return saw_of(scene_gen::nearest_mm(static_cast<f64>(x)));
}
f32 saw_mm(const void*, i64 x_mm, i64) noexcept { return saw_of(x_mm); }
// The same at any time: what the scene reader grounds a file's instance and a scatter's on.
f32 saw_at(const void*, f64, i64 x_mm, i64) noexcept { return saw_of(x_mm); }
constexpr scene_gen::GroundOps k_saw_ops{
    .height = &saw_height, .height_mm = &saw_at, .surface_mm = &saw_mm, .floor_mm = &saw_mm};
bool saw_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
              std::string*) {
  out = scene_gen::GroundProvider(&k_saw_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_saw{.name = "scene-gen-test-saw", .make = &saw_make};
const scene_gen::Registrar k_saw_registrar{k_saw};

// A placement generator that puts a box where the test asks, `lift` above the ground's floor
// there, `width` wide along its own x and turned `yaw` degrees about +y.
struct Piece {
  WorldPos at;
  f32 lift = 0.0f;
  f32 width = 1.0f;
  f32 yaw = 0.0f;
};
Vector<Piece> g_pieces;
bool pieces_open(const JsonValue&, const scene_gen::Context&, void** state, std::string*) {
  *state = nullptr;
  return true;
}
void pieces_close(void*) noexcept {}
scene_gen::Placement piece_placement(const Piece& piece, const scene_gen::Ground& ground) {
  scene_gen::Placement p;
  p.position = piece.at;
  p.position.y = ground.floor(piece.at) + static_cast<f64>(piece.lift);
  p.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, radians(piece.yaw));
  p.scale = Vec3{piece.width, 1.0f, 1.0f};
  return p;
}
bool pieces_expand(void*, const scene_gen::Context& context, scene_gen::Placements& out,
                   std::string*) {
  out.meshes.push_back(scene_gen::PlacementMesh{"pieces/box.glb", "pieces/box", 0, {}, 0.0f});
  for (const Piece& piece : g_pieces)
    out.instances.push_back(piece_placement(piece, context.ground));
  out.things = g_pieces.size();
  return true;
}
constexpr scene_gen::PlacementGeneratorDesc k_pieces{.name = "scene-gen-test-pieces",
                                                     .open = &pieces_open,
                                                     .close = &pieces_close,
                                                     .expand = &pieces_expand};
const scene_gen::Registrar k_pieces_registrar{k_pieces};

// `g_pieces` read through the scene reader over the sawtooth, and each made the GPU's instance the
// way `load_scene` makes one — `make_instance`: the mesh's `fit`, then the placement, composed in
// f64 by `instance_translation` and stored as a cell and a local. The instance records are the
// bytes the GPU scene uploads.
void read_pieces(const test::TempDir& tmp, const Mat4& fit, Vector<SceneInstance>& sources,
                 Vector<gfx::InstanceDesc>& out) {
  const std::string path = tmp.file("pieces.json");
  REQUIRE(write_text(path, R"({"format":"engine.scene.v1","name":"pieces",)"
                           R"("terrain":{"size":17,"extent":20,"provider":"scene-gen-test-saw"},)"
                           R"("placements":[{"generator":"scene-gen-test-pieces","params":{}}]})"));
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  SceneData scene;
  scene.parts.resize(desc.meshes.size());
  scene.mesh_fit.resize(desc.meshes.size(), fit);
  for (const SceneInstance& source : desc.instances) {
    if (desc.mesh_info[source.mesh].name != "pieces/box") continue;  // the terrain
    gfx::InstanceDesc instance;
    REQUIRE_MESSAGE(make_instance(scene, source, 0, instance, &error), error);
    sources.push_back(source);
    out.push_back(instance);
  }
  REQUIRE(out.size() == g_pieces.size());
}

}  // namespace

// **A placement lands within 2 µm of where its generator put it, anywhere** (ADR-0053;
// scene_gen.md, "Far from the origin"). A box 16.123456789 m by -7.654321098 m from each far site
// (and one 0.4 µm either side of a cell's edge there), turned and lifted, under a fit like a
// content mesh's: the generator's `WorldPos` and the mesh's fit composed in f64 is where the
// instance's cell and local put the mesh's origin, to the local's own rounding (half a float step
// at 64 m, 1.9 µm), and the floor it stands on is the ground's at the millimetre it means:
// measured 0.83 µm and 1.12 µm at every site (2026-10-06, MSVC). Until then a placement was a
// float32 world position, and the same boxes stood 3.2 mm off at 419 km and 0.39 m at 10,000 km and
// 1e8 m (docs/experiments/far-from-origin-2026-10-04.md, "Part 3: placements").
TEST_CASE("renderer: a placement lands within 2 um of where its generator put it, far out too") {
  const test::TempDir tmp("renderer_scene_gen_far");
  const Mat4 fit = scaling(Vec3{0.75f, 0.75f, 0.75f}) * translation(Vec3{-0.3125f, 0.5f, 0.1875f});
  const f64 sites[] = {0.0, 419072.0, 10000000.0, 100000000.0};
  const DVec3 offsets[] = {DVec3{16.123456789, 0.0, -7.654321098},
                           DVec3{-0.0000004, 0.0, 0.0000004}};  // either side of a cell's edge
  g_pieces.clear();
  for (const f64 site : sites) {
    for (const DVec3& offset : offsets)
      g_pieces.push_back(Piece{WorldPos{site, 0.0, -site} + offset, 1.25f, 1.0f, 30.0f});
  }
  Vector<SceneInstance> sources;
  Vector<gfx::InstanceDesc> got;
  read_pieces(tmp, fit, sources, got);
  for (u32 k = 0; k < g_pieces.size(); ++k) {
    const Piece& piece = g_pieces[k];
    // The frame where the generator put it — on the sawtooth's floor at its millimetre — and the
    // fit's offset turned and scaled, added in f64.
    const WorldPos frame{
        piece.at.x, static_cast<f64>(saw_of(scene_gen::nearest_mm(piece.at.x))) + 1.25, piece.at.z};
    CHECK(sources[k].origin == frame);
    const scene_gen::Placement p = piece_placement(piece, scene_gen::Ground{});
    const WorldPos want = frame + DVec3{(mat4_from_transform(p.turn()) * fit).c[3].xyz()};
    const f64 off = length(to_world(gfx::instance_cell(got[k])) - want);
    MESSAGE(sites[k / 2] << " m" << std::string(k % 2 == 1 ? " at a cell's edge" : "")
                         << ": the mesh's origin " << off << " m from where the generator put it");
    CHECK(off <= 2.0e-6);
  }
}

// **Two pieces laid to touch far out leave no gap** (ADR-0053). A box 0.6 m wide and one 0.8 m
// wide, their faces meeting 0.3 m short of a cell's edge with the boxes on either side of it, at
// 419 km, 10,000 km and 1e8 m; the faces measured as every pass measures a vertex, in the frame of
// an eye at the seam (`gfx::instance_matrix`, `instance_point` in shaders/scene.slang). The gap is
// within a local's rounding at the size of the cell (two half steps at 64 m, 3.8 µm): measured
// 1.55 µm closed at 419 km and 10,000 km and 1.58 µm at 1e8 m. When the generator placed in float32
// world coordinates (the old arithmetic, put back to measure it) the faces were 12.5 mm closed at
// 419 km, 0.3 m open at 10,000 km and 0.7 m closed at 1e8 m
// (docs/experiments/far-from-origin-2026-10-04.md, "Part 3: placements").
TEST_CASE("renderer: two pieces laid to touch far out leave no gap") {
  const test::TempDir tmp("renderer_scene_gen_touch");
  const f64 edges[] = {419072.0, 10000000.0, 100000000.0};
  g_pieces.clear();
  for (const f64 edge : edges) {
    g_pieces.push_back(Piece{WorldPos{edge - 0.6, 0.0, 3.7}, 0.5f, 0.6f, 0.0f});
    g_pieces.push_back(Piece{WorldPos{edge + 0.1, 0.0, 3.7}, 0.5f, 0.8f, 0.0f});
  }
  Vector<SceneInstance> sources;
  Vector<gfx::InstanceDesc> got;
  read_pieces(tmp, Mat4::identity(), sources, got);
  for (u32 e = 0; e < 3; ++e) {
    const WorldEye eye = to_eye(WorldPos{edges[e] - 0.3, 1.0, 3.7});
    const f32 east =
        transform_point(gfx::instance_matrix(got[2 * e], eye), Vec3{0.5f, 0.0f, 0.0f}).x;
    const f32 west =
        transform_point(gfx::instance_matrix(got[2 * e + 1], eye), Vec3{-0.5f, 0.0f, 0.0f}).x;
    const f32 gap = west - east;
    MESSAGE(edges[e] << " m: the faces laid to touch are " << gap << " m apart");
    CHECK(std::fabs(gap) <= 4.0e-6f);
  }
}

// **A scene file's scatter far out is its twin by the origin, moved** (ADR-0053; renderer.md,
// "Positions in the files and on the wire"; `engine.scene.Scatter` version 2). The centre is a
// `worldpos` and each instance's place is the centre plus the float32 offset the seed draws, added
// in f64, so a scatter at 419 km, 10,000 km and 1e8 m — and one whose centre is a 1024th of a metre
// short of a cell's edge 10,000 km out, so its instances stand either side of it — puts every
// instance exactly where the same scatter by the origin puts it, moved by the centre; and a
// grounded one stands on the sawtooth at the millimetre it is at. Until 2026-10-07 the centre was a
// float32 `vec2` and the place float32 world metres: at 10,000 km a metre's grid.
TEST_CASE("renderer: a scene file's scatter far out is its twin by the origin, moved") {
  const test::TempDir tmp("renderer_scatter_far");
  struct Centre {
    f64 x;
    f64 z;
  };
  const Centre centres[] = {{0.0, 0.0},
                            {419072.0, -419072.0},
                            {10000000.0, 10000000.0},
                            {100000000.0, -100000000.0},
                            {10000000.0 + 64.0 - 0.0009765625, 10000000.0}};
  constexpr u32 k_count = 16;
  Vector<SceneInstance> read[5];
  for (u32 c = 0; c < 5; ++c) {
    // The same two scatters, in the same places in the file (a scatter's seed is its own and its
    // index's): one grounded, one at a height of its own. The centre's y is not read.
    char centre[128];
    std::snprintf(centre, sizeof(centre), "[%.17g, 123.5, %.17g]", centres[c].x, centres[c].z);
    const std::string path = tmp.file("scatter-" + std::to_string(c) + ".json");
    REQUIRE(write_text(
        path,
        std::string(R"({"format":"engine.scene.v1","name":"scatter",)") +
            R"("meshes":[{"name":"marker","path":"marker.glb"}],)" +
            R"("terrain":{"size":17,"extent":20,"provider":"scene-gen-test-saw"},)" +
            R"("scatters":[{"mesh":0,"center":)" + centre +
            R"(,"radius_min":2,"radius_max":6,"count":16,"seed":9,"y":0.25},)" +
            R"({"mesh":0,"center":)" + centre +
            R"(,"radius_min":2,"radius_max":6,"count":16,"seed":9,"ground":false,"y":1.5}]})"));
    SceneDesc desc;
    std::string error;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    REQUIRE(desc.instances.size() == 2 * k_count + 1);  // and the terrain's
    for (u32 k = 0; k < 2 * k_count; ++k)
      read[c].push_back(desc.instances[k]);
  }
  // By the origin each place is the offset itself, exactly: the centre is zero.
  const Vector<SceneInstance>& home = read[0];
  u32 off = 0, lifted = 0, floated = 0, west = 0, east = 0;
  for (u32 c = 1; c < 5; ++c) {
    for (u32 k = 0; k < 2 * k_count; ++k) {
      const SceneInstance& got = read[c][k];
      // The centre plus the offset in f64, as the reader adds them, and nothing in between.
      off += got.origin.x == centres[c].x + home[k].origin.x &&
                     got.origin.z == centres[c].z + home[k].origin.z &&
                     got.transform.position == Vec3{} &&
                     std::memcmp(&got.transform.rotation, &home[k].transform.rotation,
                                 sizeof(Quat)) == 0 &&
                     got.transform.scale == home[k].transform.scale
                 ? 0u
                 : 1u;
      if (k < k_count) {
        // Grounded: `y` above the sawtooth at the millimetre the instance is at.
        const f64 want = 0.25 + static_cast<f64>(saw_of(scene_gen::nearest_mm(got.origin.x)));
        lifted += got.origin.y == want ? 0u : 1u;
      } else {
        floated += got.origin.y == 1.5 ? 0u : 1u;
      }
      if (c == 4) {
        west += got.origin.x < 10000064.0 ? 1u : 0u;
        east += got.origin.x > 10000064.0 ? 1u : 0u;
      }
    }
  }
  MESSAGE("scatters far out: " << off << " places off their twins', " << lifted
                               << " grounded off the millimetre's height, " << floated
                               << " floated off theirs; at the cell's edge " << west
                               << " instances west of it and " << east << " east");
  CHECK(off == 0u);
  CHECK(lifted == 0u);
  CHECK(floated == 0u);
  CHECK(west > 0u);
  CHECK(east > 0u);
}

namespace {

// Two grounds of this test's own that move — a ramp sliding along x — one that says its heights
// are right wherever a cell reaches (`k_ground_millimetres`) and one that does not.
f32 glide_height(const void*, f32 x, f32) noexcept { return 0.5f * x; }
bool glide_evaluate(const void*, f64, const scene_gen::Lattice&, i32, i32, u32, u32, u32, u32,
                    std::span<f32> out) noexcept {
  for (f32& h : out)
    h = 0.0f;
  return true;
}
constexpr scene_gen::GroundOps k_glide_ops{.height = &glide_height, .evaluate = &glide_evaluate};
bool glide_make(const scene::Terrain&, const scene_gen::Context&, scene_gen::GroundProvider& out,
                std::string*) {
  out = scene_gen::GroundProvider(&k_glide_ops, nullptr);
  return true;
}
constexpr scene_gen::GroundProviderDesc k_glide{
    .name = "scene-gen-test-glide", .make = &glide_make, .flags = scene_gen::k_ground_moves};
const scene_gen::Registrar k_glide_registrar{k_glide};
constexpr scene_gen::GroundProviderDesc k_glide_mm{
    .name = "scene-gen-test-glide-mm",
    .make = &glide_make,
    .flags = scene_gen::k_ground_moves | scene_gen::k_ground_millimetres};
const scene_gen::Registrar k_glide_mm_registrar{k_glide_mm};
constexpr scene_gen::GroundProviderDesc k_still_mm{
    .name = "scene-gen-test-still-mm", .make = &saw_make, .flags = scene_gen::k_ground_millimetres};
const scene_gen::Registrar k_still_mm_registrar{k_still_mm};

}  // namespace

// **The world's tiles are drawn only from a ground that is right wherever a cell reaches**
// (ADR-0053; renderer.md, "The ground from the world's tiles"; scene_gen.md, "Far from the
// origin"). The tiles go wherever the camera does, so a provider whose heights are float arithmetic
// of absolute metres — the renderer's waves, and here a moving ground that does not say otherwise —
// would draw a tile 420 km out from a neighbour's heights. `resolve_settings` asks the provider's
// descriptor (`scene_gen::k_ground_millimetres`), as it asks whether it moves, and draws the
// scene's grid instead, with a sentence. The answer does not depend on where the camera is: the
// line is the provider's, which is why there is no far site here.
TEST_CASE("renderer: the world's tiles are drawn only from a ground with millimetre entries") {
  gfx::DeviceFeatures features;
  features.buffer_int64_atomics = true;
  features.mesh_shader = true;
  struct Case {
    const char* provider;
    bool tiles;
  };
  const Case cases[] = {{"scene-gen-test-glide-mm", true},
                        {"scene-gen-test-still-mm", true},
                        {"scene-gen-test-glide", false},  // moves, and says nothing of millimetres
                        {"waves", false}};                // neither
  for (const Case& c : cases) {
    SceneData data;
    data.terrain.enabled = true;
    data.terrain.provider = c.provider;
    data.terrain_mesh = 0;
    for (const bool by_setting : {true, false}) {
      RenderSettings settings;
      settings.terrain_tiles = by_setting;
      data.world.enabled = !by_setting;
      data.world.ground = !by_setting;
      ResolvedSettings resolved;
      resolve_settings(settings, features, &data, resolved);
      CHECK_MESSAGE(resolved.terrain_tiles == c.tiles, c.provider);
      // A ground that moves keeps its levels (the time-lapse draws the grid) whether or not it
      // gets the tiles.
      CHECK(resolved.terrain_levels == (terrain_moves(data.terrain) || c.tiles));
    }
  }
}

// An authored tile set's ground enters the terrain's hash by its content, not its paths
// (tileset.md, "The provider"; terrain.h, `terrain_hash`): a heightfield rewritten behind the same
// path, or a set rebuilt behind the same manifest, is another hash and another cached render mesh;
// the same files at another path, or under another derived-data root, are the same hash. The files
// are written by hand with the fields the tileset capability writes, because this test runs where
// that capability is not linked. And a terrain without a tile set keeps the hash it had: the waves'
// and a dunes terrain's are pinned from before the tile set entered it.
TEST_CASE("renderer: a tile set enters the terrain hash by its content, not its path") {
  const test::TempDir tmp("renderer_terrain_tiles_hash");
  const auto header = [](const char* data_hash) {
    return std::string(R"({"format":"engine.terrain.heightfield","version":1,"width":65,)") +
           R"("height":65,"spacing_mm":1000,"origin_mm":[0,0],"vertical_mm_per_unit":1000,)" +
           R"("data":"hf.f32","data_hash":")" + data_hash + "\"}";
  };
  const std::string hf = tmp.file("hf.json");
  REQUIRE(write_text(hf, header("00000000000000a1")));
  TerrainDesc desc;
  desc.provider = "tiles";
  desc.tiles.emplace();
  desc.tiles->heightfield = hf;
  const u64 first = terrain_hash(desc);
  CHECK(terrain_hash(desc) == first);
  // The grid rewritten (a new ridge pad): the header's data hash moves, and so does the terrain's.
  REQUIRE(write_text(hf, header("00000000000000b2")));
  CHECK(terrain_hash(desc) != first);
  REQUIRE(write_text(hf, header("00000000000000a1")));
  CHECK(terrain_hash(desc) == first);
  // The same header elsewhere, and another cache root: the same ground.
  const test::TempDir elsewhere("renderer_terrain_tiles_hash_moved");
  const std::string moved = elsewhere.file("hf.json");
  REQUIRE(write_text(moved, header("00000000000000a1")));
  TerrainDesc other = desc;
  other.tiles->heightfield = moved;
  other.tiles->ddc = tmp.file("ddc");
  CHECK(terrain_hash(other) == first);
  // The block's transform and build options are the build key's, so they are the hash's too.
  other.tiles->vertical_scale = 2.0f;
  CHECK(terrain_hash(other) != first);
  other = desc;
  other.tiles->origin = WorldPos{64.0, 0.0, 0.0};
  CHECK(terrain_hash(other) != first);
  other = desc;
  other.tiles->cells = 32;
  CHECK(terrain_hash(other) != first);
  // A built set by its manifest: the build key and the set's hash.
  const auto manifest = [](const char* hash) {
    return std::string(R"({"format":"engine.tileset","version":1,"key":"0123456789abcdef",)") +
           R"("source_hash":"00000000000000a1","source":"hf.json","cells":64,"spacing_mm":1000,)" +
           R"("origin_mm":[0,0],"width":65,"height":65,"vertical_scale":1,"offset_y_mm":0,)" +
           R"("ring_spacing_mm":2000,"far_ratio":4,"far_levels":6,"chain":[8000],"levels":[],)" +
           R"("hash":")" + hash + "\"}";
  };
  const std::string built = tmp.file("manifest.json");
  REQUIRE(write_text(built, manifest("1111111111111111")));
  TerrainDesc set;
  set.provider = "tiles";
  set.tiles.emplace();
  set.tiles->manifest = built;
  const u64 by_manifest = terrain_hash(set);
  CHECK(by_manifest != first);
  REQUIRE(write_text(built, manifest("2222222222222222")));
  CHECK(terrain_hash(set) != by_manifest);
  REQUIRE(write_text(built, manifest("1111111111111111")));
  CHECK(terrain_hash(set) == by_manifest);
  // A file that is not there is a hash too (the provider refuses it when it is made).
  set.tiles->manifest = tmp.file("missing.json");
  CHECK(terrain_hash(set) != by_manifest);

  // Pinned before the tile set entered the hash (main 856ac545): the waves' default and a dunes
  // terrain with a ridge and a basin keep their hashes, and so their cached meshes.
  const TerrainDesc waves;
  TerrainDesc dunes;
  dunes.provider = "dunes";
  dunes.generator = TerrainGenerator::dunes;
  dunes.seed = 23;
  dunes.time_s = 86400.0;
  TerrainRidge ridge;
  ridge.from = Vec2{-100.0f, 20.0f};
  ridge.to = Vec2{100.0f, 40.0f};
  ridge.height = 30.0f;
  ridge.width = 40.0f;
  dunes.ridges.push_back(ridge);
  TerrainBasin basin;
  basin.center = Vec2{0.0f, -50.0f};
  basin.radius = 30.0f;
  basin.depth = 4.0f;
  dunes.basins.push_back(basin);
  CHECK(terrain_hash(waves) == 13453624538570071608ull);
  CHECK(terrain_hash(dunes) == 8709113653536985860ull);
}

// **Every field of a ground edit enters the terrain's hash** (W98; tileset.md, "Ground edits that
// raise as well as lower"): the hash reads each edit's canonical bytes. Until W98 it named a cut's
// points, widths, depths and bank slope one by one, so a cut that changed only its side slopes, its
// rounding or its flood bed drew the render mesh cached for the cut before it (found by W93).
TEST_CASE("renderer: every field of a ground edit enters the terrain hash") {
  const test::TempDir tmp("renderer_terrain_edit_hash");
  const std::string hf = tmp.file("hf.json");
  REQUIRE(write_text(hf, std::string(R"({"format":"engine.terrain.heightfield","version":1,)") +
                             R"("width":65,"height":65,"spacing_mm":1000,"origin_mm":[0,0],)" +
                             R"("vertical_mm_per_unit":1000,"data":"hf.f32",)" +
                             R"("data_hash":"00000000000000a1"})"));
  TerrainDesc desc;
  desc.provider = "tiles";
  desc.tiles.emplace();
  desc.tiles->heightfield = hf;
  const u64 bare = terrain_hash(desc);
  scene::TerrainEdit cut;
  cut.name = "run";
  cut.points = {WorldPos{5.0, 0.0, 20.0}, WorldPos{35.0, 0.0, 20.0}};
  cut.width_m = {3.0f, 3.0f};
  cut.depth_m = {0.6f, 0.6f};
  desc.tiles->edits.push_back(cut);
  const u64 first = terrain_hash(desc);
  CHECK(first != bare);
  CHECK(terrain_hash(desc) == first);
  const auto changed = [&](auto edit) {
    TerrainDesc other = desc;
    edit(other.tiles->edits[0]);
    return terrain_hash(other);
  };
  CHECK(changed([](scene::TerrainEdit& e) { e.bank_round = 0.5f; }) != first);
  CHECK(changed([](scene::TerrainEdit& e) {
          e.bank_slope_left = {0.5f, 0.5f};
          e.bank_slope_right = {2.0f, 2.0f};
        }) != first);
  CHECK(changed([](scene::TerrainEdit& e) { e.scarp_slope = 2.0f; }) != first);
  CHECK(changed([](scene::TerrainEdit& e) { e.mode = scene::TerrainEditMode::Bench; }) != first);
  CHECK(changed([](scene::TerrainEdit& e) { e.name = "run"; }) == first);
}
