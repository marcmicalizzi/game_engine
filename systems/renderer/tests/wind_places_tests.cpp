// The wind at a place, read by the trees and the water (wind_places.h, W215; gfx.md, "The wind at
// a place"): the opt-in's refusals, and the trees' rule at an ease of 0 drawing exactly the free
// wind. The fixture's counts are systems/water's (wind_street_tests.cpp: it has water). No device.
#include <systems/renderer/scene.h>
#include <systems/renderer/wind_places.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>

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
