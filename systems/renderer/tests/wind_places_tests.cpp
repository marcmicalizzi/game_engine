// The wind at a place, read by the trees and the water (wind_places.h, W215; gfx.md, "The wind at
// a place"): the opt-in's refusals, and the trees' rule at an ease of 0 drawing exactly the free
// wind. The fixture's counts are systems/water's (wind_street_tests.cpp: it has water). No device.
#include <core/log/log.h>
#include <core/memory/memory.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/wind_places.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <thread>

using namespace engine;
using namespace engine::renderer;

// Before the tile is there (an ease of 0) a tree takes exactly the free wind: the same direction
// and strength bits, so a frame before the field draws what a scene with no field draws.
namespace {
Vec2 unit_deg(f64 deg) {
  const f64 a = deg * 3.14159265358979323846 / 180.0;
  return Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))};
}
}  // namespace

TEST_CASE("wind places: at an ease of 0 a tree takes the free wind to the bit") {
  const FloraPlace calm{0.1f, 0.3f, 1.5f};
  const Vec2 to = unit_deg(37.0);
  Vec2 here{};
  f32 strength = 0.0f;
  flora_place_wind(calm, 0.0f, to, 1.37f, 0.9f, here, strength);
  CHECK(here.x == to.x);
  CHECK(here.y == to.y);
  CHECK(strength == 1.37f);
  flora_place_wind(calm, 1.0f, to, 1.37f, 0.9f, here, strength);
  CHECK(strength < 1.0f);
}

TEST_CASE("wind places: the opt-in is refused with a sentence where it is out of range") {
  std::string error;
  WindFieldOptIn out;
  scene::WindField field;
  field.cell_m = 1.0f;
  CHECK_FALSE(read_scene_wind_field(field, "s.json", out, error));
  CHECK(error.find("cell_m") != std::string::npos);
  field.cell_m = 4.0f;
  field.layers_m.push_back(6.0f);
  field.layers_m.push_back(2.0f);
  CHECK_FALSE(read_scene_wind_field(field, "s.json", out, error));
  CHECK(error.find("layers_m[1]") != std::string::npos);
  field.layers_m.clear();
  field.builder = "no such builder";
  CHECK_FALSE(read_scene_wind_field(field, "s.json", out, error));
  CHECK(error.find("which this build does not have") != std::string::npos);
  field.builder.clear();
  if (gfx::find_wind_field_builder("field") != nullptr) {
    CHECK(read_scene_wind_field(field, "s.json", out, error));
    CHECK(out.builder == "field");
  }
  gfx::WindFieldBuildDesc desc;
  CHECK_FALSE(scene_wind_tile({}, out, desc, &error));
  CHECK(error.find("no instance declares a collision box") != std::string::npos);
}

// The load refuses what the schema says is refused, so a file it accepts is one the first frame
// can build: no box, (with the capability) a box so large that even the tile that reads it alone
// has a sector grid past the build's ceiling, an area that is not a rectangle, and more than 512
// tiles. Since W271 a field past 512 cells a side is tiles of the world and is not refused. In a
// build without the capability the numbers read the same sentence and the rest is refused for the
// builder it lacks.
TEST_CASE("wind places: the load refuses a field its first frame could not build") {
  scene::WindField field;
  SceneDesc desc;
  std::string error;
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("no instance declares a collision box") != std::string::npos);
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{5.0f, 6.0f, 5.0f};
  box.center = Vec3{0.0f, 6.0f, 0.0f};
  desc.colliders.push_back(box);
  SceneInstance a;
  a.transform = Transform3::identity();
  a.collider = 1;
  desc.instances.push_back(a);
  SceneInstance b = a;
  b.origin = WorldPos{4000.0, 0.0, 0.0};
  desc.instances.push_back(b);
  // Two boxes 4 km apart do not fit one tile of 512 cells. **A field that names no area and does
  // not fit one tile is refused by name** (W271): it would be every tile over the boxes' extent,
  // which on a city is hours of one worker. Asked for by area, they are tiles of the world (17 by 2
  // of 256 m), each built round the zones that reach it.
  const bool has_builder = gfx::find_wind_field_builder("field") != nullptr;
  {
    Vector<gfx::WindFieldBox> boxes;
    scene_wind_boxes(desc, boxes);
    WindFieldOptIn opt_in;
    Vector<gfx::WindFieldBuildDesc> tiles;
    const std::span<const gfx::WindFieldBox> all(boxes.data(), boxes.size());
    CHECK_FALSE(scene_wind_tiles(all, opt_in, nullptr, tiles, &error));
    CHECK(error.find("more than 512 cells a side") != std::string::npos);
    CHECK(error.find("sky.wind.field.area_m") != std::string::npos);
    CHECK(tiles.empty());
    CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
    CHECK(error.find("sky.wind.field.area_m") != std::string::npos);
    opt_in.area_m = {-64.0, -64.0, 4064.0, 64.0};
    REQUIRE(scene_wind_tiles(all, opt_in, nullptr, tiles, &error));
    CHECK(tiles.size() == 17u * 2u);
    CHECK(tiles[0].reach);
  }
  field.area_m = {-64.0f, -64.0f, 4064.0f, 64.0f};
  if (has_builder) {
    CHECK(check_scene_wind_field(field, desc, "s.json", error));
  } else {
    CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
    CHECK(error.find("which this build does not have") != std::string::npos);
  }
  // A slab 600 m across the x wind, 30 m deep and 300 m high, at 2 m cells: even the tile that
  // reads it alone wants a grid of hundreds of millions of cells (its cavity alone is about 1.4 km
  // long), tens of GB at the build's 52 bytes a cell, where the tile kept would be 2 MB. With no
  // area it does not fit one tile (556 cells along z) and is refused by name; asked for by area,
  // its tiles are refused at the ceiling, the tile named.
  desc.instances.pop_back();
  desc.colliders[0].half_extents = Vec3{15.0f, 150.0f, 300.0f};
  desc.colliders[0].center = Vec3{0.0f, 150.0f, 0.0f};
  field.cell_m = 2.0f;
  field.margin_m = 256.0f;
  field.area_m.clear();
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("sky.wind.field.area_m") != std::string::npos);
  field.area_m = {-300.0f, -300.0f, 300.0f, 300.0f};
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  if (has_builder) {
    CHECK(error.find("cells, over the build's ceiling of " +
                     std::to_string(gfx::k_wind_field_max_sector_cells)) != std::string::npos);
    CHECK(error.find("in its tile from (") != std::string::npos);
    // One tile with no area past the ceiling is refused at the ceiling and pointed at the area.
    desc.colliders[0].half_extents = Vec3{15.0f, 150.0f, 100.0f};
    field.area_m.clear();
    CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
    CHECK(error.find("over the build's ceiling of") != std::string::npos);
    CHECK(error.find("sky.wind.field.area_m") != std::string::npos);
    // A 10 by 10 m box 12 m high is accepted.
    desc.colliders[0].half_extents = Vec3{5.0f, 6.0f, 5.0f};
    desc.colliders[0].center = Vec3{0.0f, 6.0f, 0.0f};
    field.margin_m = 32.0f;
    CHECK(check_scene_wind_field(field, desc, "s.json", error));
  } else {
    CHECK(error.find("which this build does not have") != std::string::npos);
  }
  // An area that is not a rectangle is refused with a sentence; a request past 512 tiles too.
  field.area_m = {0.0f, 0.0f, -10.0f, 10.0f};
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("area_m") != std::string::npos);
  // Three numbers, and a corner past 10,000 km, are refused the same way.
  field.area_m = {0.0f, 0.0f, 10.0f};
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("area_m") != std::string::npos);
  field.area_m = {0.0f, 0.0f, 2.0e7f, 10.0f};
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("area_m") != std::string::npos);
  field.area_m = {0.0f, 0.0f, 8000.0f, 8000.0f};
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("tiles of 128 m, over the 512 a request may keep") != std::string::npos);
}

// **A scene that fits one tile builds the tile it built** (W271): no area, a tile under 512 cells
// a side and its sector grids under the ceiling plan exactly W215's one desc, not the tiled form,
// so its bytes are the bytes since W215. An area asked for plans the world's tiles instead.
TEST_CASE("wind places: a field that fits one tile plans that one tile, as before") {
  const gfx::WindFieldBox boxes[2] = {{40.0, 30.0, 8.0, 6.0, 1.0, 0.0, 0.0, 12.0},
                                      {70.0, 30.0, 6.0, 6.0, 1.0, 0.0, 0.0, 9.0}};
  WindFieldOptIn opt_in;
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  gfx::WindFieldBuildDesc one;
  std::string error;
  REQUIRE(scene_wind_tile(boxes, opt_in, one, &error));
  Vector<gfx::WindFieldBuildDesc> plan;
  REQUIRE(scene_wind_tiles(boxes, opt_in, builder, plan, &error));
  REQUIRE(plan.size() == 1u);
  CHECK_FALSE(plan[0].reach);
  CHECK(plan[0].corner_x_mm == one.corner_x_mm);
  CHECK(plan[0].corner_z_mm == one.corner_z_mm);
  CHECK(plan[0].nx == one.nx);
  CHECK(plan[0].nz == one.nz);
  CHECK(plan[0].ground_y == one.ground_y);
  CHECK(plan[0].boxes.size() == 2u);
  opt_in.area_m = {0.0, 0.0, 300.0, 100.0};
  REQUIRE(scene_wind_tiles(boxes, opt_in, builder, plan, &error));
  CHECK(plan.size() == 2u);
  CHECK(plan[1].corner_x_mm == 256000);
  CHECK(plan[1].reach);
}

// **W270: a box turned a quarter about x or z is an obstacle**, its footprint its eight corners'
// extent: a 10 by 6 by 4 m box (half extents) turned a quarter about +x lays its y axis along z
// (12 m across, 8 m high) and one turned a quarter about +z stands its x axis up (20 m high) and
// lays its y axis along x. Before W270 both were left out without a message.
TEST_CASE("wind places: a box turned a quarter about x or z stands on its turned footprint") {
  SceneDesc desc;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{10.0f, 6.0f, 4.0f};
  box.center = Vec3{0.0f, 10.0f, 0.0f};
  box.turn = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, 0.5f * k_pi);
  desc.colliders.push_back(box);
  box.turn = quat_from_axis_angle(Vec3{0.0f, 0.0f, 1.0f}, 0.5f * k_pi);
  desc.colliders.push_back(box);
  SceneInstance a;
  a.transform = Transform3::identity();
  a.collider = 1;
  desc.instances.push_back(a);
  a.collider = 2;
  a.origin = WorldPos{100.0, 0.0, 0.0};
  desc.instances.push_back(a);
  Vector<gfx::WindFieldBox> boxes;
  scene_wind_boxes(desc, boxes);
  REQUIRE(boxes.size() == 2u);
  // About x: x stays the bearing; across it the y axis' 6, up the z axis' 4.
  CHECK(boxes[0].axis_x == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(boxes[0].half_x == doctest::Approx(10.0).epsilon(1e-5));
  CHECK(boxes[0].half_z == doctest::Approx(6.0).epsilon(1e-5));
  CHECK(boxes[0].top_y - boxes[0].base_y == doctest::Approx(8.0).epsilon(1e-5));
  // About z: x stands up, so the bearing is z's and the y axis lies along x: a footprint of 8 m
  // along the bearing by 12 m across it, and 20 m high.
  CHECK(std::fabs(boxes[1].axis_x) < 1e-6);
  CHECK(std::fabs(boxes[1].axis_z) == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(boxes[1].half_x == doctest::Approx(4.0).epsilon(1e-5));
  CHECK(boxes[1].half_z == doctest::Approx(6.0).epsilon(1e-5));
  CHECK(boxes[1].top_y - boxes[1].base_y == doctest::Approx(20.0).epsilon(1e-5));
  CHECK(boxes[1].x == 100.0);
}

namespace {

// **A city fixture** (W271; the Toronto proof of concept's G-T75, its scene never read): 5,257
// boxes over 3 km (x) by 5 km (z) on a jittered lattice, turned 16.7 degrees as a city's grid is,
// on ground falling 30 m to z = 0 (the lake's side), footprints of 16 to 44 m, four in five low
// (8 to 20 m), one in six mid-rise (20 to 120 m), one in thirty a tower (120 to 270 m) within
// 900 m of a core at (1500, 1200). A fixed linear congruential sequence, the same boxes everywhere.
struct CityRandom {
  u64 state = 0x2545f4914f6cdd1dull;
  f64 next() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) * (1.0 / 9007199254740992.0);
  }
};

Vector<gfx::WindFieldBox> city_fixture() {
  Vector<gfx::WindFieldBox> out;
  CityRandom rng;
  const f64 c = 0.95782628522115132, s = 0.28736252973540483;  // cos, sin of 16.7 degrees
  const u32 cols = 57, rows = 95;                              // 5,415 sites, the first 5,257 kept
  const f64 step_x = 3000.0 / cols, step_z = 5000.0 / rows;
  for (u32 r = 0; r < rows && out.size() < 5257u; ++r)
    for (u32 q = 0; q < cols && out.size() < 5257u; ++q) {
      gfx::WindFieldBox b;
      b.x = (static_cast<f64>(q) + 0.2 + 0.6 * rng.next()) * step_x;
      b.z = (static_cast<f64>(r) + 0.2 + 0.6 * rng.next()) * step_z;
      b.half_x = 8.0 + 14.0 * rng.next();
      b.half_z = 8.0 + 14.0 * rng.next();
      b.axis_x = c, b.axis_z = s;
      const f64 kind = rng.next(), dx = b.x - 1500.0, dz = b.z - 1200.0;
      f64 h = 8.0 + 12.0 * rng.next();
      if (kind > 0.8) h = 20.0 + 100.0 * rng.next();
      if (kind > 0.967 && dx * dx + dz * dz < 900.0 * 900.0) h = 120.0 + 150.0 * rng.next();
      b.base_y = 67.8 + 30.0 * (b.z / 5000.0);
      b.top_y = b.base_y + h;
      out.push_back(b);
    }
  return out;
}

}  // namespace

