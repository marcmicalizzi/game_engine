// The wind at a place, read by the trees and the water (wind_places.h, W215; gfx.md, "The wind at
// a place"): the opt-in's refusals, and the trees' rule at an ease of 0 drawing exactly the free
// wind. The fixture's counts are systems/water's (wind_street_tests.cpp: it has water). No device.
#include <systems/renderer/scene.h>
#include <systems/renderer/wind_places.h>

#include <doctest/doctest.h>

#include <cmath>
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
// can build: no box, a tile past 512 cells a side, and (with the capability) a box so tall its
// sector grid passes the build's ceiling. In a build without the capability the first two read
// the same sentence and the third is refused for the builder it lacks.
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
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  CHECK(error.find("more than 512 cells a side") != std::string::npos);
  // One tower 200 m high at 2 m cells and the largest margin: its largest sector grid is about
  // 2.4e8 cells, 12 GB at the build's 50 bytes a cell, where the tile kept would be 4.4 MB.
  desc.instances.pop_back();
  desc.colliders[0].half_extents = Vec3{5.0f, 100.0f, 5.0f};
  desc.colliders[0].center = Vec3{0.0f, 100.0f, 0.0f};
  field.cell_m = 2.0f;
  field.margin_m = 256.0f;
  const bool has_builder = gfx::find_wind_field_builder("field") != nullptr;
  CHECK_FALSE(check_scene_wind_field(field, desc, "s.json", error));
  if (has_builder) {
    CHECK(error.find("cells, over the build's ceiling of " +
                     std::to_string(gfx::k_wind_field_max_sector_cells)) != std::string::npos);
    // A box a tenth as tall is accepted.
    desc.colliders[0].half_extents = Vec3{5.0f, 6.0f, 5.0f};
    desc.colliders[0].center = Vec3{0.0f, 6.0f, 0.0f};
    field.margin_m = 32.0f;
    CHECK(check_scene_wind_field(field, desc, "s.json", error));
  } else {
    CHECK(error.find("which this build does not have") != std::string::npos);
  }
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
    CHECK_FALSE(failed.frame(static_cast<f64>(n), true));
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
  CHECK(waited.frame(5.0, true));
  CHECK(waited.ready());
  CHECK(waited.weight(5.0) == 1.0f);
  WindPlaces eased;
  REQUIRE(eased.start(data, opt_in, &error));
  f64 now = 0.0;
  while (!eased.frame(now, false) && !eased.failed()) {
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