// The city's field, planned and sized without building it: as it was before W271 (one tile, every
// box's height from the scene's lowest base, an apron of the tallest box's heights) and as tiles of
// the world. The cells are the build's own memory (52 bytes a cell while its sector is built) and
// time; the tiles kept are what the field holds after. Every tile's grids are under the build's
// ceiling, so the city's count loads; the before is refused.
TEST_CASE("wind places: a city of 5,257 boxes on a slope loads as tiles under the ceiling") {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  if (builder == nullptr || builder->sector_cells == nullptr) return;
  const Vector<gfx::WindFieldBox> city = city_fixture();
  REQUIRE(city.size() == 5257u);
  f64 lowest = 1e300, top = -1e300, tallest = 0.0;
  for (const gfx::WindFieldBox& b : city) {
    lowest = std::min(lowest, b.base_y);
    top = std::max(top, b.top_y);
    tallest = std::max(tallest, b.top_y - b.base_y);
  }
  // Before: one tile at the coarsest cell that fits 512 a side (16 m), heights from the lowest
  // base.
  Vector<gfx::WindFieldBox> before = city;
  for (gfx::WindFieldBox& b : before)
    b.base_y = lowest;
  WindFieldOptIn coarse;
  coarse.cell_m = 16.0;
  gfx::WindFieldBuildDesc one;
  std::string error;
  REQUIRE(scene_wind_tile(std::span<const gfx::WindFieldBox>(before.data(), before.size()), coarse,
                          one, &error));
  const u64 before_cells = builder->sector_cells(one);
  MESSAGE("before W271, one tile of ", one.nx, " x ", one.nz, " cells of 16 m, the tallest ",
          top - lowest, " m from the lowest base (", tallest, " m from its own): ", before_cells,
          " cells in its largest sector grid, ", static_cast<f64>(before_cells) * 52.0 / 1.0e9,
          " GB to build it");
  CHECK(before_cells > gfx::k_wind_field_max_sector_cells);
  // And at 4 m it does not fit one tile at all.
  WindFieldOptIn opt_in;
  opt_in.layers_m = {2.0, 6.0};
  CHECK_FALSE(scene_wind_tile(std::span<const gfx::WindFieldBox>(city.data(), city.size()), opt_in,
                              one, &error));
  // Naming no area it is refused by name (W271), not planned as every tile of the city.
  Vector<gfx::WindFieldBuildDesc> tiles;
  CHECK_FALSE(scene_wind_tiles(std::span<const gfx::WindFieldBox>(city.data(), city.size()), opt_in,
                               builder, tiles, &error));
  CHECK(error.find("sky.wind.field.area_m") != std::string::npos);
  // Asked for over the whole city and a 64 m margin, as tiles of the world at 4 m: every tile under
  // the ceiling.
  opt_in.area_m = {-64.0, -64.0, 3064.0, 5064.0};
  REQUIRE(scene_wind_tiles(std::span<const gfx::WindFieldBox>(city.data(), city.size()), opt_in,
                           builder, tiles, &error));
  u64 most = 0, sum = 0;
  u32 over = 0;
  for (const gfx::WindFieldBuildDesc& t : tiles) {
    const u64 cells = builder->sector_cells(t);
    most = std::max(most, cells);
    sum += cells;
    over += cells > gfx::k_wind_field_max_sector_cells ? 1u : 0u;
  }
  const u64 kept = u64{tiles.size()} * k_wind_tile_cells * k_wind_tile_cells * 2u * 16u * 4u;
  MESSAGE("as tiles: ", tiles.size(), " tiles of 256 m, the largest sector grid ", most, " cells (",
          static_cast<f64>(most) * 52.0 / 1.0e6, " MB to build), the mean ", sum / tiles.size(),
          "; kept at two slices ", static_cast<f64>(kept) / 1048576.0, " MiB");
  CHECK(tiles.size() <= k_wind_place_max_tiles);
  CHECK(over == 0u);
  CHECK(most <= gfx::k_wind_field_max_sector_cells);
  // **What the runners may hold** (W297): the default budget holds the default's four runners on
  // this city's largest grid, and a request of the tunable's 64 starts those four.
  const u64 budget = u64{k_wind_runners_budget_mib} << 20;
  MESSAGE("a runner here holds ", static_cast<f64>(most * k_wind_runner_bytes_per_cell) / 1.0e6,
          " MB; the default budget starts ", wind_field_runners(64, budget, most), " of 64 asked");
  CHECK(wind_field_runners(4, budget, most) == 4u);
  CHECK(wind_field_runners(64, budget, most) == 4u);
}

// **A body's every box is an obstacle, turned by its own turn** (W220; `PropCollision` version 2):
// an instance at (100, 50) whose body is two boxes, the second turned a quarter about +y, gives the
// field two boxes, the first on the instance's axes and the second's long side along z, its first
// axis +x turned to -z. A box with no turn stands on the instance's axes as before.
TEST_CASE("wind places: a body's boxes are the field's, each turned by its own turn") {
  SceneDesc desc;
  PropCollider first;
  first.shape = PropShape::box;
  first.half_extents = Vec3{10.0f, 6.0f, 4.0f};
  first.center = Vec3{10.0f, 6.0f, 4.0f};
  first.parts = 2;
  PropCollider second = first;
  second.half_extents = Vec3{4.0f, 6.0f, 6.0f};
  second.center = Vec3{4.0f, 6.0f, 14.0f};
  second.turn = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.5f * k_pi);
  second.parts = 0;
  desc.colliders.push_back(first);
  desc.colliders.push_back(second);
  SceneInstance a;
  a.transform = Transform3::identity();
  a.origin = WorldPos{100.0, 0.0, 50.0};
  a.collider = 1;
  desc.instances.push_back(a);
  Vector<gfx::WindFieldBox> boxes;
  scene_wind_boxes(desc, boxes);
  REQUIRE(boxes.size() == 2);
  CHECK(boxes[0].x == 110.0);
  CHECK(boxes[0].z == 54.0);
  CHECK(boxes[0].axis_x == 1.0);
  CHECK(boxes[0].axis_z == 0.0);
  CHECK(boxes[0].half_x == 10.0);
  CHECK(boxes[0].half_z == 4.0);
  CHECK(boxes[1].x == 104.0);
  CHECK(boxes[1].z == 64.0);
  CHECK(std::fabs(boxes[1].axis_x) < 1e-6);
  CHECK(boxes[1].axis_z == doctest::Approx(-1.0).epsilon(1e-6));
  CHECK(boxes[1].half_x == doctest::Approx(4.0).epsilon(1e-6));
  CHECK(boxes[1].half_z == doctest::Approx(6.0).epsilon(1e-6));
  CHECK(boxes[1].top_y == doctest::Approx(12.0).epsilon(1e-6));
}

// W323 (terrain.md, "Spaces under the ground"): a house on the street and a platform under it. The
// platform's box is an obstacle standing on the field's ground until the scene declares the
// station, and the field's ground is then the street's; a stair's housing that rises out of the
// station stays, as does a box under the street that no space holds. From the file as read and from
// the loaded scene alike.
TEST_CASE("renderer: a wind box inside a declared space is not a building to the wind") {
  const auto box_of = [](Vec3 half) {
    PropCollider box;
    box.shape = PropShape::box;
    box.half_extents = half;
    box.center = Vec3{0.0f, half.y, 0.0f};  // standing on its instance's origin
    return box;
  };
  const PropCollider colliders[3] = {box_of(Vec3{5.0f, 6.0f, 5.0f}), box_of(Vec3{4.0f, 2.0f, 4.0f}),
                                     box_of(Vec3{1.0f, 7.5f, 1.0f})};
  struct Stands {
    u16 collider;
    Vec3 at;
  };
  // The house, the platform (-12 to -8 m) and, when asked for, the housing (-12 to 3 m).
  const Stands stands[3] = {{1, Vec3{0.0f, 0.0f, 0.0f}},
                            {2, Vec3{30.0f, -12.0f, 0.0f}},
                            {3, Vec3{36.0f, -12.0f, 0.0f}}};
  const auto check = [&](u32 count, bool declared, f64 platform_x, u32 boxes_expected,
                         f64 ground_expected) {
    CAPTURE(count);
    CAPTURE(declared);
    CAPTURE(platform_x);
    SceneDesc desc;
    SceneData data;
    for (const PropCollider& c : colliders) {
      desc.colliders.push_back(c);
      data.colliders.push_back(c);
    }
    for (u32 i = 0; i < count; ++i) {
      Vec3 at = stands[i].at;
      if (i == 1) at.x = static_cast<f32>(platform_x);
      SceneInstance instance;
      instance.transform = Transform3::identity();
      instance.origin =
          WorldPos{static_cast<f64>(at.x), static_cast<f64>(at.y), static_cast<f64>(at.z)};
      instance.collider = stands[i].collider;
      desc.instances.push_back(instance);
      gfx::InstanceDesc placed;
      placed.rows[0] = Vec4{1.0f, 0.0f, 0.0f, at.x};
      placed.rows[1] = Vec4{0.0f, 1.0f, 0.0f, at.y};
      placed.rows[2] = Vec4{0.0f, 0.0f, 1.0f, at.z};
      data.instances.push_back(placed);
      data.instance_colliders.push_back(stands[i].collider);
    }
    if (declared) {
      scene::TerrainSpace station;
      station.name = "station";
      station.polygon = {WorldPos{20.0, 0.0, -10.0}, WorldPos{40.0, 0.0, -10.0},
                         WorldPos{40.0, 0.0, 10.0}, WorldPos{20.0, 0.0, 10.0}};
      station.floor_m = -12.1;
      station.roof_m = -6.0;
      std::string why;
      REQUIRE_MESSAGE(desc.terrain.spaces.build({&station, 1}, {}, &why), why);
      data.terrain.spaces = desc.terrain.spaces;
    }
    Vector<gfx::WindFieldBox> read, loaded;
    scene_wind_boxes(desc, read);
    scene_wind_boxes(data, loaded);
    CHECK(read.size() == boxes_expected);
    CHECK(loaded.size() == boxes_expected);
    CHECK(wind_boxes_hash(std::span<const gfx::WindFieldBox>(read.data(), read.size())) ==
          wind_boxes_hash(std::span<const gfx::WindFieldBox>(loaded.data(), loaded.size())));
    WindFieldOptIn opt_in;
    gfx::WindFieldBuildDesc tile;
    std::string error;
    REQUIRE_MESSAGE(scene_wind_tile(std::span<const gfx::WindFieldBox>(read.data(), read.size()),
                                    opt_in, tile, &error),
                    error);
    CHECK(tile.ground_y == doctest::Approx(ground_expected));
  };
  check(2, false, 30.0, 2, -12.0);
  check(2, true, 30.0, 1, 0.0);
  check(3, true, 30.0, 2, -12.0);  // the housing reaches over the roof
  check(2, true, 60.0, 2, -12.0);  // under the street, in no space
}

// **A body of several boxes among other bodies, on a turned instance, from the file's form and the
// loaded one** (W270). The table holds a lone box, a body of three (the first counting them) and
// another lone box; the instances name them out of order, with one that declares none between. The
// body's instance stands at (74, 20) turned a quarter about +y, which takes the instance's +x to
// the world's -z and its +z to the world's +x, so a point (x, z) of its frame stands at
// (74 + z, 20 - x). By hand:
// - the first box, half 10 by 4 about (10, 4): at (78, 10), its first axis -z;
// - the second, half 4 by 6 about (4, 14), turned a further quarter: at (88, 16), its first axis
//   -x (two quarters);
// - the third, half 2 by 2 about (30, 30), 20 m high: at (104, -10), its first axis -z.
// Every box stands on y = 0, so none is stacked on another.
TEST_CASE("wind places: a body of several boxes is read whole among others, on a turned instance") {
  const auto lone = [](Vec3 half) {
    PropCollider c;
    c.shape = PropShape::box;
    c.half_extents = half;
    c.center = Vec3{0.0f, half.y, 0.0f};
    return c;
  };
  const Quat quarter = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.5f * k_pi);
  Vector<PropCollider> table;
  table.push_back(lone(Vec3{5.0f, 5.0f, 5.0f}));
  PropCollider part = lone(Vec3{10.0f, 6.0f, 4.0f});
  part.center = Vec3{10.0f, 6.0f, 4.0f};
  part.parts = 3;
  table.push_back(part);
  part = lone(Vec3{4.0f, 6.0f, 6.0f});
  part.center = Vec3{4.0f, 6.0f, 14.0f};
  part.turn = quarter;
  part.parts = 0;
  table.push_back(part);
  part = lone(Vec3{2.0f, 10.0f, 2.0f});
  part.center = Vec3{30.0f, 10.0f, 30.0f};
  part.parts = 0;
  table.push_back(part);
  table.push_back(lone(Vec3{1.0f, 2.0f, 3.0f}));

  SceneDesc desc;  // as the file is read
  SceneData data;  // as it is loaded: rows and a 64 m cell an instance
  desc.colliders = table;
  data.colliders = table;
  const auto stand = [&](u16 collider, i32 cell_x, i32 cell_z, Vec3 local, bool turned) {
    SceneInstance a;
    a.origin = WorldPos{64.0 * cell_x, 0.0, 64.0 * cell_z};
    a.transform.position = local;
    if (turned) a.transform.rotation = quarter;
    a.collider = collider;
    desc.instances.push_back(a);
    gfx::InstanceDesc d;
    d.cell = Vec3i{cell_x, 0, cell_z};
    d.rows[0] = turned ? Vec4{0.0f, 0.0f, 1.0f, local.x} : Vec4{1.0f, 0.0f, 0.0f, local.x};
    d.rows[1] = Vec4{0.0f, 1.0f, 0.0f, local.y};
    d.rows[2] = turned ? Vec4{-1.0f, 0.0f, 0.0f, local.z} : Vec4{0.0f, 0.0f, 1.0f, local.z};
    data.instances.push_back(d);
    data.instance_colliders.push_back(collider);
  };
  stand(2, 1, 0, Vec3{10.0f, 0.0f, 20.0f}, true);   // the body of three, at (74, 20)
  stand(5, 3, 0, Vec3{8.0f, 0.0f, 0.0f}, false);    // the last lone box, at (200, 0)
  stand(0, 0, 0, Vec3{0.0f, 0.0f, 0.0f}, false);    // none declared
  stand(1, 0, -2, Vec3{0.0f, 0.0f, 28.0f}, false);  // the first lone box, at (0, -100)

  const struct {
    f64 x, z, axis_x, axis_z, half_x, half_z, top_y;
  } want[] = {
      {78.0, 10.0, 0.0, -1.0, 10.0, 4.0, 12.0},  {88.0, 16.0, -1.0, 0.0, 4.0, 6.0, 12.0},
      {104.0, -10.0, 0.0, -1.0, 2.0, 2.0, 20.0}, {200.0, 0.0, 1.0, 0.0, 1.0, 3.0, 4.0},
      {0.0, -100.0, 1.0, 0.0, 5.0, 5.0, 10.0},
  };
  for (const bool loaded : {false, true}) {
    INFO("from the loaded scene: ", loaded);
    Vector<gfx::WindFieldBox> boxes;
    if (loaded) {
      scene_wind_boxes(data, boxes);
    } else {
      scene_wind_boxes(desc, boxes);
    }
    REQUIRE(boxes.size() == 5u);
    for (u32 i = 0; i < 5u; ++i) {
      INFO("box ", i);
      CHECK(std::fabs(boxes[i].x - want[i].x) < 1e-4);
      CHECK(std::fabs(boxes[i].z - want[i].z) < 1e-4);
      CHECK(std::fabs(boxes[i].axis_x - want[i].axis_x) < 1e-6);
      CHECK(std::fabs(boxes[i].axis_z - want[i].axis_z) < 1e-6);
      CHECK(std::fabs(boxes[i].half_x - want[i].half_x) < 1e-4);
      CHECK(std::fabs(boxes[i].half_z - want[i].half_z) < 1e-4);
      CHECK(std::fabs(boxes[i].base_y) < 1e-4);
      CHECK(std::fabs(boxes[i].top_y - want[i].top_y) < 1e-4);
    }
  }
}

// The renderer's own reading of the field (wind_places.cpp, `sample_tree_places`, which the GPU
// scene's trees call): a tree is read at its mesh bound's centre, placed by its own instance's
// cell and rows. The tile stands in cell 3 (x 192 to 208 m), calm at 6 m (0.75) and calmer at
// 2 m (0.25); the tree's instance is in cell 3 and another instance at the same rows in cell 0.
// Dropping the cell term, reading another instance, or reading the bound's base all read 1 or
// 0.25 instead.
TEST_CASE("wind places: a tree is read at its crown, in its own instance's cell") {
  gfx::WindFieldTile t;
  t.corner_x_mm = 192000;
  t.nx = 4;
  t.nz = 4;
  t.cell_m = 4.0f;
  t.layers_m.push_back(2.0f);
  t.layers_m.push_back(6.0f);
  t.cells.resize(2 * 16 * gfx::k_wind_place_sectors, gfx::WindCell{24, 0, 0, 64});
  for (u32 c = 0; c < 16 * gfx::k_wind_place_sectors; ++c)
    t.cells[c] = gfx::WindCell{8, 0, 0, 64};  // the 2 m slice: 0.25
  t.blend_m.resize(16, u8{20});
  const gfx::WindFieldView view{std::span<const gfx::WindFieldTile>(&t, 1)};
  gfx::InstanceDesc instances[2];
  for (gfx::InstanceDesc& d : instances) {
    d.rows[0].w = 8.0f;
    d.rows[2].w = 8.0f;
  }
  instances[1].cell = Vec3i{3, 0, 0};
  const Vec4 bounds[1] = {Vec4{0.0f, 6.0f, 0.0f, 7.0f}};  // the crown's middle at 6 m
  FloraInstance tree;
  tree.instance = 1;
  tree.mesh = 0;
  Vector<FloraPlace> places;
  const f32 most = sample_tree_places(
      view, unit_deg(30.0), std::span<const FloraInstance>(&tree, 1), instances, bounds, places);
  REQUIRE(places.size() == 1u);
  CHECK(places[0].along == doctest::Approx(0.75).epsilon(1e-6));
  CHECK(places[0].across == doctest::Approx(0.0));
  CHECK(most == 1.0f);
  const WorldPos at = wind_place_of(instances[1], Vec3{0.0f, 6.0f, 0.0f});
  CHECK(at.x == 200.0);
  CHECK(at.y == 6.0);
  CHECK(at.z == 8.0);
}

// The first frame's wait (`renderer.wind.field_wait`, which the GPU scene hands to `frame`): with
// it the first frame has the tile and the trees stand at their places at once (an ease of 1);
// without it the frames read the free wind until the worker is done, and the trees ease in from
// that frame over k_wind_place_ease_s. A start that fails is said once, however many frames ask.
TEST_CASE("wind places: the first frame waits, or the trees ease in; a failure is said once") {
  SceneData data;
  WindFieldOptIn opt_in;
  WindPlaces failed;
  std::string error;
  CHECK_FALSE(failed.start(data, opt_in, &error));  // no box (or, without the capability, no
                                                    // builder)
  failed.fail(error);
  for (u32 n = 0; n < 4; ++n)
    CHECK_FALSE(failed.frame(static_cast<f64>(n), 600.0));
  CHECK(failed.warnings() == 1u);
  if (gfx::find_wind_field_builder("field") == nullptr) return;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{4.0f, 3.0f, 4.0f};
  box.center = Vec3{0.0f, 3.0f, 0.0f};
  data.colliders.push_back(box);
  data.instances.push_back(gfx::InstanceDesc{});
  data.instance_colliders.push_back(u16{1});
  opt_in.margin_m = 8.0;
  WindPlaces waited;
  REQUIRE(waited.start(data, opt_in, &error));
  CHECK(waited.frame(5.0, 600.0));
  CHECK(waited.ready());
  CHECK(waited.weight(5.0) == 1.0f);
  WindPlaces eased;
  REQUIRE(eased.start(data, opt_in, &error));
  f64 now = 0.0;
  while (!eased.frame(now, 0.0) && !eased.failed()) {
    now += 0.001;
    std::this_thread::yield();
  }
  REQUIRE(eased.ready());
  CHECK(eased.arrived_s() == now);
  CHECK(eased.weight(now) == 0.0f);
  CHECK(eased.weight(now + 0.5 * k_wind_place_ease_s) == doctest::Approx(0.5));
  CHECK(eased.weight(now + k_wind_place_ease_s) == 1.0f);
  CHECK(eased.warnings() == 0u);
}

namespace {

// The long form's switch (ENGINE_WIND_CITY_BUILD=1): the city's tiles' builds take minutes each in
// msvc-debug, past a suite's case.
// `1` builds both tiles, `outskirts` or `core` the one (W271: one tile a CTest run, each under its
// own bound); anything else, none.
char first_letter_of(const char* variable) {
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  const char asked = _dupenv_s(&v, &size, variable) == 0 && v != nullptr ? v[0] : '\0';
  std::free(v);
  return asked;
#else
  const char* v = std::getenv(variable);
  return v != nullptr ? v[0] : '\0';
#endif
}
char city_build_asked() { return first_letter_of("ENGINE_WIND_CITY_BUILD"); }
// ENGINE_WIND_CITY_SOLVE=multigrid builds the same tiles by the other solve (W298).
bool city_by_multigrid() { return first_letter_of("ENGINE_WIND_CITY_SOLVE") == 'm'; }
bool city_build_on() {
  const char asked = city_build_asked();
  return asked == '1' || asked == 'o' || asked == 'c' || asked == 's';
}
// Each sector's line as it ends (W277), flushed, so a run its bound ends says how far it got.
void print_city_sector(const void*, u32 sector, const gfx::WindFieldBuildReport& r) {
  std::printf(
      "wind city:   sector %2u: %llu cells, %u sweeps, %u cycles, %.1f s (zones %.1f s), "
      "divergence left %.3g\n",
      sector, static_cast<unsigned long long>(r.sector_cells[sector]), r.sector_sweeps[sector],
      r.sector_cycles[sector], r.sector_seconds[sector], r.sector_zone_seconds[sector],
      r.sector_divergence[sector]);
  std::fflush(stdout);
}

}  // namespace

// **What a city tile's build costs** (W271; wind_field.md, "A field over a city"), behind
// ENGINE_WIND_CITY_BUILD=1 because it takes minutes: an outskirts tile of low and mid-rise blocks
// and the core's tile with the towers (`outskirts` or `core` builds the one), each built through
// the builder as the worker builds it, its cells solved, sweeps, seconds and bytes kept printed.
// Each tile's start and end are printed and flushed as they happen, so a run its bound ends says
// which tile it was in. Its counts are checked, never its seconds. Without the switch it is
// skipped (`doctest::skip`, as the tree's other long forms are), not passed empty.
TEST_CASE("wind places: a city tile's build, outskirts and core (long form)" *
          doctest::skip(!city_build_on())) {
  const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder("field");
  const char asked = city_build_asked();
  if (builder == nullptr || !city_build_on()) return;
  const Vector<gfx::WindFieldBox> city = city_fixture();
  WindFieldOptIn opt_in;
  opt_in.layers_m = {2.0, 6.0};
  opt_in.area_m = {-64.0, -64.0, 3064.0, 5064.0};
  Vector<gfx::WindFieldBuildDesc> tiles;
  std::string error;
  REQUIRE(scene_wind_tiles(std::span<const gfx::WindFieldBox>(city.data(), city.size()), opt_in,
                           builder, tiles, &error));
  // W277's smaller tile (`s`): the outskirts tile's corner, 16 cells a side instead of 64.
  const i64 wanted[3][2] = {{256000, 4352000}, {1536000, 1280000}, {256000, 4352000}};
  for (u32 w = 0; w < 3; ++w) {
    if ((w == 0 && asked != '1' && asked != 'o') || (w == 1 && asked != '1' && asked != 'c') ||
        (w == 2 && asked != 's'))
      continue;
    const i64* at = wanted[w];
    for (gfx::WindFieldBuildDesc& d : tiles) {
      if (d.corner_x_mm != at[0] || d.corner_z_mm != at[1]) continue;
      d.layers_m = std::span<const f64>(opt_in.layers_m.data(), opt_in.layers_m.size());
      d.z0_m = 1.0;
      d.sector_done = &print_city_sector;
      d.multigrid = city_by_multigrid();
      if (w == 2) d.nx = d.nz = 16;
      std::printf(
          "wind city: the tile from (%lld, %lld) m starts by %s, %llu cells in its largest sector "
          "grid\n",
          static_cast<long long>(at[0] / 1000), static_cast<long long>(at[1] / 1000),
          d.multigrid ? "multigrid" : "line",
          static_cast<unsigned long long>(builder->sector_cells(d)));
      std::fflush(stdout);
      gfx::WindFieldTile tile;
      gfx::WindFieldBuildReport report;
      REQUIRE(builder->build(d, tile, &report, &error));
      MESSAGE("the city's tile from (", at[0] / 1000, ", ", at[1] / 1000,
              ") m: ", builder->sector_cells(d), " cells in its largest sector grid, ",
              report.cells_solved, " solved over sixteen, ", report.sweeps_max, " sweeps at most, ",
              report.clamped, " clamped, ", report.seconds, " s, ", tile.bytes(),
              " bytes kept; a zone place's comparisons ",
              static_cast<f64>(report.zone_visits) / static_cast<f64>(report.zone_places), " over ",
              report.zone_places, " places, ", d.boxes.size(), " boxes in the scene");
      std::printf(
          "wind city: the tile from (%lld, %lld) m is built, %.1f s, %u sweeps at most, "
          "%u sectors at the sweep ceiling, %llu cells relaxed, %llu bytes kept\n",
          static_cast<long long>(at[0] / 1000), static_cast<long long>(at[1] / 1000),
          report.seconds, report.sweeps_max, report.capped,
          static_cast<unsigned long long>(report.cell_sweeps),
          static_cast<unsigned long long>(tile.bytes()));
      std::fflush(stdout);
      CHECK(report.cells_solved > 0u);
      CHECK(tile.cells.size() == 2u * d.nx * d.nz * 16u);
    }
  }
}

namespace {

// A builder the case holds until it lets go (W271): its build cannot finish before `release`, so
// the cases below assert what the frame does while the worker is parked, never which thread got
// somewhere first. It counts the builds it started.
struct Parked {
  std::mutex mutex;
  std::condition_variable cv;
  bool released = false;
  std::atomic<u32> started{0};
  std::atomic<bool> saw_stop{false};  // the desc's stop flag was set when the build was let go
};
Parked& parked() {
  static Parked p;
  return p;
}
bool parked_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                  gfx::WindFieldBuildReport* report, std::string*) {
  Parked& p = parked();
  p.started.fetch_add(1u);
  std::unique_lock<std::mutex> lock(p.mutex);
  p.cv.wait(lock, [&] { return p.released; });
  p.saw_stop.store(d.stop != nullptr && d.stop(d.stop_context));
  out = gfx::WindFieldTile{};
  out.corner_x_mm = d.corner_x_mm, out.corner_z_mm = d.corner_z_mm;
  out.nx = d.nx, out.nz = d.nz, out.cell_m = static_cast<f32>(d.cell_m);
  out.layers_m.push_back(2.0f);
  out.cells.resize(d.nx * d.nz * gfx::k_wind_place_sectors, gfx::WindCell{});
  out.blend_m.resize(d.nx * d.nz, u8{0});
  if (report != nullptr) *report = gfx::WindFieldBuildReport{};
  return true;
}
void park(bool released) {
  Parked& p = parked();
  {
    const std::lock_guard<std::mutex> lock(p.mutex);
    p.released = released;
  }
  p.cv.notify_all();
}
const bool k_parked_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"parked", &parked_build, nullptr});

}  // namespace

// **The first frame's wait has a stop** (W271; wind_field.md, "What a load waits for"): with the
// build parked the first frame waits its bound, gives up with one warning naming the tiles built,
// and the free wind holds; no later frame waits again. Let go, the field is taken up in the first
// frame after the worker is done, counted as a late arrival, and the trees ease in from that frame.
// A stop asked while a tile builds ends the worker before its next tile.
TEST_CASE("wind places: the first frame's wait gives up at its bound, and a late field is taken") {
  REQUIRE(k_parked_registered);
  SceneData data;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{4.0f, 3.0f, 4.0f};
  box.center = Vec3{0.0f, 3.0f, 0.0f};
  data.colliders.push_back(box);
  data.instances.push_back(gfx::InstanceDesc{});
  data.instance_colliders.push_back(u16{1});
  WindFieldOptIn opt_in;
  opt_in.builder = "parked";
  std::string error;
  park(false);
  {
    WindPlaces places;
    REQUIRE(places.start(data, opt_in, &error));
    REQUIRE(places.tiles() == 1u);
    CHECK_FALSE(places.frame(0.0, 0.05));  // parked: the wait cannot end with the field
    CHECK(places.waits() == 1u);
    CHECK(places.gave_up() == 1u);
    CHECK(places.warnings() == 1u);
    CHECK(places.tiles_built() == 0u);
    CHECK_FALSE(places.frame(1.0, 600.0));  // a later frame does not wait again
    CHECK(places.waits() == 1u);
    park(true);
    f64 now = 2.0;
    while (!places.frame(now, 600.0) && !places.failed()) {
      now += 0.001;
      std::this_thread::yield();
    }
    REQUIRE(places.ready());
    CHECK(places.late_arrivals() == 1u);
    CHECK(places.waits() == 1u);
    CHECK(places.tiles_built() == 1u);
    CHECK(places.arrived_s() == now);
    CHECK(places.weight(now) == 0.0f);
    CHECK(places.warnings() == 1u);
  }
  // A stop asked while the first of four tiles is parked inside its build: the build under way
  // sees the flag its desc carries (the real builder's solve gives up at its next sweep on it,
  // wind_field's `a tile whose stop is set gives up at its first sweep`), and the worker ends
  // before the second tile. The case waits for the worker to reach the park, so which thread got
  // where first decides nothing.
  park(false);
  parked().saw_stop.store(false);
  const u32 before = parked().started.load();
  opt_in.area_m = {0.0, 0.0, 512.0, 512.0};
  {
    WindPlaces places;
    REQUIRE(places.start(data, opt_in, &error));
    REQUIRE(places.tiles() == 4u);
    while (parked().started.load() == before)
      std::this_thread::yield();
    places.stop();
    park(true);
    // Once stopped a frame takes nothing up; it says the field stopped when the runner has ended.
    while (!places.failed()) {
      CHECK_FALSE(places.frame(0.0, 0.0));
      std::this_thread::yield();
    }
    CHECK(places.failed());
    CHECK(parked().saw_stop.load());
    CHECK(places.tiles_built() == 1u);
    CHECK(places.error().find("stopped after 1 of 4") != std::string::npos);
  }
  CHECK(parked().started.load() - before == 1u);
}

// **A plan of several tiles never waits on the frame's thread** (W271; wind_field.md, "What a load
// waits for"): a city's tile is minutes to hours, so with the builder parked the first frame of a
// four-tile plan returns at once, no wait counted and the free wind in force, whatever bound it is
// handed; let go, the field is taken up whole and eased in, and the worker said each tile it
// finished in one info line. **And a wait turned on in a session** (`renderer.wind.field_wait`
// off at load, on after the first frame: a `wait_s` of 0, then one over 0) makes no frame wait, on
// a plan of one tile. Every count is read while the builder is parked or after the frame took the
// field, so which thread got where first decides nothing.
TEST_CASE("wind places: a field of several tiles never waits, nor a wait turned on later") {
  REQUIRE(k_parked_registered);
  SceneData data;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{4.0f, 3.0f, 4.0f};
  box.center = Vec3{0.0f, 3.0f, 0.0f};
  data.colliders.push_back(box);
  data.instances.push_back(gfx::InstanceDesc{});
  data.instance_colliders.push_back(u16{1});
  WindFieldOptIn opt_in;
  opt_in.builder = "parked";
  opt_in.area_m = {0.0, 0.0, 512.0, 512.0};
  std::string error;
  park(false);
  {
    struct CaptureLog {
      log::RingSink sink{256};
      CaptureLog() { log::add_sink(&sink); }
      ~CaptureLog() { log::remove_sink(&sink); }
    } capture;
    WindPlaces places;
    REQUIRE(places.start(data, opt_in, &error));
    REQUIRE(places.tiles() == 4u);
    CHECK_FALSE(places.frame(0.0, 0.05));  // parked, and a plan of four does not wait
    CHECK(places.waits() == 0u);
    CHECK(places.gave_up() == 0u);
    CHECK(places.warnings() == 0u);
    CHECK_FALSE(places.ready());
    CHECK(places.view().empty());
    CHECK(places.weight(0.0) == 0.0f);
    CHECK_FALSE(places.frame(1.0, 0.05));
    CHECK(places.waits() == 0u);
    park(true);
    // Let go, the one runner builds the four in the plan's order (no eye); the frame after it has
    // counted all four takes them up together (W277: a tile is seen when it is done, so a frame
    // between two finished tiles would take up the first alone).
    while (places.tiles_built() < 4u)
      std::this_thread::yield();
    const f64 now = 2.0;
    CHECK(places.frame(now, 0.05));
    REQUIRE(places.ready());
    CHECK(places.waits() == 0u);
    CHECK(places.late_arrivals() == 1u);
    CHECK(places.tiles_built() == 4u);
    CHECK(places.view().tiles.size() == 4u);
    CHECK(places.weight(now) == 0.0f);
    CHECK(places.warnings() == 0u);
    // The runner's lines are in the sink before it counts a tile built.
    u32 lines = 0;
    capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
      if (entry.message != "a wind field tile is built") return;
      ++lines;
      CHECK(entry.level == log::Level::Info);
      REQUIRE(entry.fields.size() == 6u);
      CHECK(entry.fields[0].value.u == lines - 1u);  // the tile's index, in the plan's order
      CHECK(entry.fields[1].value.u == lines);       // tiles built
      CHECK(entry.fields[2].value.u == 4u);          // tiles in the plan
    });
    CHECK(lines == 4u);
  }
  park(false);
  opt_in.area_m.clear();
  {
    WindPlaces places;
    REQUIRE(places.start(data, opt_in, &error));
    REQUIRE(places.tiles() == 1u);
    CHECK_FALSE(places.frame(0.0, 0.0));   // the switch off at load
    CHECK_FALSE(places.frame(1.0, 0.05));  // turned on: the next frame does not wait
    CHECK(places.waits() == 0u);
    CHECK(places.gave_up() == 0u);
    CHECK(places.warnings() == 0u);
    park(true);
    f64 now = 2.0;
    while (!places.frame(now, 0.05) && !places.failed()) {
      now += 0.001;
      std::this_thread::yield();
    }
    REQUIRE(places.ready());
    CHECK(places.waits() == 0u);
    CHECK(places.late_arrivals() == 1u);
  }
}

// **A box on a box** (W271; wind_field.md, "A box on a box"): a 40 m tower whose base stands on its
// podium's roof at 12 m, and a 6 m plant room on the tower's roof, each stand from the podium's
// ground (the tower's top above it, 52 m; the plant room's 58 m), as URock's stacked blocks' wakes
// stand from the ground. A box beside the podium and one hung over nothing keep their own bases.
TEST_CASE("wind places: a stacked box stands from the ground under its stack") {
  gfx::WindFieldBox boxes[5] = {
      {0.0, 0.0, 30.0, 20.0, 1.0, 0.0, 100.0, 112.0},   // the podium, on ground at 100 m
      {5.0, 2.0, 8.0, 8.0, 1.0, 0.0, 112.0, 152.0},     // the tower on its roof
      {6.0, 3.0, 3.0, 3.0, 1.0, 0.0, 152.2, 158.2},     // the plant room, 0.2 m over the tower
      {60.0, 0.0, 8.0, 8.0, 1.0, 0.0, 101.0, 110.0},    // beside the podium, on its own ground
      {200.0, 0.0, 5.0, 5.0, 1.0, 0.0, 130.0, 140.0}};  // hung over nothing
  stand_stacked_boxes(std::span<gfx::WindFieldBox>(boxes, 5));
  CHECK(boxes[0].base_y == 100.0);
  CHECK(boxes[1].base_y == 100.0);
  CHECK(boxes[2].base_y == 100.0);
  CHECK(boxes[3].base_y == 101.0);
  CHECK(boxes[4].base_y == 130.0);
  CHECK(boxes[1].top_y == 152.0);
  // Through a scene file: a body of two boxes, the second on the first's roof.
  SceneDesc desc;
  PropCollider podium;
  podium.shape = PropShape::box;
  podium.half_extents = Vec3{20.0f, 5.0f, 20.0f};
  podium.center = Vec3{0.0f, 5.0f, 0.0f};
  podium.parts = 2;
  PropCollider tower = podium;
  tower.half_extents = Vec3{6.0f, 20.0f, 6.0f};
  tower.center = Vec3{0.0f, 30.0f, 0.0f};
  desc.colliders.push_back(podium);
  desc.colliders.push_back(tower);
  SceneInstance a;
  a.transform = Transform3::identity();
  a.collider = 1;
  desc.instances.push_back(a);
  Vector<gfx::WindFieldBox> read;
  scene_wind_boxes(desc, read);
  REQUIRE(read.size() == 2u);
  CHECK(read[1].base_y == 0.0);
  CHECK(read[1].top_y == doctest::Approx(50.0));
}

// ---- W277: several runners, nearest the eye first, a bound near the eye -------------------------

namespace {

// A scene of `count` boxes 16 by 16 by 8 m at the given places (world metres), each an instance.
SceneData boxes_scene(std::span<const Vec2> at) {
  SceneData data;
  PropCollider box;
  box.shape = PropShape::box;
  box.half_extents = Vec3{8.0f, 4.0f, 8.0f};
  box.center = Vec3{0.0f, 4.0f, 0.0f};
  data.colliders.push_back(box);
  for (const Vec2 p : at) {
    gfx::InstanceDesc d;
    d.rows[0].w = p.x;
    d.rows[2].w = p.y;
    data.instances.push_back(d);
    data.instance_colliders.push_back(u16{1});
  }
  return data;
}

// **A small real build**: the "field" builder over the 8 by 8 cells at a tile's corner, so a case
// solves real sectors in seconds (a tile's 64 by 64 cells are minutes in msvc-debug). A function of
// the desc alone, as the real builder is.
bool small_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                 gfx::WindFieldBuildReport* report, std::string* error) {
  const gfx::WindFieldBuilder* real = gfx::find_wind_field_builder("field");
  if (real == nullptr) return false;
  gfx::WindFieldBuildDesc small = d;
  small.nx = small.nz = 8;
  return real->build(small, out, report, error);
}
const bool k_small_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"small", &small_build, nullptr});

// **A gate in the solve** (the stop case): the small build with the desc's stop asked through a
// gate that parks the solve at its third ask (before its third sweep) until the case opens it, then
// passes the ask on. Counts every ask and the solves parked.
struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool open = false;
  u32 parked = 0;
  std::atomic<u32> asks{0};
};
Gate& gate() {
  static Gate g;
  return g;
}
struct GateCall {
  bool (*stop)(const void*) = nullptr;
  const void* context = nullptr;
  u32 asks = 0;
};
bool gate_ask(const void* context) {
  GateCall& call = *static_cast<GateCall*>(const_cast<void*>(context));
  Gate& g = gate();
  g.asks.fetch_add(1u);
  if (++call.asks == 3) {
    std::unique_lock<std::mutex> lock(g.mutex);
    ++g.parked;
    g.cv.notify_all();
    g.cv.wait(lock, [&] { return g.open; });
  }
  return call.stop != nullptr && call.stop(call.context);
}
bool gated_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                 gfx::WindFieldBuildReport* report, std::string* error) {
  GateCall call{d.stop, d.stop_context, 0};
  gfx::WindFieldBuildDesc gated = d;
  gated.stop = &gate_ask;
  gated.stop_context = &call;
  return small_build(gated, out, report, error);
}
const bool k_gated_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"gated", &gated_build, nullptr});

// **A queue of builds** (the order and the bound cases): each build parks until the case grants
// it a permit, so the case reads which tiles were started while every runner is parked in a build
// or waiting for work, never while one is choosing. Its tile is a stand-in of the desc's corner.
struct Queued {
  std::mutex mutex;
  std::condition_variable cv;
  u32 permits = 0;
  u32 parked = 0;
  bool varied = false;  // W231's cases: the tiles' cells a pattern (`vary_cells`), not open air
};
Queued& queued() {
  static Queued q;
  return q;
}
// **Every cell and sector reads differently** (the slices' cases): a pattern of the cell's index
// and the tile's corner, so a turn, another tile or another tree reads another place, and many read
// over 1.
void vary_cells(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out) {
  const u32 seed = static_cast<u32>(d.corner_x_mm / 1000 * 3 + d.corner_z_mm / 1000 * 5);
  for (u32 c = 0; c < out.cells.size(); ++c) {
    const u32 at = c + seed;
    out.cells[c].along = static_cast<i8>(8 + static_cast<i32>(at * 7u % 57u));
    out.cells[c].across = static_cast<i8>(static_cast<i32>(at * 5u % 33u) - 16);
    out.cells[c].turbulence = static_cast<u8>(32u + at * 11u % 127u);
  }
}
bool queued_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                  gfx::WindFieldBuildReport* report, std::string*) {
  Queued& q = queued();
  bool varied = false;
  {
    std::unique_lock<std::mutex> lock(q.mutex);
    ++q.parked;
    q.cv.notify_all();
    q.cv.wait(lock, [&] { return q.permits > 0; });
    --q.permits;
    --q.parked;
    varied = q.varied;
  }
  out = gfx::WindFieldTile{};
  out.corner_x_mm = d.corner_x_mm, out.corner_z_mm = d.corner_z_mm;
  out.nx = d.nx, out.nz = d.nz, out.cell_m = static_cast<f32>(d.cell_m);
  out.layers_m.push_back(2.0f);
  out.cells.resize(d.nx * d.nz * gfx::k_wind_place_sectors, gfx::WindCell{});
  out.blend_m.resize(d.nx * d.nz, u8{0});
  if (varied) vary_cells(d, out);
  if (report != nullptr) *report = gfx::WindFieldBuildReport{};
  return true;
}
const bool k_queued_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"queued", &queued_build, nullptr});
void queue_permit(u32 n) {
  Queued& q = queued();
  {
    const std::lock_guard<std::mutex> lock(q.mutex);
    q.permits += n;
  }
  q.cv.notify_all();
}
// Waits until `started` builds have begun and `parked` of them are parked for a permit.
void queue_settle(const WindPlaces& places, u32 started, u32 parked) {
  while (places.tiles_started() < started)
    std::this_thread::yield();
  Queued& q = queued();
  std::unique_lock<std::mutex> lock(q.mutex);
  q.cv.wait(lock, [&] { return q.parked == parked; });
}
void queue_reset(bool varied = false) {
  Queued& q = queued();
  const std::lock_guard<std::mutex> lock(q.mutex);
  q.permits = 0;
  q.varied = varied;
}

// **Finished out of the plan's order** (the same-bytes case): the small real build, then held
// until the case names its tile (by its corner) as the next to hand over, so with every tile under
// way at once the case decides the order the runners finish in, whatever the scheduler does.
struct Ordered {
  std::mutex mutex;
  std::condition_variable cv;
  i64 next_x = -1, next_z = -1;
  u32 held = 0;
};
Ordered& ordered() {
  static Ordered o;
  return o;
}
bool ordered_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                   gfx::WindFieldBuildReport* report, std::string* error) {
  const bool ok = small_build(d, out, report, error);
  Ordered& o = ordered();
  std::unique_lock<std::mutex> lock(o.mutex);
  ++o.held;
  o.cv.notify_all();
  o.cv.wait(lock, [&] { return o.next_x == d.corner_x_mm && o.next_z == d.corner_z_mm; });
  --o.held;
  return ok;
}
const bool k_ordered_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"ordered", &ordered_build, nullptr});

// A tile's bytes: its corner, cells and blending heights.
bool same_tile(const gfx::WindFieldTile& a, const gfx::WindFieldTile& b) {
  if (a.corner_x_mm != b.corner_x_mm || a.corner_z_mm != b.corner_z_mm || a.nx != b.nx ||
      a.nz != b.nz || a.cells.size() != b.cells.size() || a.blend_m.size() != b.blend_m.size())
    return false;
  for (u32 c = 0; c < a.cells.size(); ++c)
    if (a.cells[c].along != b.cells[c].along || a.cells[c].across != b.cells[c].across ||
        a.cells[c].up != b.cells[c].up || a.cells[c].turbulence != b.cells[c].turbulence)
      return false;
  for (u32 c = 0; c < a.blend_m.size(); ++c)
    if (a.blend_m[c] != b.blend_m[c]) return false;
  return true;
}

// The four tiles of 512 m (8 m cells) round the origin's quarter, a box in each tile's corner
// window and one on the seam between the first two.
const Vec2 k_four_boxes[5] = {
    {24.0f, 24.0f}, {536.0f, 24.0f}, {24.0f, 536.0f}, {536.0f, 536.0f}, {508.0f, 40.0f}};
WindFieldOptIn four_tiles(const char* builder) {
  WindFieldOptIn opt_in;
  opt_in.builder = builder;
  opt_in.cell_m = 8.0;
  opt_in.area_m = {0.0, 0.0, 1024.0, 1024.0};
  return opt_in;
}

}  // namespace

// **The same bytes at 1, 2 and 8 runners** (W277; wind_field.md, "Several workers, nearest the eye
// first"): a tile is a function of its desc alone and is built into its own slot, so the four tiles
// of a small real build are the same bytes whichever runner built which and in what order. And a
// tile given back past the bound and built again when the eye returns is the same bytes as before.
// The order is forced once (the ordered builder: eight runners finishing in the reverse of the
// plan's order), since the free runs finish out of order only when the scheduler happens to.
// Counts only: the case waits for `tiles_built`, never a time.
TEST_CASE("wind places: a field's tiles are the same bytes at 1, 2 and 8 runners") {
  if (gfx::find_wind_field_builder("field") == nullptr) return;
  REQUIRE(k_small_registered);
  const SceneData data = boxes_scene(std::span<const Vec2>(k_four_boxes, 5));
  const WindFieldOptIn opt_in = four_tiles("small");
  Vector<gfx::WindFieldTile> first;  // by plan index, from one runner
  for (const u32 workers : {1u, 2u, 8u}) {
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = workers;
    REQUIRE(places.start(data, opt_in, &error, config));
    REQUIRE(places.tiles() == 4u);
    while (places.tiles_built() < 4u && !places.failed())
      std::this_thread::yield();
    REQUIRE(places.frame(0.0, 0.0));
    REQUIRE(places.resident() == 4u);
    if (workers == 1u) {
      first.resize(4);
      for (u32 v = 0; v < 4; ++v)
        first[places.visible_tile(v)] = places.view().tiles[v];
      const u64 solved = places.report().cells_solved;
      MESSAGE("four small tiles: ", solved, " cells solved, ", places.report().sweeps_max,
              " sweeps at most");
      CHECK(solved > 0u);
      continue;
    }
    for (u32 v = 0; v < 4; ++v) {
      INFO("runners ", workers, ", tile ", places.visible_tile(v));
      CHECK(same_tile(places.view().tiles[v], first[places.visible_tile(v)]));
    }
  }
  // Eight runners finishing in the reverse of the corners' order, one tile a frame, whatever the
  // scheduler would have done: what the loop above sees only when the runners happen to finish out
  // of order. What holds each runner: the ordered builder, until the case names its corner.
  {
    REQUIRE(k_ordered_registered);
    Ordered& o = ordered();
    {
      const std::lock_guard<std::mutex> lock(o.mutex);
      o.next_x = o.next_z = -1;
      o.held = 0;
    }
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 8;
    REQUIRE(places.start(data, four_tiles("ordered"), &error, config));
    {
      std::unique_lock<std::mutex> lock(o.mutex);
      o.cv.wait(lock, [&] { return o.held == 4u; });
    }
    const i64 corners[4][2] = {{512000, 512000}, {0, 512000}, {512000, 0}, {0, 0}};
    for (u32 i = 0; i < 4; ++i) {
      {
        const std::lock_guard<std::mutex> lock(o.mutex);
        o.next_x = corners[i][0];
        o.next_z = corners[i][1];
      }
      o.cv.notify_all();
      while (places.tiles_built() < i + 1u)
        std::this_thread::yield();
      CHECK(places.frame(static_cast<f64>(i), 0.0));
      CHECK(places.resident() == i + 1u);
    }
    // The last corner first: the plan's last tile arrived first and its first tile last.
    CHECK(places.visible_tile(0) == 3u);
    CHECK(places.visible_tile(3) == 0u);
    for (u32 v = 0; v < 4; ++v) {
      INFO("finished out of order, tile ", places.visible_tile(v));
      CHECK(same_tile(places.view().tiles[v], first[places.visible_tile(v)]));
    }
  }
  // Given back and built again: one tile kept, two runners; the eye at tile 0, then tile 3, then
  // tile 0 again.
  WindPlaces places;
  std::string error;
  WindPlacesConfig config;
  config.workers = 2;
  config.keep = 1;
  config.await_eye = true;
  REQUIRE(places.start(data, opt_in, &error, config));
  const WorldPos at0{256.0, 0.0, 256.0}, at3{768.0, 0.0, 768.0};
  CHECK_FALSE(places.frame(0.0, 0.0, &at0));
  while (places.tiles_built() < 1u && !places.failed())
    std::this_thread::yield();
  REQUIRE(places.frame(1.0, 0.0, &at0));
  CHECK(places.resident() == 1u);
  CHECK(places.visible_tile(0) == 0u);
  CHECK(places.frame(2.0, 0.0, &at3));
  while (places.tiles_built() < 2u && !places.failed())
    std::this_thread::yield();
  REQUIRE(places.frame(3.0, 0.0, &at3));
  // REQUIRE: with tile 0 not given back it is never idle, and the wait for its rebuild below would
  // never end (the case would fail by its part's timeout, not here).
  REQUIRE(places.resident() == 1u);
  CHECK(places.visible_tile(0) == 3u);
  REQUIRE(places.evictions() == 1u);
  // Tile 3's arrival and tile 0's giving back came in one frame (at 3 s, or at 2 s should the solve
  // have ended inside the frame that moved the eye): the trees ease from the weight that stood
  // before that frame, 1 or 0.5 after tile 0's arrival at 1 s, never from the 0 the arrival just
  // reset it to.
  CHECK(places.weight_before > 0.0f);
  CHECK(places.frame(4.0, 0.0, &at0));
  while (places.tiles_built() < 3u && !places.failed())
    std::this_thread::yield();
  REQUIRE(places.frame(5.0, 0.0, &at0));
  CHECK(places.resident() == 1u);
  REQUIRE(places.visible_tile(0) == 0u);
  CHECK(places.evictions() == 2u);
  CHECK(places.weight_before > 0.0f);
  CHECK(places.tiles_started() == 3u);
  CHECK(same_tile(places.view().tiles[0], first[0]));
}

// **Nearest the eye first** (W277): with two runners each parked in a build until the case grants
// a permit, the first two tiles of a row of six started are the two nearest the eye; the eye moved
// to the row's other end, the next tile a freed runner starts is the nearest to it, and the next
// after that the second nearest. With no eye yet (`await_eye`) no tile starts. What parks the
// runners: the queued builder holds each build until a permit; the case reads the order only once
// every runner is parked there.
TEST_CASE("wind places: the tiles nearest the eye are built first, and again when it moves") {
  REQUIRE(k_queued_registered);
  queue_reset();
  const Vec2 one[1] = {{40.0f, 40.0f}};
  const SceneData data = boxes_scene(std::span<const Vec2>(one, 1));
  WindFieldOptIn opt_in;
  opt_in.builder = "queued";
  opt_in.area_m = {0.0, 0.0, 1536.0, 256.0};  // six tiles of 256 m in a row along x
  {
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 2;
    config.await_eye = true;
    REQUIRE(places.start(data, opt_in, &error, config));
    REQUIRE(places.tiles() == 6u);
    CHECK_FALSE(places.frame(0.0, 0.0));
    CHECK(places.tiles_started() == 0u);  // no eye: the runners wait for one
    const WorldPos east{1400.0, 0.0, 128.0}, west{100.0, 0.0, 128.0};
    CHECK_FALSE(places.frame(1.0, 0.0, &east));
    queue_settle(places, 2u, 2u);
    const u32 a = places.started_tile(0), b = places.started_tile(1);
    CHECK(std::min(a, b) == 4u);
    CHECK(std::max(a, b) == 5u);
    CHECK_FALSE(places.frame(2.0, 0.0, &west));
    queue_permit(1);
    queue_settle(places, 3u, 2u);
    CHECK(places.started_tile(2) == 0u);
    queue_permit(1);
    queue_settle(places, 4u, 2u);
    CHECK(places.started_tile(3) == 1u);
    places.stop();
    queue_permit(64);
  }
  queue_reset();
}

// **The bound near the eye** (W277): one runner and two tiles kept on a row of six. The eye at
// the west end builds the two nearest and starts nothing more; at the east end it builds the two
// there, and their arrival gives the west two back (the view holds two); back at the west end the
// first west tile is started again. The queued builder parks each build until a permit.
TEST_CASE("wind places: a field keeps its bound near the eye and gives the far tiles back") {
  REQUIRE(k_queued_registered);
  queue_reset();
  const Vec2 one[1] = {{40.0f, 40.0f}};
  const SceneData data = boxes_scene(std::span<const Vec2>(one, 1));
  WindFieldOptIn opt_in;
  opt_in.builder = "queued";
  opt_in.area_m = {0.0, 0.0, 1536.0, 256.0};
  {
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 1;
    config.keep = 2;
    config.await_eye = true;
    REQUIRE(places.start(data, opt_in, &error, config));
    const WorldPos west{128.0, 0.0, 128.0}, east{1408.0, 0.0, 128.0};
    CHECK_FALSE(places.frame(0.0, 0.0, &west));
    queue_permit(2);
    while (places.tiles_built() < 2u)
      std::this_thread::yield();
    CHECK(places.frame(1.0, 0.0, &west));
    CHECK(places.resident() == 2u);
    CHECK(places.tiles_started() == 2u);  // the third is past the bound: never started
    CHECK(places.frame(2.0, 0.0, &east));
    queue_permit(2);
    while (places.tiles_built() < 4u)
      std::this_thread::yield();
    CHECK(places.frame(3.0, 0.0, &east));
    // REQUIRE: with the west two not given back no west tile is idle, and the wait for the fifth
    // start below would never end (the case would fail by its part's timeout, not here).
    REQUIRE(places.resident() == 2u);
    REQUIRE(places.evictions() == 2u);
    CHECK(places.started_tile(2) == 5u);
    CHECK(places.started_tile(3) == 4u);
    for (u32 v = 0; v < places.resident(); ++v)
      CHECK(places.visible_tile(v) >= 4u);
    CHECK(places.frame(4.0, 0.0, &west));
    queue_settle(places, 5u, 1u);
    CHECK(places.started_tile(4) == 0u);
    places.stop();
    queue_permit(64);
  }
  queue_reset();
}

// **A stop with several runners mid-solve** (W277): three runners each park in a real solve at its
// third ask whether to stop (before its third sweep; the gate builder). The stop asked, the gate
// opened, each solve's parked ask is answered yes and the solve ends there: nine asks in all (two
// sweeps and the answer each), three answers, no fourth tile started, and the field said stopped.
// Counts, never a time: what parks each runner is the gate, which the case opens only after the
// stop.
TEST_CASE("wind places: a stop with several runners mid-solve ends each at its next sweep") {
  if (gfx::find_wind_field_builder("field") == nullptr) return;
  REQUIRE(k_gated_registered);
  Gate& g = gate();
  {
    const std::lock_guard<std::mutex> lock(g.mutex);
    g.open = false;
    g.parked = 0;
  }
  g.asks.store(0u);
  const SceneData data = boxes_scene(std::span<const Vec2>(k_four_boxes, 5));
  WindFieldOptIn opt_in = four_tiles("gated");
  {
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 3;
    REQUIRE(places.start(data, opt_in, &error, config));
    {
      std::unique_lock<std::mutex> lock(g.mutex);
      g.cv.wait(lock, [&] { return g.parked == 3u; });
    }
    CHECK(places.tiles_started() == 3u);
    places.stop();
    {
      const std::lock_guard<std::mutex> lock(g.mutex);
      g.open = true;
    }
    g.cv.notify_all();
    while (!places.failed()) {
      CHECK_FALSE(places.frame(0.0, 0.0));
      std::this_thread::yield();
    }
    CHECK(places.stop_answers() == 3u);
    CHECK(places.stop_asks() == 9u);
    CHECK(g.asks.load() == 9u);
    CHECK(places.tiles_started() == 3u);
    CHECK(places.tiles_built() == 0u);
    CHECK(places.error().find("stopped after 0 of 4") != std::string::npos);
  }
}

namespace {

// **A builder whose grid is the city's** (the budget case): it sizes every tile's largest sector
// grid at the city fixture's 8.86 million cells without building one, and builds a stand-in tile
// at once, so a field of four tiles starts its runners by the city's figure and ends in no time.
// Every grid it sizes is counted, so a case can hold that a start sized none.
constexpr u64 k_city_sector_cells = 8'860'000;
std::atomic<u32> g_sized_calls{0};
u64 sized_cells(const gfx::WindFieldBuildDesc&) {
  g_sized_calls.fetch_add(1, std::memory_order_relaxed);
  return k_city_sector_cells;
}
bool sized_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                 gfx::WindFieldBuildReport* report, std::string*) {
  out = gfx::WindFieldTile{};
  out.corner_x_mm = d.corner_x_mm, out.corner_z_mm = d.corner_z_mm;
  out.nx = d.nx, out.nz = d.nz, out.cell_m = static_cast<f32>(d.cell_m);
  out.layers_m.push_back(2.0f);
  out.cells.resize(d.nx * d.nz * gfx::k_wind_place_sectors, gfx::WindCell{});
  out.blend_m.resize(d.nx * d.nz, u8{0});
  if (report != nullptr) *report = gfx::WindFieldBuildReport{};
  return true;
}
const bool k_sized_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"sized", &sized_build, &sized_cells});

// The same, counting the tiles asked for by each solve (W298).
std::atomic<u32> g_by_multigrid{0};
std::atomic<u32> g_by_line{0};
bool solver_build(const gfx::WindFieldBuildDesc& d, gfx::WindFieldTile& out,
                  gfx::WindFieldBuildReport* report, std::string* error) {
  (d.multigrid ? g_by_multigrid : g_by_line).fetch_add(1, std::memory_order_relaxed);
  return sized_build(d, out, report, error);
}
const bool k_solver_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"solver", &solver_build, &sized_cells});

#if ENGINE_WIND_PLACES_TESTS_SKY
// **A builder that sizes as the real one does and counts it** (the load case): its grids are the
// "field" builder's, every one counted, and its tiles the stand-in's.
std::atomic<u32> g_counted_calls{0};
u64 counted_cells(const gfx::WindFieldBuildDesc& d) {
  g_counted_calls.fetch_add(1, std::memory_order_relaxed);
  const gfx::WindFieldBuilder* real = gfx::find_wind_field_builder("field");
  return real != nullptr && real->sector_cells != nullptr ? real->sector_cells(d) : 0u;
}
const bool k_counted_registered =
    gfx::add_wind_field_builder(gfx::WindFieldBuilder{"counted", &sized_build, &counted_cells});
#endif

}  // namespace

// **No builder of this executable was refused** (roadmap T406). gfx's registry has a fixed room and
// answers a registration past it with false. Which one is refused is the link's order, which C++
// does not fix between files: as linked, the stand-ins above registered before the capability's own
// builder, so with one stand-in too many it was "field" that was left out, and the cases here that
// ask for "field" passed having checked nothing or only a part: the 1, 2 and 8 runners' bytes, a
// stop in the middle of a solve, the first frame's wait, the load's sizing. Each answer is required
// here, and "field" itself wherever its capability is linked, so a full registry is a failed case
// and not a quiet one.
TEST_CASE("wind places: no wind field builder of this executable was refused") {
  CHECK(k_parked_registered);
  CHECK(k_small_registered);
  CHECK(k_gated_registered);
  CHECK(k_queued_registered);
  CHECK(k_ordered_registered);
  CHECK(k_sized_registered);
  CHECK(k_solver_registered);
#if ENGINE_WIND_PLACES_TESTS_SKY
  CHECK(k_counted_registered);
#endif
#if ENGINE_WIND_PLACES_TESTS_FIELD
  const gfx::WindFieldBuilder* field = gfx::find_wind_field_builder("field");
  REQUIRE(field != nullptr);
  CHECK(field->build != nullptr);
  CHECK(field->sector_cells != nullptr);
#endif
}

// **The runners are as many as the memory budget holds** (W297; wind_field.md, "What the runners
// may hold"): a runner holds one sector's grid at a time, 52 bytes a cell, so the runners started
// are as many of those asked as the budget holds at the plan's largest grid, at least one, and a
// cut is said once. Counted, by the budget and a grid's size: the table, then two fields started
// (64 asked, cut to 4; 3 asked, not cut), whose pool's workers are counted when `start` returns
// (the job system makes them in its constructor), not when they run; then a start handed the
// load's sizing, which sizes nothing, and a builder that cannot size, taken at the ceiling. No
// device, no time.
TEST_CASE("wind places: the runners are as many as the memory budget holds, a cut said once") {
  const u64 mib = u64{1} << 20;
  const u64 budget = u64{k_wind_runners_budget_mib} * mib;
  const u64 ceiling = gfx::k_wind_field_max_sector_cells;
  CHECK(wind_field_runners(64, budget, k_city_sector_cells) == 4u);  // 439 MiB a runner
  CHECK(wind_field_runners(4, budget, k_city_sector_cells) == 4u);
  CHECK(wind_field_runners(3, budget, k_city_sector_cells) == 3u);
  CHECK(wind_field_runners(64, budget, ceiling) == 2u);  // 793 MiB a runner
  CHECK(wind_field_runners(64, 16384u * mib, ceiling) == 20u);
  CHECK(wind_field_runners(64, 256u * mib, ceiling) == 1u);  // never fewer than one
  CHECK(wind_field_runners(0, budget, k_city_sector_cells) == 1u);
  CHECK(wind_field_runners(200, ~u64{0}, ceiling) == k_wind_runners_max);
  CHECK(wind_field_runners(64, budget, 0u) == 64u);  // nothing solved holds nothing
  REQUIRE(k_sized_registered);
  const SceneData data = boxes_scene(std::span<const Vec2>(k_four_boxes, 5));
  struct CaptureLog {
    log::RingSink sink{256};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  for (const u32 asked : {64u, 3u}) {
    INFO("asked ", asked);
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = asked;
    config.memory_bytes = budget;
    REQUIRE(places.start(data, four_tiles("sized"), &error, config));
    CHECK(places.largest_sector_cells() == k_city_sector_cells);
    CHECK(places.runner_peak_bytes() == k_city_sector_cells * k_wind_runner_bytes_per_cell);
    CHECK(places.runners() == (asked == 64u ? 4u : 3u));
    while (places.tiles_built() < 4u && !places.failed())
      std::this_thread::yield();
    CHECK(places.frame(0.0, 0.0));
    CHECK(places.resident() == 4u);
  }
  u32 cuts = 0;
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.message != "the wind field starts fewer runners than asked, by its memory") return;
    ++cuts;
    CHECK(entry.level == log::Level::Warn);
    REQUIRE(entry.fields.size() == 5u);
    CHECK(entry.fields[0].value.u == 64u);  // asked
    CHECK(entry.fields[1].value.u == 4u);   // started
  });
  CHECK(cuts == 1u);
  // **The load's sizing is carried in**: a start handed the plan as the load sized it (its boxes'
  // hash, as many boxes and tiles) sizes no tile and takes the load's figure; one sized with one
  // box moved a metre, every count the same, sizes its four tiles itself. Counted by the sizer.
  Vector<gfx::WindFieldBox> boxes;
  scene_wind_boxes(data, boxes);
  const u64 planned =
      wind_boxes_hash(std::span<const gfx::WindFieldBox>(boxes.data(), boxes.size()));
  boxes[0].x += 1.0;
  const u64 moved = wind_boxes_hash(std::span<const gfx::WindFieldBox>(boxes.data(), boxes.size()));
  CHECK(moved != planned);
  for (const bool same : {true, false}) {
    INFO("the load's plan is the start's: ", same);
    WindFieldSized sized;
    sized.largest_sector_cells = k_city_sector_cells;
    sized.boxes = static_cast<u32>(boxes.size());
    sized.tiles = 4u;
    sized.boxes_hash = same ? planned : moved;
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 64;
    config.memory_bytes = budget;
    config.sized = &sized;
    const u32 before = g_sized_calls.load(std::memory_order_relaxed);
    REQUIRE(places.start(data, four_tiles("sized"), &error, config));
    CHECK(g_sized_calls.load(std::memory_order_relaxed) - before == (same ? 0u : 4u));
    CHECK(places.largest_sector_cells() == k_city_sector_cells);
    CHECK(places.runners() == 4u);
  }
  // **A builder that cannot size a grid is taken at the build's ceiling**: "small" has no sizer,
  // so 64 asked under the default budget start the ceiling's two.
  {
    REQUIRE(k_small_registered);
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 64;
    config.memory_bytes = budget;
    REQUIRE(places.start(data, four_tiles("small"), &error, config));
    CHECK(places.largest_sector_cells() == gfx::k_wind_field_max_sector_cells);
    CHECK(places.runners() == 2u);
  }
}

// **The solve a field is started with reaches every tile, and its budget** (W298; wind_field.md,
// "What a multigrid holds"): off by default; the runners counted at 60 bytes a cell instead of 52,
// which the default budget still holds four of on the city fixture's largest grid (507 MiB each)
// and two of at the build's ceiling (916 MiB). No device, no time.
TEST_CASE("wind places: a field is built by the solve it was started with, at its bytes a cell") {
  const u64 mib = u64{1} << 20;
  const u64 budget = u64{k_wind_runners_budget_mib} * mib;
  const u64 cycled = k_wind_runner_multigrid_bytes_per_cell;
  const u64 ceiling = gfx::k_wind_field_max_sector_cells;
  CHECK(wind_field_runners(64, budget, k_city_sector_cells, cycled) == 4u);
  CHECK(wind_field_runners(64, budget, ceiling, cycled) == 2u);
  CHECK(wind_field_runners(64, 16384u * mib, ceiling, cycled) == 17u);  // the line solve's 20
  CHECK(wind_field_runners(64, 256u * mib, ceiling, cycled) == 1u);
  CHECK_FALSE(WindPlacesConfig{}.multigrid);
  CHECK_FALSE(gfx::WindFieldBuildDesc{}.multigrid);
  REQUIRE(k_solver_registered);
  const SceneData data = boxes_scene(std::span<const Vec2>(k_four_boxes, 5));
  for (const bool multigrid : {false, true}) {
    INFO("by multigrid: ", multigrid);
    const u32 lines = g_by_line.load(), cycles = g_by_multigrid.load();
    WindPlaces places;
    std::string error;
    WindPlacesConfig config;
    config.workers = 2;
    config.memory_bytes = budget;
    config.multigrid = multigrid;
    REQUIRE(places.start(data, four_tiles("solver"), &error, config));
    CHECK(places.runner_peak_bytes() ==
          k_city_sector_cells * (multigrid ? cycled : k_wind_runner_bytes_per_cell));
    while (places.tiles_built() < 4u && !places.failed())
      std::this_thread::yield();
    CHECK(places.tiles_built() == 4u);
    CHECK(g_by_line.load() - lines == (multigrid ? 0u : 4u));
    CHECK(g_by_multigrid.load() - cycles == (multigrid ? 4u : 0u));
  }
}

#if ENGINE_WIND_PLACES_TESTS_SKY
// **The load sizes the plan from the instances as loaded, and the start sizes nothing** (W297;
// wind_field.md, "What the runners may hold"): a scene read from a file whose one box stands on a
// unit cube fitted to 24 m. The file's box (what the read's check sizes) is the cube's 1 m; the
// loaded one is 24 m, so the figure the load keeps is the loaded plan's: its boxes' hash, and the
// largest grid a start sizing for itself finds. A start handed it sizes no tile; one handed nothing
// sizes its four. Counted by the builder's sizer. No device.
TEST_CASE(
    "wind places: the load sizes the plan from the fitted instances, and the start sizes "
    "nothing") {
  const gfx::WindFieldBuilder* real = gfx::find_wind_field_builder("field");
  if (real == nullptr || real->sector_cells == nullptr) {
    MESSAGE("this build has no wind field builder that sizes a grid: the case checks nothing");
    return;
  }
  REQUIRE(k_counted_registered);
  test::TempDir tmp{"engine_renderer_wind_sized"};
  std::string block =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/wind-street/block.gltf",
                      "content/test-scenes/wind-street/block.gltf");
  for (char& c : block)
    c = c == '\\' ? '/' : c;  // the path goes into JSON text
  const std::string text =
      R"({"format":"engine.scene.v1","name":"wind-sized","sky":{"latitude_deg":43.65,)"
      R"("day_of_year":140,"turbidity":2.5,"wind":{"speed_m_s":8,"to_deg":0,"field":{)"
      R"("builder":"counted","cell_m":4,"layers_m":[2],"margin_m":32,)"
      R"("area_m":[-128,-128,128,128]}}},"meshes":[{"name":"block","path":")" +
      block +
      R"(","fit":{"height":24}}],"instances":[{"mesh":0,"translation":[0,0,0],)"
      R"("collision":{"shape":"Box","half_extents":[0.5,0.5,0.5],"center":[0,0.5,0]}}]})";
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream f(path, std::ios::binary);
    f << text;
    REQUIRE(f.good());
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  Vector<gfx::WindFieldBox> file_boxes;
  Vector<gfx::WindFieldBox> loaded_boxes;
  scene_wind_boxes(desc, file_boxes);
  scene_wind_boxes(data, loaded_boxes);
  REQUIRE(file_boxes.size() == 1u);
  REQUIRE(loaded_boxes.size() == 1u);
  MESSAGE("the file's box ", file_boxes[0].top_y - file_boxes[0].base_y, " m high, the loaded ",
          loaded_boxes[0].top_y - loaded_boxes[0].base_y, " m");
  CHECK(loaded_boxes[0].top_y - loaded_boxes[0].base_y >
        10.0 * (file_boxes[0].top_y - file_boxes[0].base_y));
  const WindFieldSized& sized = data.wind_sized;
  CHECK(sized.boxes == 1u);
  CHECK(sized.tiles == 4u);
  CHECK(sized.boxes_hash ==
        wind_boxes_hash(std::span<const gfx::WindFieldBox>(loaded_boxes.data(), 1)));
  CHECK(sized.boxes_hash !=
        wind_boxes_hash(std::span<const gfx::WindFieldBox>(file_boxes.data(), 1)));
  REQUIRE(data.sky.has_value());
  WindFieldOptIn opt_in;
  REQUIRE(read_scene_wind_field(*data.sky->wind->field, "the scene", opt_in, error));
  for (const bool handed : {false, true}) {
    INFO("handed the load's figure: ", handed);
    WindPlaces places;
    WindPlacesConfig config;
    config.sized = handed ? &sized : nullptr;
    const u32 before = g_counted_calls.load(std::memory_order_relaxed);
    REQUIRE(places.start(data, opt_in, &error, config));
    CHECK(g_counted_calls.load(std::memory_order_relaxed) - before == (handed ? 0u : 4u));
    CHECK(places.largest_sector_cells() == sized.largest_sector_cells);
  }
  CHECK(sized.largest_sector_cells > 0u);
}
#endif

// ---- W231: the trees in slices, and a water body's area kept ------------------------------------

namespace {

// 257 trees over the four tiles' kilometre, their crowns at the slice's 2 m, one naming an instance
// that is not there (the sampler leaves it out); and the field they stand in, the queued builder's
// with its cells varied: one tile a permit, so the case says in which frame a tile arrives. No
// builder of their own is registered: the room in gfx's registry is fixed, every stand-in of this
// executable shares it, and a name past it is refused by a false alone.
constexpr u32 k_slice_trees = 257;
// The three forms of a turn (`TreesTake`), for the cases that hold in all of them.
constexpr TreesTake k_takes[3] = {TreesTake::Together, TreesTake::Eased, TreesTake::Landing};
// A frame whose times and their differences are exact in binary, so an ease's share is too.
constexpr f64 k_slice_frame_s = 1.0 / 64.0;
SceneData slice_scene() {
  const Vec2 one[1] = {{24.0f, 24.0f}};
  return boxes_scene(std::span<const Vec2>(one, 1));
}
struct SliceField {
  SceneData data = slice_scene();
  Vector<gfx::InstanceDesc> instances;
  Vector<FloraInstance> trees;
  Vec4 bounds[1] = {Vec4{0.0f, 2.0f, 0.0f, 3.0f}};
  u32 arrivals = 0;
  WindPlaces places;  // last: its destructor waits for the runner

  SliceField() {
    queue_reset(true);
    for (u32 i = 0; i < k_slice_trees; ++i) {
      gfx::InstanceDesc d;
      d.rows[0].w = static_cast<f32>(i * 37u % 1024u) + 0.5f;
      d.rows[2].w = static_cast<f32>(i * 101u % 1024u) + 0.25f;
      instances.push_back(d);
      FloraInstance tree;
      tree.instance = i == 5u ? 100000u : i;
      trees.push_back(tree);
    }
  }
  ~SliceField() {
    places.stop();
    queue_permit(64);
  }
  SliceField(const SliceField&) = delete;
  SliceField& operator=(const SliceField&) = delete;

  bool start(const WindFieldOptIn& opt_in, u32 trees_a_frame,
             TreesTake take = TreesTake::Together) {
    WindPlacesConfig config;
    config.trees_a_frame = trees_a_frame;
    config.trees_take = take;
    std::string error;
    if (!places.start(data, opt_in, &error, config)) return false;
    places.reserve(trees.size(), 1);
    return true;
  }
  // The next tile finished, so the next `frame` takes it up.
  void arrive() {
    ++arrivals;
    queue_permit(1);
    while (places.tiles_built() < arrivals)
      std::this_thread::yield();
  }
  std::span<const FloraInstance> list() const {
    return std::span<const FloraInstance>(trees.data(), trees.size());
  }
  std::span<const gfx::InstanceDesc> placed() const {
    return std::span<const gfx::InstanceDesc>(instances.data(), instances.size());
  }
  TreePlacesFrame pose(Vec2 to, f64 now) {
    return places.trees_frame(to, now, list(), placed(), bounds);
  }
  // The places a whole sampling gives now, over `out`'s own (a tree left out keeps its entry).
  f32 whole(Vec2 to, Vector<FloraPlace>& out) const {
    return sample_tree_places(places.view(), to, list(), placed(), bounds, out);
  }
  // `count` more tiles taken up, then frames of 1/64 s until nothing is due (every ease over), so
  // a case starts from trees that read their own places at the full weight. False past 600 frames.
  bool settle(Vec2 to, f64& now, u32 count) {
    for (u32 k = 0; k < count; ++k)
      arrive();
    for (u32 k = 0; k < 600; ++k) {
      now += k_slice_frame_s;
      if (!places.frame(now, 0.0)) return false;
      pose(to, now);
      if (places.trees_fresh) return places.resident() == arrivals;
    }
    return false;
  }
};

bool same_places(const FloraPlace* a, const FloraPlace* b, u32 n) {
  return n == 0 || (a != nullptr && b != nullptr && std::memcmp(a, b, n * sizeof(FloraPlace)) == 0);
}
bool same_places(const Vector<FloraPlace>& a, const Vector<FloraPlace>& b) {
  return a.size() == b.size() && same_places(a.data(), b.data(), a.size());
}

// What a tree reads once the frame's weight is taken: the free wind where there is no place.
FloraPlace tree_reads(const TreePlacesFrame& frame, u32 i) {
  if (frame.places == nullptr) return FloraPlace{1.0f, 0.0f, 1.0f};
  const FloraPlace& p = frame.places[i];
  return FloraPlace{1.0f + (p.along - 1.0f) * frame.weight, p.across * frame.weight,
                    1.0f + (p.turbulence - 1.0f) * frame.weight};
}
// The largest factor or turbulence any tree reads, as the padding's scale counts it.
f32 largest_read(const TreePlacesFrame& frame, u32 n) {
  f32 most = 1.0f;
  for (u32 i = 0; i < n; ++i) {
    const FloraPlace p = tree_reads(frame, i);
    most =
        std::max(most, std::max(std::sqrt(p.along * p.along + p.across * p.across), p.turbulence));
  }
  return most;
}
// How far apart two places are, as the cases count a step: the largest of the three differences.
f32 apart(const FloraPlace& a, const FloraPlace& b) {
  return std::max(std::fabs(a.along - b.along),
                  std::max(std::fabs(a.across - b.across), std::fabs(a.turbulence - b.turbulence)));
}
// The largest move of any tree's reading since the last call, `last` brought up to date.
f32 largest_step(const TreePlacesFrame& frame, Vector<FloraPlace>& last) {
  f32 step = 0.0f;
  for (u32 i = 0; i < last.size(); ++i) {
    const FloraPlace p = tree_reads(frame, i);
    step = std::max(step, apart(p, last[i]));
    last[i] = p;
  }
  return step;
}

// **The trees' places as every frame took them before W231**, word for word, the sampling loop too
// (so a change of the module's own sampler cannot move both sides): what the default is held to.
// Called before `trees_frame`, which clears what `frame` set.
struct BeforeSlices {
  Vector<FloraPlace> trees, from, now;
  Vec2 trees_to{0.0f, 0.0f};
  bool fresh = false;
  bool from_free = true;
  f32 most = 1.0f;
  u64 samples = 0;

  // `sample_tree_places` as it was.
  f32 sample(const SliceField& f, Vec2 to) {
    const gfx::WindFieldView view = f.places.view();
    trees.resize(f.trees.size(), FloraPlace{});
    f32 largest = 1.0f;
    for (u32 i = 0; i < f.trees.size(); ++i) {
      const FloraInstance& fi = f.trees[i];
      if (fi.instance >= f.instances.size() || fi.mesh >= 1u) continue;
      const Vec4 b = f.bounds[fi.mesh];
      const WorldPos crown = wind_place_of(f.instances[fi.instance], Vec3{b.x, b.y, b.z});
      const gfx::WindResponse r = gfx::wind_response(view, to, crown, crown.y);
      trees[i] = FloraPlace{static_cast<f32>(r.along), static_cast<f32>(r.across),
                            static_cast<f32>(r.turbulence)};
      largest = std::max(largest, std::max(static_cast<f32>(std::hypot(r.along, r.across)),
                                           static_cast<f32>(r.turbulence)));
    }
    return largest;
  }

  TreePlacesFrame frame(const SliceField& f, Vec2 to, f64 time_s) {
    const WindPlaces& places = f.places;
    if (places.view_changed) fresh = false;
    const bool turned = to.x * trees_to.x + to.y * trees_to.y < std::cos(k_wind_place_turn);
    const u32 n = f.trees.size();
    if (!fresh || turned || trees.size() != n) {
      if (places.view_changed && samples > 0 && trees.size() == n) {
        const f32 w = places.weight_before;
        from.resize(n, FloraPlace{1.0f, 0.0f, 1.0f});
        for (u32 i = 0; i < n; ++i) {
          const FloraPlace a = from_free ? FloraPlace{1.0f, 0.0f, 1.0f} : from[i];
          const FloraPlace& b = trees[i];
          from[i] =
              FloraPlace{a.along + (b.along - a.along) * w, a.across + (b.across - a.across) * w,
                         a.turbulence + (b.turbulence - a.turbulence) * w};
        }
        from_free = false;
      }
      most = sample(f, to);
      samples += n;
      trees_to = to;
      fresh = true;
    }
    TreePlacesFrame out{trees.data(), places.weight(time_s)};
    if (!from_free && from.size() == n) {
      const f32 w = out.weight;
      if (w < 1.0f) {
        now.resize(n, FloraPlace{});
        for (u32 i = 0; i < n; ++i) {
          const FloraPlace& a = from[i];
          const FloraPlace& b = trees[i];
          now[i] =
              FloraPlace{a.along + (b.along - a.along) * w, a.across + (b.across - a.across) * w,
                         a.turbulence + (b.turbulence - a.turbulence) * w};
        }
        out.places = now.data();
      }
      out.weight = 1.0f;
    }
    return out;
  }
};

}  // namespace

// **With no number set the trees read what they read before W231, to the byte**: tiles arriving
// before, during and after an ease, turns between them and on two frames running, and a tree gone
// from the list, each frame's places, weight, padding scale and count against the code as it was,
// and the ease's clock at the frame of the last arrival.
TEST_CASE("wind places: with no slices asked every tree is sampled in the frame that turns") {
  REQUIRE(k_queued_registered);
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), 0));
  BeforeSlices before;
  Vec2 to = unit_deg(10.0);
  u32 frames = 0;
  f64 arrived_at = 0.0;
  for (u32 n = 0; n < 200; ++n) {
    if (n == 2 || n == 20 || n == 31 || n == 120) {
      f.arrive();
      arrived_at = 5.0 + 0.05 * n;
    }
    if (n == 10 || n == 32 || n == 33 || n == 90) to = unit_deg(10.0 + 3.0 * n);
    if (n == 91) to = unit_deg(280.1);  // under half a degree from the last: nothing sampled
    if (n == 125) f.trees.pop_back();
    const f64 now = 5.0 + 0.05 * n;
    if (!f.places.frame(now, 0.0)) continue;
    ++frames;
    const TreePlacesFrame was = before.frame(f, to, now);
    const TreePlacesFrame is = f.pose(to, now);
    INFO("frame ", n);
    CHECK(f.places.arrived_s() == arrived_at);
    CHECK(is.weight == was.weight);
    CHECK(same_places(is.places, was.places, f.trees.size()));
    CHECK(f.places.trees_most == before.most);
    CHECK(f.places.tree_samples == before.samples);
  }
  CHECK(frames == 198u);
  CHECK(f.places.tree_passes() == 0u);
}

// **In slices a turn reaches every tree within a stated number of frames, and ends at the whole
// form's bytes.** With n trees and b a frame a pass is K = ceil(n / b) frames; every frame of it
// reads the last places whole and at most b trees are sampled, and the frame after it reads the new
// ones whole. A turn that comes during a pass waits for it, so it is read at most 2 K frames after
// the frame it came in.
TEST_CASE(
    "wind places: in slices a turn ends at the whole form's places in a stated number of "
    "frames") {
  REQUIRE(k_queued_registered);
  for (const u32 a_frame : {40u, 128u, 256u, 257u, 5000u}) {
    INFO(a_frame, " trees a frame");
    const u32 pass = (k_slice_trees + a_frame - 1u) / a_frame;
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), a_frame));
    Vec2 to = unit_deg(10.0);
    f64 now = 0.0;
    f.arrive();
    // The first places: the free wind while the pass runs, then eased in from it over the ease.
    for (u32 k = 0; k < pass; ++k, now += 0.01) {
      REQUIRE(f.places.frame(now, 0.0));
      CHECK(f.pose(to, now).places == nullptr);
    }
    REQUIRE(f.places.frame(now, 0.0));
    TreePlacesFrame read = f.pose(to, now);
    REQUIRE(read.places != nullptr);
    CHECK(read.weight == 0.0f);
    now += k_wind_place_ease_s;
    REQUIRE(f.places.frame(now, 0.0));
    read = f.pose(to, now);
    CHECK(read.weight == 1.0f);
    CHECK(f.places.trees_fresh);
    Vector<FloraPlace> want;
    f32 most = f.whole(to, want);
    CHECK(same_places(f.places.trees, want));
    CHECK(f.places.trees_most == most);
    // A turn.
    const Vector<FloraPlace> old = f.places.trees;
    to = unit_deg(70.0);
    for (u32 k = 0; k < pass; ++k) {
      now += 0.01;
      const u64 samples = f.places.tree_samples;
      REQUIRE(f.places.frame(now, 0.0));
      read = f.pose(to, now);
      CHECK(read.weight == 1.0f);
      CHECK(same_places(read.places, old.data(), old.size()));
      CHECK(f.places.tree_samples - samples <= a_frame);
      CHECK(f.places.tree_samples > samples);
    }
    now += 0.01;
    REQUIRE(f.places.frame(now, 0.0));
    read = f.pose(to, now);
    most = f.whole(to, want);
    CHECK_FALSE(same_places(want, old));
    CHECK(same_places(read.places, want.data(), want.size()));
    CHECK(f.places.trees_most == most);
    CHECK(f.places.trees_fresh);
    // Two turns, the second one frame into the first's pass.
    to = unit_deg(130.0);
    now += 0.01;
    REQUIRE(f.places.frame(now, 0.0));
    f.pose(to, now);
    to = unit_deg(200.0);
    most = f.whole(to, want);
    for (u32 k = 0; k < 2u * pass; ++k) {
      now += 0.01;
      REQUIRE(f.places.frame(now, 0.0));
      read = f.pose(to, now);
    }
    CHECK(same_places(read.places, want.data(), want.size()));
    CHECK(f.places.trees_most == most);
    CHECK(f.places.trees_fresh);
    CHECK(f.places.tree_passes() == 4u);
    // Nothing is due: no tree is sampled.
    const u64 samples = f.places.tree_samples;
    now += 0.01;
    REQUIRE(f.places.frame(now, 0.0));
    f.pose(to, now);
    CHECK(f.places.tree_samples == samples);
  }
}

// **The padding's scale is never under a place the poser reads**: the padding reads `trees_most`
// before the frame's poses, so each frame's largest place is held to the value the frame before
// left, through turns, tiles arriving during a pass and during an ease, and one whole ease more.
// The margin is a blend's rounding. In the three forms: the trees that land slice by slice read a
// place one frame after it is sampled, so a scale raised only at the pass's end would be under it.
TEST_CASE("wind places: in slices the padding has read a place's scale before any tree reads it") {
  REQUIRE(k_queued_registered);
  for (const TreesTake take : k_takes) {
    INFO("the form ", static_cast<u32>(take));
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), 40, take));
    Vec2 to = unit_deg(10.0);
    // The last two turns, over all four tiles: to the direction whose largest place is the
    // smallest, and from it to the one whose is the largest. The turns before them raise the scale
    // of no settled tree, and only such a turn tells a scale raised in time from a late one.
    f64 low_deg = 0.0, high_deg = 0.0;
    f32 low = 1e9f, high = 0.0f;
    f32 seen = 1.0f, worst = 0.0f;
    for (u32 n = 0; n < 420; ++n) {
      if (n == 0 || n == 3 || n == 60 || n == 80) f.arrive();
      if (n == 5 || n == 30 || n == 62 || n == 90 || n == 91 || n == 160)
        to = unit_deg(10.0 + 7.0 * n);
      if (n == 260) {
        Vector<FloraPlace> all;
        for (u32 d = 0; d < 36; ++d) {
          const f32 most = f.whole(unit_deg(10.0 * d), all);
          if (most < low) low = most, low_deg = 10.0 * d;
          if (most > high) high = most, high_deg = 10.0 * d;
        }
        REQUIRE(high > low * 1.01f);
        to = unit_deg(low_deg);
      }
      if (n == 340) {
        CHECK(f.places.trees_most == low);
        to = unit_deg(high_deg);
      }
      const f64 now = 0.05 * n;
      REQUIRE(f.places.frame(now, 0.0));
      const f32 padded = f.places.trees_most;
      const f32 read = largest_read(f.pose(to, now), f.trees.size());
      seen = std::max(seen, read);
      worst = std::max(worst, read / padded);
    }
    MESSAGE("the largest place read ", seen, "; the largest over its frame's scale ", worst);
    CHECK(seen > 1.0f);
    CHECK(worst <= 1.0f + 1e-5f);
    // Settled, the scale is the trees' own again and not the largest there ever was.
    Vector<FloraPlace> want;
    CHECK(f.places.trees_most == f.whole(to, want));
    CHECK(same_places(f.places.trees, want));
  }
}

// **Where slices land the scale rises slice by slice**, in the frame that samples the larger place
// and in none before it (a scale raised early would pass the case above and pad for nothing). Each
// frame's `trees_most` is held to the largest of what the next frame's trees read. The trees start
// at the direction whose places are the smallest and turn to the one that raises the scale in the
// most slices between the first and the last, so the case is about a rise.
TEST_CASE("wind places: where slices land the scale is the largest the next frame's trees read") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 40;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), k_a_frame, TreesTake::Landing));
  f64 now = 0.0;
  REQUIRE(f.settle(unit_deg(10.0), now, 4));
  const auto largest = [](const FloraPlace* p, u32 n) {
    return largest_read(TreePlacesFrame{p, 1.0f}, n);
  };
  Vector<FloraPlace> want;
  f64 from_deg = 0.0;
  f32 old_most = 1e9f;
  for (u32 d = 0; d < 36; ++d) {
    f.whole(unit_deg(10.0 * d), want);
    const f32 most = largest(want.data(), k_slice_trees);
    if (most < old_most) old_most = most, from_deg = 10.0 * d;
  }
  REQUIRE(f.settle(unit_deg(from_deg), now, 0));
  f64 to_deg = 0.0;
  u32 rises = 0;
  for (u32 d = 0; d < 36; ++d) {
    f.whole(unit_deg(10.0 * d), want);
    u32 here = 0;
    f32 most = std::max(old_most, largest(want.data(), k_a_frame));
    for (u32 s = 1; s + 1u < pass; ++s) {
      const f32 with = std::max(most, largest(want.data(), (s + 1u) * k_a_frame));
      if (with > most * 1.001f) ++here;
      most = with;
    }
    if (here > rises) rises = here, to_deg = 10.0 * d;
  }
  MESSAGE("from ", from_deg, " degrees to ", to_deg, ": the scale rises in ", rises, " slices");
  REQUIRE(rises > 0u);
  const Vec2 to = unit_deg(to_deg);
  f.whole(to, want);
  for (u32 k = 0; k < pass; ++k) {
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    f.pose(to, now);
    // Slices 0 to k are sampled, and the next frame's trees read them.
    const u32 sampled = std::min((k + 1u) * k_a_frame, k_slice_trees);
    const f32 expect = std::max(old_most, largest(want.data(), sampled));
    INFO("frame ", k, " of the pass");
    CHECK(f.places.trees_most == doctest::Approx(expect).epsilon(1e-5));
  }
  now += k_slice_frame_s;
  REQUIRE(f.places.frame(now, 0.0));
  f.pose(to, now);
  CHECK(f.places.trees_most == doctest::Approx(largest(want.data(), k_slice_trees)).epsilon(1e-5));
}

// **A tile's arrival never steps a tree, however much of a pass is sampled** (W277's promise in
// slices): tiles arriving before the first places, inside a pass, between two and during an ease,
// 10 ms a frame. What a tree reads moves in a frame by at most the ease's share of the distance
// between two places (0.01 s of 2 s, and no two places of these tiles are 4 apart); a pass whose
// ease began at the arrival would step it by most of that distance. In the three forms: a tile's
// pass is taken together and eased in each.
TEST_CASE("wind places: in slices a tile that arrives while trees hold old places steps none") {
  REQUIRE(k_queued_registered);
  for (const TreesTake take : k_takes) {
    INFO("the form ", static_cast<u32>(take));
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), 40, take));
    const Vec2 to = unit_deg(33.0);
    Vector<FloraPlace> last;
    last.resize(k_slice_trees, FloraPlace{1.0f, 0.0f, 1.0f});
    f32 step = 0.0f;
    for (u32 n = 0; n < 700; ++n) {
      if (n == 0 || n == 3 || n == 100 || n == 104) f.arrive();
      const f64 now = 0.01 * n;
      REQUIRE(f.places.frame(now, 0.0));
      step = std::max(step, largest_step(f.pose(to, now), last));
    }
    MESSAGE("the largest step of a tree's reading in one frame: ", step);
    CHECK(step > 0.0f);
    CHECK(step <= 4.0f * 0.01f / static_cast<f32>(k_wind_place_ease_s) + 1e-4f);
    CHECK(f.places.resident() == 4u);
    Vector<FloraPlace> want;
    f.whole(to, want);
    CHECK(same_places(f.places.trees, want));
  }
}

// **The eased form: a turn moves every tree evenly over as long as its pass took, and steps none.**
// While the pass is sampled the trees read their old places; from the frame after the last slice
// each reads the straight line from the old to the new, a K-th of it a frame, and ends at the whole
// form's bytes K frames later. Taken at once, a tree would move by all of it in one frame.
TEST_CASE("wind places: in the eased form a turn moves every tree evenly over its pass") {
  REQUIRE(k_queued_registered);
  for (const u32 a_frame : {20u, 40u, 128u}) {
    INFO(a_frame, " trees a frame");
    const u32 pass = (k_slice_trees + a_frame - 1u) / a_frame;
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), a_frame, TreesTake::Eased));
    f64 now = 0.0;
    REQUIRE(f.settle(unit_deg(10.0), now, 4));
    const Vec2 to = unit_deg(70.0);
    const Vector<FloraPlace> old = f.places.trees;
    Vector<FloraPlace> want = old;
    f.whole(to, want);
    f32 distance = 0.0f;
    for (u32 i = 0; i < k_slice_trees; ++i)
      distance = std::max(distance, apart(old[i], want[i]));
    REQUIRE(distance > 0.1f);  // a step would show
    Vector<FloraPlace> last = old;
    f32 step = 0.0f, off = 0.0f;
    // `pass` frames sampled, the frame that takes the pass (a share of 0), and `pass` of the ease.
    for (u32 k = 0; k <= 2u * pass; ++k) {
      now += k_slice_frame_s;
      REQUIRE(f.places.frame(now, 0.0));
      const TreePlacesFrame read = f.pose(to, now);
      REQUIRE(read.places != nullptr);
      const f32 share = k <= pass ? 0.0f : static_cast<f32>(k - pass) / static_cast<f32>(pass);
      for (u32 i = 0; i < k_slice_trees; ++i) {
        const FloraPlace line{old[i].along + (want[i].along - old[i].along) * share,
                              old[i].across + (want[i].across - old[i].across) * share,
                              old[i].turbulence + (want[i].turbulence - old[i].turbulence) * share};
        off = std::max(off, apart(tree_reads(read, i), line));
      }
      step = std::max(step, largest_step(read, last));
      if (k == 2u * pass) CHECK(same_places(read.places, want.data(), want.size()));
    }
    MESSAGE("a turn of ", distance, " at the most, the largest move in one frame ", step);
    CHECK(off <= 1e-5f);
    CHECK(step <= distance / static_cast<f32>(pass) + 1e-5f);
    CHECK(f.places.trees_fresh);
    CHECK(f.places.trees_most == f.whole(to, want));
  }
}

// **A wind that keeps turning never steps an eased tree**: a degree a frame, so a pass begins in
// the frame the last one is taken. Each ease ends as the next begins, so in any frame a tree moves
// by at most a K-th of the way between two passes' places, counted here from the passes themselves;
// taken at once it would move all of it every K frames.
TEST_CASE("wind places: in the eased form a wind that keeps turning steps no tree") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 20;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), k_a_frame, TreesTake::Eased));
  f64 now = 0.0;
  REQUIRE(f.settle(unit_deg(10.0), now, 4));
  Vector<FloraPlace> taken = f.places.trees;
  Vector<FloraPlace> last = taken;
  const u32 passes = f.places.tree_passes();
  u32 seen = passes;
  f32 step = 0.0f, distance = 0.0f;
  for (u32 n = 1; n <= 200; ++n) {
    const Vec2 to = unit_deg(10.0 + n);
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    step = std::max(step, largest_step(f.pose(to, now), last));
    if (f.places.tree_passes() != seen) {
      seen = f.places.tree_passes();
      for (u32 i = 0; i < k_slice_trees; ++i)
        distance = std::max(distance, apart(taken[i], f.places.trees[i]));
      taken = f.places.trees;
    }
  }
  MESSAGE("two passes' places ", distance, " apart at the most, the largest move in one frame ",
          step);
  CHECK(seen - passes == 200u / pass);
  CHECK(step > 0.0f);
  CHECK(step <= distance / static_cast<f32>(pass) + 1e-5f);
}

// **A turn during a tile's ease leaves the tile's ease its time** (the eased form): the turn's pass
// is taken half a second into the 2 s, and the trees go from what they read then to its places over
// what is left, not over the few frames the pass took. In any frame a tree moves by at most the
// frame's share of what is left (no two places are 4 apart), and the ease ends when the tile's
// would have.
TEST_CASE("wind places: in the eased form a turn during a tile's ease steps none") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 40;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), k_a_frame, TreesTake::Eased));
  f64 now = 0.0;
  REQUIRE(f.settle(unit_deg(10.0), now, 3));
  Vector<FloraPlace> last = f.places.trees;
  Vec2 to = unit_deg(10.0);
  f32 step = 0.0f;
  f.arrive();
  constexpr u32 k_ease_frames = 128;  // 2 s
  constexpr u32 k_turn = 32;          // half a second after the tile's pass is taken
  // The tile's pass is taken in frame `pass`, the turn comes `k_turn` frames later and its own pass
  // is taken `pass` frames after that.
  for (u32 k = 0; k <= pass + k_ease_frames; ++k) {
    if (k == pass + k_turn) to = unit_deg(70.0);
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    step = std::max(step, largest_step(f.pose(to, now), last));
    if (k < pass + k_ease_frames) CHECK_FALSE(f.places.trees_fresh);
  }
  const f32 left = static_cast<f32>(k_ease_frames - k_turn - pass);
  MESSAGE("the largest move in one frame ", step, ", ", left, " frames left at the turn's pass");
  CHECK(step > 0.0f);
  CHECK(step <= 4.0f / left + 1e-4f);
  CHECK(f.places.trees_fresh);
  Vector<FloraPlace> want;
  f.whole(to, want);
  CHECK(same_places(f.places.trees, want));
}

// **The landing form: each tree changes in the frame after its slice is sampled, not before it and
// not after.** Slice s (trees s * b on, b of them) is sampled in frame s of the pass, so in frame k
// the trees under k * b read the turn's places and every other its old one, to the byte; the last
// slice lands in frame K, when the together form would change them all.
TEST_CASE("wind places: in the landing form a tree changes in the frame after its slice alone") {
  REQUIRE(k_queued_registered);
  for (const u32 a_frame : {40u, 128u, 257u}) {
    INFO(a_frame, " trees a frame");
    const u32 pass = (k_slice_trees + a_frame - 1u) / a_frame;
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), a_frame, TreesTake::Landing));
    f64 now = 0.0;
    REQUIRE(f.settle(unit_deg(10.0), now, 4));
    const Vec2 to = unit_deg(70.0);
    const Vector<FloraPlace> old = f.places.trees;
    Vector<FloraPlace> want = old;
    f.whole(to, want);
    u32 moved = 0;
    for (u32 i = 0; i < k_slice_trees; ++i)
      moved += same_places(&old[i], &want[i], 1) ? 0u : 1u;
    REQUIRE(moved > k_slice_trees / 2u);  // a tree whose two places are one says nothing
    const u32 passes = f.places.tree_passes();
    for (u32 k = 0; k <= pass; ++k) {
      now += k_slice_frame_s;
      REQUIRE(f.places.frame(now, 0.0));
      const TreePlacesFrame read = f.pose(to, now);
      REQUIRE(read.places != nullptr);
      CHECK(read.weight == 1.0f);
      const u32 landed = std::min(k * a_frame, k_slice_trees);
      INFO("frame ", k, " of the pass, ", landed, " trees landed");
      CHECK(same_places(read.places, want.data(), landed));
      CHECK(same_places(read.places + landed, old.data() + landed, k_slice_trees - landed));
      CHECK(f.places.trees_fresh == (k == pass));
    }
    CHECK(f.places.tree_passes() == passes + 1u);
  }
}

// **A tile that arrives with half the trees landed steps none** (W277's promise in the landing
// form). Three slices of a turn's pass are sampled when the tile comes: the third lands, as its
// trees were sampled before it, and then no tree changes until the pass is done, when all of them
// ease from what each reads, the landed and the others alike, and again into the pass that samples
// the tile. A slice that went on landing would show the new tile's places at once.
TEST_CASE(
    "wind places: in the landing form a tile that comes with half the trees landed steps "
    "none") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 40;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), k_a_frame, TreesTake::Landing));
  f64 now = 0.0;
  REQUIRE(f.settle(unit_deg(10.0), now, 3));
  const Vec2 to = unit_deg(70.0);
  const Vector<FloraPlace> old = f.places.trees;
  Vector<FloraPlace> want = old;
  f.whole(to, want);  // the turn's places before the tile
  constexpr u32 k_arrival = 3;
  const u32 landed = k_arrival * k_a_frame;
  REQUIRE(landed < k_slice_trees);
  Vector<FloraPlace> last = old;
  f32 step = 0.0f;
  for (u32 k = 0; k < 400; ++k) {
    if (k == k_arrival) f.arrive();
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    const TreePlacesFrame read = f.pose(to, now);
    REQUIRE(read.places != nullptr);
    if (k >= k_arrival && k < pass) {
      INFO("frame ", k);
      CHECK(read.weight == 1.0f);
      CHECK(same_places(read.places, want.data(), landed));
      CHECK(same_places(read.places + landed, old.data() + landed, k_slice_trees - landed));
    }
    const f32 moved = largest_step(read, last);
    if (k > k_arrival) step = std::max(step, moved);
  }
  MESSAGE("the largest move in one frame after the tile's arrival: ", step);
  CHECK(step > 0.0f);
  CHECK(step <= 4.0f * static_cast<f32>(k_slice_frame_s / k_wind_place_ease_s) + 1e-4f);
  CHECK(f.places.resident() == 4u);
  CHECK(f.places.trees_fresh);
  CHECK(f.places.trees_most == f.whole(to, want));
  CHECK(same_places(f.places.trees, want));
}

// **The same turns and arrivals at the same frames give the same frames**, and with the room taken
// at the field's start no frame allocates for the trees, in any of the three forms.
TEST_CASE("wind places: slices are the scene's order, twice the same, and allocate nothing") {
  REQUIRE(k_queued_registered);
  Vector<FloraPlace> first;
  for (u32 run = 0; run < 6; ++run) {
    const bool again = run % 2u == 1u;
    const TreesTake take = k_takes[run / 2u];
    INFO("the form ", static_cast<u32>(take), std::string(again ? ", again" : ""));
    if (!again) first.clear();
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), 40, take));
    Vec2 to = unit_deg(10.0);
    u64 allocations = 0;
    u32 differ = 0, at = 0;
    for (u32 n = 0; n < 120; ++n) {
      if (n == 0 || n == 4 || n == 50) f.arrive();
      if (n == 6 || n == 52 || n == 70) to = unit_deg(10.0 + 5.0 * n);
      const f64 now = 0.05 * n;
      REQUIRE(f.places.frame(now, 0.0));
      const u64 before = mem::allocations_on_thread();
      const TreePlacesFrame read = f.pose(to, now);
      allocations += mem::allocations_on_thread() - before;
      for (u32 i = 0; i < k_slice_trees; ++i, ++at) {
        const FloraPlace p = tree_reads(read, i);
        if (!again)
          first.push_back(p);
        else if (!same_places(&p, &first[at], 1))
          ++differ;
      }
    }
    CHECK(allocations == 0u);
    CHECK(differ == 0u);
    CHECK(f.places.tree_passes() > 3u);
  }
}

// A tree gone from the list in the middle of a pass: the places are parallel to another list, so
// every tree is sampled in that frame, as with no slices, and the pass is dropped.
TEST_CASE("wind places: in slices a list whose length changes is sampled whole at once") {
  REQUIRE(k_queued_registered);
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), 40));
  Vec2 to = unit_deg(10.0);
  f.arrive();
  f64 now = 0.0;
  for (u32 n = 0; n < 100; ++n, now += 0.05) {
    REQUIRE(f.places.frame(now, 0.0));
    f.pose(to, now);
  }
  REQUIRE(f.places.trees_fresh);
  to = unit_deg(100.0);
  for (u32 n = 0; n < 2; ++n, now += 0.05) {
    REQUIRE(f.places.frame(now, 0.0));
    f.pose(to, now);
  }
  CHECK_FALSE(f.places.trees_fresh);
  f.trees.pop_back();
  const u64 samples = f.places.tree_samples;
  REQUIRE(f.places.frame(now, 0.0));
  const TreePlacesFrame read = f.pose(to, now);
  CHECK(f.places.tree_samples - samples == k_slice_trees - 1u);
  CHECK(f.places.trees_fresh);
  CHECK(f.places.tree_passes() == 1u);
  CHECK(read.weight == 1.0f);
  Vector<FloraPlace> want;
  const f32 most = f.whole(to, want);
  // The tree the sampler leaves out keeps its place; every other is the whole form's.
  CHECK(same_places(read.places, want.data(), 5));
  CHECK(same_places(read.places + 6, want.data() + 6, want.size() - 6u));
  CHECK(f.places.trees_most == most);
}

// The same in the two other forms, in the middle of what each keeps between frames: a turn's ease
// half done, and a pass with slices landed. The trees read the new list's places at the full weight
// in that frame: a turn's ease left running there would take them back to the free wind. The wind
// turns in that frame as well, so what the dropped pass had sampled is of another direction, and
// the turn after it begins a pass of its own: a pass or a landing left standing there would show.
TEST_CASE("wind places: a list that changes inside a turn's ease or a landing pass drops it") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 40;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  for (const TreesTake take : {TreesTake::Eased, TreesTake::Landing}) {
    INFO("the form ", static_cast<u32>(take));
    SliceField f;
    REQUIRE(f.start(four_tiles("queued"), k_a_frame, take));
    f64 now = 0.0;
    REQUIRE(f.settle(unit_deg(10.0), now, 4));
    const Vec2 to = unit_deg(70.0);
    const u32 frames = take == TreesTake::Eased ? pass + 1u + pass / 2u : pass / 2u;
    for (u32 k = 0; k < frames; ++k) {
      now += k_slice_frame_s;
      REQUIRE(f.places.frame(now, 0.0));
      f.pose(to, now);
    }
    CHECK_FALSE(f.places.trees_fresh);
    f.trees.pop_back();
    Vector<FloraPlace> want = f.places.trees;  // tree 5 keeps its entry
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    const Vec2 after = unit_deg(130.0);
    const TreePlacesFrame read = f.pose(after, now);
    const f32 most = f.whole(after, want);
    CHECK(read.weight == 1.0f);
    CHECK(same_places(read.places, want.data(), want.size()));
    CHECK(f.places.trees_most == most);
    CHECK(f.places.trees_fresh);
    // The next turn's first frame: one slice sampled, and every tree on the places it had.
    const u64 samples = f.places.tree_samples;
    now += k_slice_frame_s;
    REQUIRE(f.places.frame(now, 0.0));
    const TreePlacesFrame next = f.pose(unit_deg(200.0), now);
    CHECK(next.weight == 1.0f);
    CHECK(same_places(next.places, want.data(), want.size()));
    CHECK(f.places.tree_samples - samples == k_a_frame);
  }
}

// A clock that stands still (a world rate of 0) while the wind turns: an ease would have no length
// and no end, so the eased form takes the pass at once, and never a place that is not a number.
TEST_CASE("wind places: in the eased form a turn under a stopped clock is taken at once") {
  REQUIRE(k_queued_registered);
  constexpr u32 k_a_frame = 40;
  const u32 pass = (k_slice_trees + k_a_frame - 1u) / k_a_frame;
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), k_a_frame, TreesTake::Eased));
  f64 now = 0.0;
  REQUIRE(f.settle(unit_deg(10.0), now, 4));
  const Vec2 to = unit_deg(70.0);
  const Vector<FloraPlace> old = f.places.trees;
  Vector<FloraPlace> want = old;
  f.whole(to, want);
  for (u32 k = 0; k <= pass; ++k) {
    REQUIRE(f.places.frame(now, 0.0));
    const TreePlacesFrame read = f.pose(to, now);
    CHECK(read.weight == 1.0f);
    CHECK(same_places(read.places, k < pass ? old.data() : want.data(), k_slice_trees));
  }
  // The ease's own weight too: over a length of 0 it is 0 / 0, which the places above do not show
  // (no weight under 1, no blend) and the next pass would ease every tree from.
  CHECK(f.places.weight(now) == 1.0f);
  CHECK(f.places.trees_fresh);
}

// A field the first frame waits for has every tree's place in that frame, in slices too, so a
// picture of the scene never depends on how many frames came before it; its next turn is a pass.
TEST_CASE("wind places: in slices the first frame's wait still places every tree") {
  REQUIRE(k_queued_registered);
  SliceField f;
  WindFieldOptIn opt_in;
  opt_in.builder = "queued";
  opt_in.margin_m = 8.0;
  REQUIRE(f.start(opt_in, 40));
  REQUIRE(f.places.tiles() == 1u);
  queue_permit(1);
  REQUIRE(f.places.frame(5.0, 600.0));
  CHECK(f.places.waits() == 1u);
  TreePlacesFrame read = f.pose(unit_deg(10.0), 5.0);
  CHECK(read.weight == 1.0f);
  Vector<FloraPlace> want;
  f.whole(unit_deg(10.0), want);
  CHECK(same_places(read.places, want.data(), want.size()));
  CHECK(f.places.tree_samples == k_slice_trees);
  REQUIRE(f.places.frame(5.1, 600.0));
  read = f.pose(unit_deg(70.0), 5.1);
  CHECK(same_places(read.places, want.data(), want.size()));
  CHECK(f.places.tree_samples == k_slice_trees + 40u);
}

// **A water body's area is sampled when its wind turns, not every frame** (W231), and the answer
// is always a fresh sampling's: the same direction again takes no response, a direction one float
// apart, another rectangle and a tile's arrival each take the area again.
TEST_CASE("wind places: a water body's area is kept until its wind, its place or the view moves") {
  REQUIRE(k_queued_registered);
  SliceField f;
  REQUIRE(f.start(four_tiles("queued"), 0));
  f.arrive();
  REQUIRE(f.places.frame(0.0, 0.0));
  const auto fresh = [&](Vec2 to, f64 x0) {
    const u64 before = f.places.water_samples();
    const gfx::WindAreaResponse is = f.places.water_area(0, to, x0, 40.0, 700.0, 300.0, 1.0);
    const gfx::WindAreaResponse want =
        gfx::wind_area_response(f.places.view(), to, x0, 40.0, 700.0, 300.0, 1.0);
    CHECK(is.along == want.along);
    CHECK(is.across == want.across);
    CHECK(is.speed == want.speed);
    CHECK(is.inside == want.inside);
    CHECK(is.samples == want.samples);
    CHECK(want.samples > 0u);
    return f.places.water_samples() - before;
  };
  Vec2 to = unit_deg(20.0);
  CHECK(fresh(to, 100.0) > 0u);
  CHECK(fresh(to, 100.0) == 0u);
  to.x = std::nextafter(to.x, 0.0f);
  CHECK(fresh(to, 100.0) > 0u);
  CHECK(fresh(to, 100.0) == 0u);
  CHECK(fresh(to, 90.0) > 0u);
  CHECK(fresh(to, 90.0) == 0u);
  f.arrive();
  REQUIRE(f.places.frame(1.0, 0.0));
  CHECK(fresh(to, 90.0) > 0u);
  REQUIRE(f.places.frame(2.0, 0.0));
  CHECK(fresh(to, 90.0) == 0u);
}
