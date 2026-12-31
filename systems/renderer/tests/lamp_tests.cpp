// Lamps (fire.h; docs/subsystems/renderer.md, "Lamps" and "Lights by reach"; roadmap R86, R87): the
// scene file's block and a prop's, refused past the frame's room with the count, burnt steady,
// every one in the light array behind the fires, a prop's lamp carried by its placed instances and
// counted past the room — and on a GPU, a lamp-lit floor held to the BSDF's CPU reference
// (brdf_reference.h): shadowed by an occluder under traced shadows as a point light is, unshadowed
// under the cascaded maps.

#include "test_device.h"

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/light_grid.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <brdf_reference.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

f32 luminance(Vec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

std::string lamps_json(u32 count) {
  std::string s;
  for (u32 i = 0; i < count; ++i) {
    if (i != 0) s += ",";
    s += "{\"name\":\"l" + std::to_string(i) + "\",\"position\":[" + std::to_string(i) +
         ",2,0],\"intensity\":30}";
  }
  return s;
}

}  // namespace

TEST_CASE("lamp: the scene file's lamps and a prop's lamp are read, and past the room refused") {
  const test::TempDir tmp("renderer_lamp_scene");
  const std::string path = tmp.file("lamp.json");
  REQUIRE(
      io::write_file(
          path,
          R"({"format":"engine.scene.v1","name":"lamps","terrain":{"size":17,"extent":16,"seed":1},
      "lamps":[{"name":"a","position":[1,2,3],"color":[2,1.7,1.2],"intensity":35,"reach_m":6},
               {"name":"b","position":[0,1.5,0]}],
      "props":[{"name":"lantern","mesh":"lantern.glb",
                "lamp":{"name":"globe","position":[0,0.4,0],"color":[0.6,0.8,1]}}]})") ==
      io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.lamps.size() == 2);
  CHECK(desc.fires.empty());
  const FireDesc& a = desc.lamps[0];
  CHECK(a.lamp);
  CHECK(a.name == "a");
  CHECK(a.position == WorldPos{1.0, 2.0, 3.0});
  CHECK(a.intensity == 35.0f);
  CHECK(a.reach_m == 6.0f);
  CHECK(a.flicker == 0.0f);
  CHECK(a.smoke_density == 0.0f);
  // Its chromaticity at a luminance of 1: (2, 1.7, 1.2) over its luminance.
  CHECK(luminance(a.color) == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(a.color.x / a.color.z == doctest::Approx(2.0 / 1.2).epsilon(1e-5));
  // The schema's defaults: an absent colour is white, the intensity 40 cd, the reach the fire's.
  const FireDesc& b = desc.lamps[1];
  CHECK(b.color == Vec3{1.0f, 1.0f, 1.0f});
  CHECK(b.intensity == 40.0f);
  CHECK(b.reach_m == 0.0f);
  REQUIRE(desc.props.size() == 1);
  CHECK_FALSE(desc.props[0].fire.has_value());
  REQUIRE(desc.props[0].lamp.has_value());
  CHECK(desc.props[0].lamp->position == WorldPos{0.0, 0.4, 0.0});
  CHECK(luminance(desc.props[0].lamp->color) == doctest::Approx(1.0).epsilon(1e-6));

  // A bad colour, named.
  REQUIRE(
      io::write_file(
          path,
          R"({"format":"engine.scene.v1","name":"bad","terrain":{"size":17,"extent":16,"seed":1},
      "lamps":[{"name":"x","position":[0,0,0],"color":[1,-1,1]}]})") == io::Status::Ok);
  SceneDesc bad;
  CHECK_FALSE(read_scene_file(path, bad, error));
  MESSAGE(error);
  CHECK(error.find("lamps 0") != std::string::npos);
  CHECK(error.find("color") != std::string::npos);

  // The room exactly is read; one past it is refused with the count, never cut short.
  const std::string head =
      R"({"format":"engine.scene.v1","name":"many","terrain":{"size":17,"extent":16,"seed":1},"lamps":[)";
  REQUIRE(io::write_file(path, head + lamps_json(k_max_lamps) + "]}") == io::Status::Ok);
  SceneDesc full;
  REQUIRE_MESSAGE(read_scene_file(path, full, error), error);
  CHECK(full.lamps.size() == k_max_lamps);
  REQUIRE(io::write_file(path, head + lamps_json(k_max_lamps + 1) + "]}") == io::Status::Ok);
  SceneDesc over;
  CHECK_FALSE(read_scene_file(path, over, error));
  MESSAGE(error);
  CHECK(error.find(std::to_string(k_max_lamps + 1) + " lamps") != std::string::npos);
  CHECK(error.find(std::to_string(k_max_lamps)) != std::string::npos);
}

TEST_CASE("lamp: a lamp burns steady at its colour, intensity and reach") {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.intensity = 40.0f;
  lamp.color = Vec3{1.2f, 0.95f, 0.7f};
  const WorldPos at{5.0, 2.0, -1.0};
  const FrameFire a = burn_lamp(lamp, at, 1.0f);
  const FrameFire b = burn_lamp(lamp, at, 1.0f);
  // No flicker: any clock is the same light, and the light is the block's.
  CHECK(a.intensity == 40.0f);
  CHECK(b.intensity == a.intensity);
  CHECK(b.color == a.color);
  CHECK(a.color == lamp.color);
  CHECK(a.base == at);
  // No flame and no smoke for the medium to draw; its radius is the globe's.
  CHECK(a.radius_m == lamp.radius_m);
  CHECK(a.height_m == 0.0f);
  CHECK(a.smoke_density == 0.0f);
  // The reach: the fire's rule when it names none, its own when it does, scaled with a prop.
  CHECK(a.reach_m == fire_light_reach(40.0f));
  lamp.reach_m = 6.0f;
  CHECK(burn_lamp(lamp, at, 1.0f).reach_m == 6.0f);
  const FrameFire big = burn_lamp(lamp, at, 2.0f);
  CHECK(big.reach_m == 12.0f);
  CHECK(big.intensity == 160.0f);
  // With a sky, sun units: the reach is the candela's either way.
  const FrameFire sky = burn_lamp(lamp, at, 1.0f, 1.0f / 128000.0f);
  CHECK(sky.reach_m == 6.0f);
  CHECK(sky.intensity * 128000.0f == doctest::Approx(40.0).epsilon(1e-6));
}

TEST_CASE("lamp: the light array takes every lamp, in order, behind what it has") {
  FrameFire lamps[k_max_lamps + 3];
  for (u32 i = 0; i < k_max_lamps + 3; ++i) {
    lamps[i].base = WorldPos{100.0 + i, 2.0, 0.0};
    lamps[i].intensity = 10.0f + static_cast<f32>(i);
    lamps[i].color = Vec3{1.0f, 0.9f, 0.8f};
    lamps[i].reach_m = 7.0f;
  }
  lamps[1].intensity = 0.0f;  // an unlit lamp takes no light
  FrameLighting lighting;
  lighting.light_count = 1;  // a moon
  FrameFire fire;
  fire.base = WorldPos{100.0, 0.0, 0.0};
  fire.height_m = 1.0f;
  fire.intensity = 250.0f;
  fire.reach_m = 70.0f;
  CHECK(add_fire_lights(std::span<const FrameFire>(&fire, 1), WorldPos{}, lighting) == 1);
  const WorldPos eye{100.0, 2.0, 5.0};
  const u32 added = add_lamp_lights(std::span<const FrameFire>(lamps, k_max_lamps), eye, lighting);
  CHECK(added == k_max_lamps - 1);
  CHECK(lighting.light_count == 2 + k_max_lamps - 1);
  CHECK(lighting.light_count <= k_frame_lights);
  // In their order behind the moon and the fire, at their centres in the eye's frame.
  CHECK(lighting.lights[2].color_intensity.w == 10.0f);
  CHECK(lighting.lights[3].color_intensity.w == 12.0f);
  CHECK(lighting.lights[2].position_radius.x == 0.0f);
  CHECK(lighting.lights[2].position_radius.y == 0.0f);
  CHECK(lighting.lights[2].position_radius.z == -5.0f);
  CHECK(lighting.lights[2].position_radius.w == 7.0f);
  CHECK(lighting.lights[2].direction_type.w == gfx::k_light_point);
  // The array's room is the stand-in's two, every fire and every lamp (R87): a full frame of each
  // fits, and no more than `k_max_lamps` lamps are ever taken.
  FrameLighting roomy;
  roomy.light_count = k_stand_in_lights + k_max_fires;
  CHECK(add_lamp_lights(std::span<const FrameFire>(lamps, k_max_lamps + 3), eye, roomy) ==
        k_max_lamps - 1);
}

TEST_CASE("lamp: no light grid where every light reaches the eye, and one where a lamp does not") {
  // The frame's decision without a device (R217, R214): `write_light_grid` asks
  // `gfx::build_light_grid_at`, which builds no grid when every light of the frame's array reaches
  // the eye, which is the frame's origin, and otherwise builds one where it culls there. A scene
  // with no sky lights the stand-in's two lights, whose reach of four scene radii covers every eye
  // within the scene; a lamp out of the eye's reach makes the grid worth its build.
  SceneData scene;
  scene.center = WorldPos{10.0, 0.0, -20.0};
  scene.radius = 400.0f;
  std::vector<u32> cells(gfx::k_light_grid_words);
  const WorldPos eyes[] = {WorldPos{10.0, 1.7, -20.0}, WorldPos{390.0, 40.0, -20.0},
                           WorldPos{10.0, -300.0, 260.0}};
  for (const WorldPos& eye : eyes) {
    CAPTURE(eye.x);
    FrameLighting lighting;
    frame_lighting(scene, 0, LightingOptions{}, lighting, eye);
    REQUIRE(lighting.light_count == k_stand_in_lights);
    const std::span<const gfx::ResolveLight> stand_in(lighting.lights, lighting.light_count);
    CHECK(gfx::light_grid_reaches_all(stand_in, Vec3{}));
    gfx::LightGrid none;
    CHECK_FALSE(gfx::build_light_grid_at(stand_in, Vec3{},
                                         std::span<u32>(cells.data(), cells.size()), none));
    FrameFire lamp;
    // Far enough that no cell of a grid sized by the stand-in's 1.6 km reaches holds both.
    lamp.base = WorldPos{eye.x + 400.0, eye.y, eye.z};
    lamp.intensity = 10.0f;
    lamp.color = Vec3{1.0f, 0.9f, 0.8f};
    lamp.reach_m = 7.0f;
    REQUIRE(add_lamp_lights(std::span<const FrameFire>(&lamp, 1), eye, lighting) == 1);
    const std::span<const gfx::ResolveLight> lit(lighting.lights, lighting.light_count);
    CHECK_FALSE(gfx::light_grid_reaches_all(lit, Vec3{}));
    gfx::LightGrid grid;
    REQUIRE(
        gfx::build_light_grid_at(lit, Vec3{}, std::span<u32>(cells.data(), cells.size()), grid));
    CHECK(gfx::light_grid_culls_at(grid, std::span<const u32>(cells.data(), cells.size()), Vec3{}));
    // That lamp with the stand-in's lights off, the frame's one light with a reach (R214): a grid
    // over it culls at the eye, so the frame has it, the one `build_light_grid` makes.
    LightingOptions lamp_only;
    lamp_only.lights = false;
    FrameLighting single;
    frame_lighting(scene, 0, lamp_only, single, eye);
    REQUIRE(add_lamp_lights(std::span<const FrameFire>(&lamp, 1), eye, single) == 1);
    REQUIRE(single.light_count == 1);
    const std::span<const gfx::ResolveLight> alone(single.lights, single.light_count);
    gfx::LightGrid over_one;
    REQUIRE(gfx::build_light_grid(alone, std::span<u32>(cells.data(), cells.size()), over_one));
    CHECK(gfx::light_grid_culls_at(over_one, std::span<const u32>(cells.data(), cells.size()),
                                   Vec3{}));
    gfx::LightGrid framed;
    REQUIRE(gfx::build_light_grid_at(alone, Vec3{}, std::span<u32>(cells.data(), cells.size()),
                                     framed));
    CHECK(framed.count == 1);
    CHECK(framed.cells == over_one.cells);
    CHECK(framed.refs == over_one.refs);
  }
}

TEST_CASE("lamp: a prop's lamp stands where each placed instance stands, counted past the room") {
  SceneData scene;
  scene.parts.resize(3);
  FireDesc lamp;
  lamp.lamp = true;
  lamp.position = WorldPos{0.0, 0.5, 0.25};  // from the prop's origin
  lamp.intensity = 20.0f;
  SceneProp prop{"lantern", 2u};
  prop.lamp = lamp;
  scene.props.push_back(prop);
  FireDesc fixed = lamp;
  fixed.position = WorldPos{-30.0, 2.0, 0.0};
  scene.lamps.push_back(fixed);
  FireSet set;
  set.reset(scene);
  CHECK(set.count() == 0);  // lamps are not fires
  CHECK(set.lamp_count() == 1);
  SceneInstance tail[2];
  tail[0].mesh = 2;
  tail[0].origin = WorldPos{1000.0, 5.0, 2000.0};
  tail[0].transform.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.5f * k_pi);
  tail[0].transform.scale = Vec3{2.0f, 2.0f, 2.0f};
  tail[1].mesh = 1;  // not a lamp's
  set.place(std::span<const SceneInstance>(tail, 2));
  CHECK(set.lamp_count() == 2);
  CHECK(set.lamps_refused() == 0);
  Vector<FrameFire> out;
  set.burn_lamps(1.0f, out);
  REQUIRE(out.size() == 2);
  CHECK(out[0].base == fixed.position);
  // The offset turned a quarter about +y (z to x) and doubled; the intensity four times.
  CHECK(out[1].base.x == doctest::Approx(1000.5));
  CHECK(out[1].base.y == doctest::Approx(6.0));
  CHECK(out[1].base.z == doctest::Approx(2000.0));
  CHECK(out[1].intensity == doctest::Approx(80.0));
  Vector<FrameFire> fires;
  set.burn(0.0, 1.0f, fires);
  CHECK(fires.empty());  // the medium is handed no lamp

  // A tail of more lanterns than the room: the first in its order, the rest counted.
  Vector<SceneInstance> many;
  many.resize(k_max_lamps + 5);
  for (SceneInstance& instance : many)
    instance.mesh = 2;
  set.place(std::span<const SceneInstance>(many.data(), many.size()));
  CHECK(set.lamp_count() == k_max_lamps);
  CHECK(set.lamps_refused() == 6);  // the scene's own takes one of the room
  set.place({});
  CHECK(set.lamp_count() == 1);
  CHECK(set.lamps_refused() == 0);
}

TEST_CASE("lamp: a spot lamp's direction and cone are read, and a bad one refused by its field") {
  // R239: `direction` any length, taken to unit length; the half-angles' cosines in f64; a lamp
  // with no direction the point it was, whatever its cone says.
  constexpr f64 k_degree = 3.14159265358979323846 / 180.0;  // read_lamp's own
  const test::TempDir tmp("renderer_spot_scene");
  const std::string path = tmp.file("spot.json");
  REQUIRE(
      io::write_file(
          path,
          R"({"format":"engine.scene.v1","name":"spots","terrain":{"size":17,"extent":16,"seed":1},
      "lamps":[{"name":"street","position":[0,6,0],"direction":[0,-2,0],"inner_cone_deg":30,
                "outer_cone_deg":60},
               {"name":"globe","position":[0,1.5,0]}],
      "props":[{"name":"head","mesh":"head.glb",
                "lamp":{"name":"lens","position":[0,0.4,0],"direction":[3,0,4],
                        "outer_cone_deg":90}}]})") == io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.lamps.size() == 2);
  const FireDesc& street = desc.lamps[0];
  CHECK(street.direction == Vec3{0.0f, -1.0f, 0.0f});
  CHECK(street.cos_inner == static_cast<f32>(std::cos(30.0 * k_degree)));
  CHECK(street.cos_outer == static_cast<f32>(std::cos(60.0 * k_degree)));
  CHECK(desc.lamps[1].direction == Vec3{});  // no direction: a point lamp
  REQUIRE(desc.props.size() == 1);
  REQUIRE(desc.props[0].lamp.has_value());
  const FireDesc& lens = *desc.props[0].lamp;
  CHECK(lens.direction.x == doctest::Approx(0.6).epsilon(1e-6));
  CHECK(lens.direction.z == doctest::Approx(0.8).epsilon(1e-6));
  CHECK(lens.cos_inner == 1.0f);             // the schema's inner 0
  CHECK(std::fabs(lens.cos_outer) < 1e-7f);  // 90 degrees: a full cut-off head

  // Each bad field refused, naming the lamp and the field.
  const struct {
    const char* lamp;
    const char* field;
  } bad[] = {
      {R"("direction":[0,1e-9,0])", "direction"},
      {R"("direction":[0,-1,0],"outer_cone_deg":0)", "outer_cone_deg"},
      {R"("direction":[0,-1,0],"outer_cone_deg":180)", "outer_cone_deg"},
      {R"("outer_cone_deg":-5)", "outer_cone_deg"},
      {R"("direction":[0,-1,0],"inner_cone_deg":50,"outer_cone_deg":40)", "inner_cone_deg"},
      {R"("inner_cone_deg":-1)", "inner_cone_deg"},
  };
  for (const auto& b : bad) {
    CAPTURE(b.lamp);
    REQUIRE(
        io::write_file(
            path, std::string(R"({"format":"engine.scene.v1","name":"bad","terrain":{"size":17,)"
                              R"("extent":16,"seed":1},"lamps":[{"name":"x","position":[0,2,0],)") +
                      b.lamp + "}]}") == io::Status::Ok);
    SceneDesc refused;
    CHECK_FALSE(read_scene_file(path, refused, error));
    MESSAGE(error);
    CHECK(error.find("lamps 0 (\"x\")") != std::string::npos);
    CHECK(error.find(b.field) != std::string::npos);
  }
}

TEST_CASE("lamp: a spot reaches the array as the resolve's spot, a point lamp as it was") {
  // A point lamp's light is the bytes R86 wrote: a point, its globe in `spot.z` and nothing else,
  // so a scene with no cone hands the resolve the array it handed it (no shader changed with R239).
  FrameFire point;
  point.base = WorldPos{3.0, 2.5, -1.0};
  point.intensity = 12.0f;
  point.color = Vec3{1.1f, 0.95f, 0.8f};
  point.reach_m = 9.0f;
  point.radius_m = 0.18f;
  gfx::ResolveLight was{};
  const WorldPos eye{1.0, 1.0, 1.0};
  was.position_radius = Vec4{relative(point.base, eye), point.reach_m};
  was.color_intensity = Vec4{point.color, point.intensity};
  was.direction_type = Vec4{0.0f, 0.0f, 0.0f, gfx::k_light_point};
  was.spot = Vec4{0.0f, 0.0f, point.radius_m, 0.0f};
  FrameLighting lighting;
  lighting.light_count = 0;
  REQUIRE(add_lamp_lights(std::span<const FrameFire>(&point, 1), eye, lighting) == 1);
  CHECK(std::memcmp(&lighting.lights[0], &was, sizeof(was)) == 0);

  // A spot: its axis, the cosines and the globe.
  FireDesc desc;
  desc.lamp = true;
  desc.intensity = 400.0f;
  desc.radius_m = 0.1f;
  desc.direction = Vec3{0.0f, -1.0f, 0.0f};
  desc.cos_inner = 0.9f;
  desc.cos_outer = 0.6f;
  const FrameFire spot = burn_lamp(desc, WorldPos{0.0, 8.0, 0.0}, 1.0f);
  CHECK(spot.direction == desc.direction);
  REQUIRE(add_lamp_lights(std::span<const FrameFire>(&spot, 1), eye, lighting) == 1);
  const gfx::ResolveLight& light = lighting.lights[1];
  CHECK(light.direction_type.w == gfx::k_light_spot);
  CHECK(light.direction_type.xyz() == Vec3{0.0f, -1.0f, 0.0f});
  CHECK(light.spot.x == 0.9f);
  CHECK(light.spot.y == 0.6f);
  CHECK(light.spot.z == 0.1f);
  CHECK(light.spot.w == 0.0f);

  // A prop's spot turns with each placed instance: its axis scaled per axis and turned, at unit
  // length; a point prop lamp stays a point.
  SceneData scene;
  scene.parts.resize(2);
  FireDesc head = desc;
  head.position = WorldPos{0.0, 0.5, 0.0};
  head.direction = Vec3{0.0f, 0.6f, 0.8f};
  SceneProp prop{"head", 1u};
  prop.lamp = head;
  scene.props.push_back(prop);
  FireSet set;
  set.reset(scene);
  SceneInstance tail[3];
  tail[0].mesh = 1;
  tail[0].transform.rotation = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.5f * k_pi);
  tail[0].transform.scale = Vec3{2.0f, 2.0f, 2.0f};
  tail[1].mesh = 1;  // stretched along y, then turned an eighth about -x
  tail[1].transform.rotation = quat_from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, -0.25f * k_pi);
  tail[1].transform.scale = Vec3{1.0f, 3.0f, 1.0f};
  // A scale that zeroes the axis (y and z flat): the rotation alone turns the declared axis, so
  // the lamp stays a spot pointed where the prop points it and never becomes a point lamp.
  tail[2].mesh = 1;
  tail[2].transform.rotation = tail[0].transform.rotation;
  tail[2].transform.scale = Vec3{1.0f, 0.0f, 0.0f};
  set.place(std::span<const SceneInstance>(tail, 3));
  Vector<FrameFire> out;
  set.burn_lamps(1.0f, out);
  REQUIRE(out.size() == 3);
  CHECK(out[0].direction.x == doctest::Approx(0.8).epsilon(1e-5));  // z turned to x
  CHECK(out[0].direction.y == doctest::Approx(0.6).epsilon(1e-5));
  CHECK(std::fabs(out[0].direction.z) < 1e-6f);
  CHECK(out[0].cos_inner == 0.9f);
  CHECK(out[0].cos_outer == 0.6f);
  const Vec3 stretched{0.0f, 1.8f, 0.8f};
  const Vec3 axis = rotate(tail[1].transform.rotation, stretched);
  const Vec3 turned = axis * (1.0f / std::sqrt(dot(axis, axis)));
  CHECK(out[1].direction.x == doctest::Approx(turned.x).epsilon(1e-5));
  CHECK(out[1].direction.y == doctest::Approx(turned.y).epsilon(1e-5));
  CHECK(out[1].direction.z == doctest::Approx(turned.z).epsilon(1e-5));
  CHECK(dot(out[1].direction, out[1].direction) == doctest::Approx(1.0).epsilon(1e-6));
  CHECK(out[2].direction.x == doctest::Approx(0.8).epsilon(1e-5));  // as tail[0], unscaled
  CHECK(out[2].direction.y == doctest::Approx(0.6).epsilon(1e-5));
  CHECK(std::fabs(out[2].direction.z) < 1e-6f);
  REQUIRE(add_lamp_lights(std::span<const FrameFire>(&out[2], 1), eye, lighting) == 1);
  CHECK(lighting.lights[2].direction_type.w == gfx::k_light_spot);
}

// ---- on a GPU
// ------------------------------------------------------------------------------------

namespace {

constexpr u32 k_width = 256;
constexpr u32 k_height = 192;

// The floor and the slab over it: a 12 m square at y = 0 and a 0.6 m one at y = 0.75, both facing
// up, grey and fully rough, written as a glTF with its buffer beside it.
constexpr f32 k_slab_y = 0.75f;
constexpr f32 k_slab_x0 = 1.0f, k_slab_x1 = 1.6f, k_slab_z = 0.3f;
constexpr f32 k_albedo = 0.5f;

void put_f32(std::string& bytes, f32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

void put_u32(std::string& bytes, u32 v) {
  char b[4];
  std::memcpy(b, &v, 4);
  bytes.append(b, 4);
}

// The globe: a closed cube 0.2 m across round the lamp's centre, faces outward. It stands in the
// lamp's every shadow ray unless the ray stops at the globe's radius (`FireDesc::radius_m`).
constexpr f32 k_globe_half = 0.1f;
constexpr f32 k_globe_radius = 0.18f;  // past the cube's corners, 0.173 m out
const Vec3 k_lamp_at{0.0f, 1.5f, 0.0f};

struct Quad {
  Vec3 centre, u, v, normal;  // half-axes; counter-clockwise seen from `normal`
};

bool write_room(const test::TempDir& dir, std::string& gltf_path) {
  // The floor and the slab, each facing up, then the globe's six faces.
  Vector<Quad> quads;
  quads.push_back({Vec3{0.0f, 0.0f, 0.0f}, Vec3{6.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 6.0f},
                   Vec3{0.0f, 1.0f, 0.0f}});
  quads.push_back({Vec3{0.5f * (k_slab_x0 + k_slab_x1), k_slab_y, 0.0f},
                   Vec3{0.5f * (k_slab_x1 - k_slab_x0), 0.0f, 0.0f}, Vec3{0.0f, 0.0f, k_slab_z},
                   Vec3{0.0f, 1.0f, 0.0f}});
  for (u32 axis = 0; axis < 3; ++axis) {
    for (const f32 sign : {-1.0f, 1.0f}) {
      Vec3 n{}, u{}, v{};
      (&n.x)[axis] = sign;
      (&u.x)[(axis + 1) % 3] = k_globe_half;
      (&v.x)[(axis + 2) % 3] = k_globe_half;
      quads.push_back({k_lamp_at + n * k_globe_half, u, v, n});
    }
  }
  const u32 vertices = static_cast<u32>(quads.size()) * 4;
  const u32 indices = static_cast<u32>(quads.size()) * 6;
  std::string bytes;
  for (const Quad& q : quads) {
    const bool flip = dot(cross(q.u, q.v), q.normal) < 0.0f;
    const Vec3 u = flip ? q.v : q.u;
    const Vec3 v = flip ? q.u : q.v;
    const Vec3 corners[4] = {q.centre - u - v, q.centre + u - v, q.centre + u + v,
                             q.centre - u + v};
    for (const Vec3& p : corners) {
      put_f32(bytes, p.x);
      put_f32(bytes, p.y);
      put_f32(bytes, p.z);
    }
  }
  for (const Quad& q : quads) {
    for (u32 i = 0; i < 4; ++i) {
      put_f32(bytes, q.normal.x);
      put_f32(bytes, q.normal.y);
      put_f32(bytes, q.normal.z);
    }
  }
  for (u32 i = 0; i < vertices; ++i) {
    put_f32(bytes, 0.0f);
    put_f32(bytes, 0.0f);
  }
  for (u32 q = 0; q < quads.size(); ++q) {
    const u32 b = q * 4;
    for (const u32 i : {b, b + 1, b + 2, b, b + 2, b + 3})
      put_u32(bytes, i);
  }
  const std::string bin = dir.file("room.bin");
  if (io::write_file(bin, bytes) != io::Status::Ok) return false;
  const u32 vec3_bytes = vertices * 12;
  const u32 uv_bytes = vertices * 8;
  const auto n = [](u32 v) { return std::to_string(v); };
  const std::string json =
      R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
  "nodes": [{"mesh": 0, "name": "room"}],
  "meshes": [{"name": "room", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1,
    "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
  "materials": [{"name": "grey", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1],
    "metallicFactor": 0, "roughnessFactor": 1}}],
  "buffers": [{"byteLength": )" +
      n(static_cast<u32>(bytes.size())) + R"(, "uri": "room.bin"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": )" +
      n(vec3_bytes) + R"(}, {"buffer": 0, "byteOffset": )" + n(vec3_bytes) + R"(, "byteLength": )" +
      n(vec3_bytes) + R"(}, {"buffer": 0, "byteOffset": )" + n(2 * vec3_bytes) +
      R"(, "byteLength": )" + n(uv_bytes) + R"(}, {"buffer": 0, "byteOffset": )" +
      n(2 * vec3_bytes + uv_bytes) + R"(, "byteLength": )" + n(indices * 4) + R"(}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": )" +
      n(vertices) + R"(, "type": "VEC3", "min": [-6, 0, -6], "max": [6, 1.6, 6]},
    {"bufferView": 1, "componentType": 5126, "count": )" +
      n(vertices) + R"(, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5126, "count": )" +
      n(vertices) + R"(, "type": "VEC2"},
    {"bufferView": 3, "componentType": 5125, "count": )" +
      n(indices) + R"(, "type": "SCALAR"}]})";
  gltf_path = dir.file("room.gltf");
  return io::write_file(gltf_path, json) == io::Status::Ok;
}

struct LampRig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  std::string error;

  bool build(const gfx::Device& device, const std::string& room, ShadowMode shadows,
             const FireDesc* lamp, std::span<const FireDesc> more = {}, bool scene_lights = true) {
    SceneDesc desc;
    desc.meshes.push_back(room);
    desc.cache = false;
    if (!load_scene(desc, data, error)) return false;
    if (lamp != nullptr) data.lamps.push_back(*lamp);
    for (const FireDesc& light : more)
      (light.lamp ? data.lamps : data.fires).push_back(light);
    RenderSettings settings;
    settings.shadows = shadows;
    settings.lights = false;  // the stand-in's two lights out: the lamp is the only point light
    settings.scene_lights = scene_lights;  // off: --no-lights, the scene's own out too (R239)
    settings.dither = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
      error = "unavailable";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc rd;
    rd.width = k_width;
    rd.height = k_height;
    rd.color_format = gfx::Format::R16G16B16A16Sfloat;
    rd.display = gfx::DisplayEncoding::Linear;
    return renderer.create(device, scene, resolved, rd, &error);
  }
};

// With `casts` false (R464; renderer.md, "A lamp that casts no shadow") the lamp's rays are never
// asked: the slab's shadow is the model with nothing removed, and the globe's radius, which only
// stops a ray, moves no byte.
void lamp_on_the_floor(ShadowMode shadows, const char* name, bool casts = true) {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return;
  }
  const test::TempDir dir("renderer_lamp_floor");
  std::string room;
  REQUIRE(write_room(dir, room));
  const bool traced = shadows == ShadowMode::RayTraced;

  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "globe";
  lamp.position = WorldPos{static_cast<f64>(k_lamp_at.x), static_cast<f64>(k_lamp_at.y),
                           static_cast<f64>(k_lamp_at.z)};
  lamp.intensity = 4.0f;  // the stand-in's units: its sun is 1
  lamp.color = Vec3{1.25f, 0.95f, 0.7f};
  lamp.color = lamp.color * (1.0f / luminance(lamp.color));
  lamp.radius_m = k_globe_radius;  // the cube round it is its globe
  lamp.shadow = casts;
  const Vec3 eye{1.5f, 7.0f, 3.0f};
  const Vec3 target{1.5f, 0.0f, 0.0f};
  const f32 fov_y = 60.0f * k_pi / 180.0f;
  FrameDesc frame;
  frame.camera.position =
      WorldPos{static_cast<f64>(eye.x), static_cast<f64>(eye.y), static_cast<f64>(eye.z)};
  frame.camera.target =
      WorldPos{static_cast<f64>(target.x), static_cast<f64>(target.y), static_cast<f64>(target.z)};
  frame.camera.fov_y = fov_y;
  frame.camera.znear = 0.05f;

  LampRig lit;
  if (!lit.build(device, room, shadows, &lamp)) {
    REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  CHECK(lit.renderer.unshadowed_lamps() == !casts);
  LampRig dark;
  REQUIRE_MESSAGE(dark.build(device, room, shadows, nullptr), dark.error);
  // An unlit lamp is no light at all: the same bytes as none.
  FireDesc off = lamp;
  off.intensity = 0.0f;
  LampRig unlit;
  REQUIRE_MESSAGE(unlit.build(device, room, shadows, &off), unlit.error);
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  CapturedFrame a, b, c;
  REQUIRE_MESSAGE(lit.renderer.capture(frame, channels, a, &lit.error), lit.error);
  REQUIRE_MESSAGE(dark.renderer.capture(frame, channels, b, &dark.error), dark.error);
  REQUIRE_MESSAGE(unlit.renderer.capture(frame, channels, c, &unlit.error), unlit.error);
  CHECK(lit.renderer.stats().lamp_lights == 1);
  CHECK(dark.renderer.stats().lamp_lights == 0);
  CHECK(unlit.renderer.stats().lamp_lights == 0);
  CHECK(lit.renderer.stats().fire_lights == 0);
  REQUIRE(a.light.size() == size_t{k_width} * k_height * 3);
  REQUIRE(b.light.size() == a.light.size());
  CHECK(c.light == b.light);
  // The same lamp with no radius under traced shadows: its globe stands in every shadow ray, and
  // the floor is as dark as with no lamp. Under the maps, which shadow no lamp, it is the lamp.
  FireDesc bare = lamp;
  bare.radius_m = 0.0f;
  LampRig enclosed;
  REQUIRE_MESSAGE(enclosed.build(device, room, shadows, &bare), enclosed.error);
  CapturedFrame g;
  REQUIRE_MESSAGE(enclosed.renderer.capture(frame, channels, g, &enclosed.error), enclosed.error);
  if (!casts) {
    CHECK(g.light == a.light);
    if (!traced) {
      // The maps shadow no point lamp, so there the word is nothing: the bytes of the lamp that
      // casts. (A spot's map, R461, is lamp_shadow_map_tests.cpp's.)
      FireDesc usual = lamp;
      usual.shadow = true;
      LampRig cast;
      REQUIRE_MESSAGE(cast.build(device, room, shadows, &usual), cast.error);
      CapturedFrame h;
      REQUIRE_MESSAGE(cast.renderer.capture(frame, channels, h, &cast.error), cast.error);
      CHECK(h.light == a.light);
    }
  } else if (traced) {
    // Dark but for what R115's faint-light rule adds untested (renderer.md, "A light too faint to
    // test"): at most 2^-12 of a pixel's other light, which a half's rounding may double.
    f64 most = 0.0;
    for (u32 i = 0; i < g.light.size(); ++i) {
      const f64 rest = static_cast<f64>(b.light[i]);
      most = std::max(most, std::fabs(static_cast<f64>(g.light[i]) - rest) / (rest + 1e-4));
    }
    MESSAGE("a globe with no radius moved the floor by at most " << most << " of its light");
    CHECK(most <= 1.0 / 512.0);
  } else {
    CHECK(g.light == a.light);
  }

  // Each pixel's ray onto the floor, as look_at and the projection lay it out (row 0 the top).
  const Vec3 f = normalize(target - eye);
  const Vec3 s = normalize(cross(f, Vec3{0.0f, 1.0f, 0.0f}));
  const Vec3 u = cross(s, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(fov_y));
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const brdf_ref::Dvec3 lamp_at = brdf_ref::dvec3(k_lamp_at);
  u32 checked = 0, shadowed = 0, outside = 0;
  f64 worst = 0.0;
  for (u32 py = 2; py < k_height; py += 3) {
    for (u32 px = 2; px < k_width; px += 3) {
      const f64 xn = (2.0 * (px + 0.5) / k_width - 1.0) * t * aspect;
      const f64 yn = (1.0 - 2.0 * (py + 0.5) / k_height) * t;
      const brdf_ref::Dvec3 d = brdf_ref::normalize(brdf_ref::dvec3(f) + brdf_ref::dvec3(s) * xn +
                                                    brdf_ref::dvec3(u) * yn);
      const brdf_ref::Dvec3 e = brdf_ref::dvec3(eye);
      // The globe seen from above, and a margin about it: not the floor (the ray's slab test
      // against its box grown by 5 cm).
      {
        f64 t0 = 0.0, t1 = 1e30;
        const f64 lo[3] = {lamp_at.x - 0.15, lamp_at.y - 0.15, lamp_at.z - 0.15};
        const f64 hi[3] = {lamp_at.x + 0.15, lamp_at.y + 0.15, lamp_at.z + 0.15};
        const f64 o[3] = {e.x, e.y, e.z}, dd[3] = {d.x, d.y, d.z};
        for (u32 k = 0; k < 3; ++k) {
          const f64 a0 = (lo[k] - o[k]) / dd[k], a1 = (hi[k] - o[k]) / dd[k];
          t0 = std::max(t0, std::min(a0, a1));
          t1 = std::min(t1, std::max(a0, a1));
        }
        if (t0 <= t1) continue;
      }
      // The slab seen from above, and a margin about it: not the floor.
      const f64 ts = (static_cast<f64>(k_slab_y) - e.y) / d.y;
      const f64 sx = e.x + d.x * ts, sz = e.z + d.z * ts;
      if (sx > static_cast<f64>(k_slab_x0) - 0.15 && sx < static_cast<f64>(k_slab_x1) + 0.15 &&
          std::fabs(sz) < static_cast<f64>(k_slab_z) + 0.15)
        continue;
      const f64 tf = -e.y / d.y;
      const brdf_ref::Dvec3 p{e.x + d.x * tf, 0.0, e.z + d.z * tf};
      if (std::fabs(p.x) > 5.5 || std::fabs(p.z) > 5.5) continue;
      // The slab's shadow from the lamp: the floor points whose midpoint with the lamp is over it.
      const f64 x0 = static_cast<f64>(k_slab_x0), x1 = static_cast<f64>(k_slab_x1);
      const f64 z1 = static_cast<f64>(k_slab_z);
      const f64 mx = 0.5 * (p.x + static_cast<f64>(lamp_at.x));
      const f64 mz = 0.5 * (p.z + static_cast<f64>(lamp_at.z));
      const f64 edge =
          std::min(std::min(std::fabs(mx - x0), std::fabs(mx - x1)), std::fabs(std::fabs(mz) - z1));
      if (edge < 0.08) continue;  // the pixel's footprint may straddle the shadow's edge
      const bool in_shadow = mx > x0 && mx < x1 && std::fabs(mz) < z1;
      brdf_ref::Surface surface;
      surface.position = p;
      surface.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
      surface.view = brdf_ref::normalize(e - p);
      surface.albedo = brdf_ref::splat(static_cast<f64>(k_albedo));
      surface.roughness = 1.0;
      const brdf_ref::Dvec3 to_light = lamp_at - p;
      const f64 d2 = brdf_ref::dot(to_light, to_light);
      const f64 reach = static_cast<f64>(fire_light_reach(lamp.intensity));
      const brdf_ref::Dvec3 radiance =
          brdf_ref::dvec3(lamp.color) *
          (static_cast<f64>(lamp.intensity) * brdf_ref::distance_attenuation(d2, reach));
      brdf_ref::Dvec3 expected = brdf_ref::direct(surface, brdf_ref::normalize(to_light), radiance);
      if (traced && in_shadow && casts) expected = brdf_ref::Dvec3{};
      const u32 i = (py * k_width + px) * 3;
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = static_cast<f64>(a.light[i + ch]) - static_cast<f64>(b.light[i + ch]);
        const f64 want = ch == 0 ? expected.x : (ch == 1 ? expected.y : expected.z);
        const f64 err = std::fabs(got - want) / (std::fabs(want) * 0.02 + 2e-3);
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " (" << p.x << ", " << p.z << ") channel " << ch
                           << ": " << got << " against the reference's " << want);
        }
        CHECK(err <= 1.0);
      }
      ++checked;
      (in_shadow ? shadowed : outside) += 1;
    }
  }
  MESSAGE(std::string(name) << ": " << checked << " floor pixels held to the reference ("
                            << shadowed << " in the slab's shadow from the lamp, " << outside
                            << " outside it), worst at " << worst << " of the allowance");
  CHECK(checked > 1000);
  CHECK(shadowed > 30);
  // The same frame again is the same bytes: a lamp is steady.
  CapturedFrame again;
  REQUIRE_MESSAGE(lit.renderer.capture(frame, channels, again, &lit.error), lit.error);
  CHECK(again.light == a.light);
}

// **Lights by reach** (gfx/light_grid.h; renderer.md, "Lights by reach"; R87): a floor under 63
// lamps of short reach and six fires, the slab and the globe's cube among them, drawn with the
// grid and without it (`renderer.lights.grid`) on one renderer: the same bytes in the linear light
// the resolve wrote, because a light's windowed inverse square is exactly zero past its reach and
// the walk keeps the array's order. The grid has to have culled for the comparison to mean
// anything: its set bits are far fewer than its cells times its lights.
void lights_by_reach(ShadowMode shadows, const char* name) {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return;
  }
  const test::TempDir dir("renderer_lights_by_reach");
  std::string room;
  REQUIRE(write_room(dir, room));
  Vector<FireDesc> lights;
  for (u32 j = 0; j < 7; ++j) {
    for (u32 i = 0; i < 9; ++i) {
      FireDesc lamp;
      lamp.lamp = true;
      lamp.name = "lamp";
      lamp.position = WorldPos{-5.0 + 1.25 * i, 0.3 + 0.15 * ((i + j) % 5), -4.5 + 1.5 * j};
      lamp.intensity = 0.4f + 0.05f * static_cast<f32>((i * 7 + j) % 9);
      lamp.color = Vec3{0.6f + 0.05f * static_cast<f32>(i % 5), 1.0f,
                        0.5f + 0.08f * static_cast<f32>(j % 6)};
      lamp.color = lamp.color * (1.0f / luminance(lamp.color));
      lamp.reach_m = 0.9f + 0.25f * static_cast<f32>((i + 2 * j) % 6);
      lights.push_back(lamp);
    }
  }
  for (u32 k = 0; k < 6; ++k) {  // more than the four the array took before R87
    FireDesc fire;
    fire.name = "fire";
    fire.position = WorldPos{-4.0 + 1.6 * k, 0.0, 4.0 - 1.2 * (k % 3)};
    fire.radius_m = 0.2f;
    fire.height_m = 0.5f;
    fire.intensity = 0.02f;  // reaches 0.63 m (fire_light_reach)
    fire.seed = 11 + k;
    lights.push_back(fire);
  }
  LampRig rig;
  if (!rig.build(device, room, shadows, nullptr, std::span<const FireDesc>(lights))) {
    REQUIRE_MESSAGE(rig.error == "unavailable", rig.error);
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 9.0, 7.5};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = 70.0f * k_pi / 180.0f;
  frame.camera.znear = 0.05f;
  frame.world_time_s = 3.25;  // the fires flicker by the clock: one clock for both frames
  CaptureChannels channels;
  channels.color = false;  // the rig's target is linear: its picture is the light channel
  channels.light = true;
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.lights.grid=true");
      (void)tunables::apply_overrides("renderer.shadow.light_rays=8");
    }
  } restore;
  // Under the cap on the shadow rays (R213; renderer.md, "A cap on the shadow rays a pixel
  // traces") as well as without it: every ray (`light_rays` 0), the default's 8, and 3, where most
  // lit pixels under traced shadows are cut. The grid lists more lights at a point than reach it,
  // and the whole array far more, so the cap's ranking is entered with the grid off where it is
  // not with it on; the ranking only decides, one walk adds every light, and a cut depends on the
  // lights that reach the point alone, so all three hold the grid to the byte — and count the same
  // capped pixels.
  const auto pair = [&](const char* rays, CapturedFrame& culled, CapturedFrame& whole) {
    REQUIRE(tunables::apply_overrides(rays));
    REQUIRE(tunables::apply_overrides("renderer.lights.grid=true"));
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, culled, &rig.error), rig.error);
    const auto on = rig.renderer.stats();
    REQUIRE(tunables::apply_overrides("renderer.lights.grid=false"));
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, whole, &rig.error), rig.error);
    const auto off = rig.renderer.stats();
    u32 differ = 0;
    for (u32 i = 0; i < culled.light.size(); ++i)
      differ += culled.light[i] != whole.light[i];
    MESSAGE(std::string(name) << ", " << std::string(rays) << ": " << differ
                              << " light values differ with the grid off; capped pixels "
                              << on.light_cap_pixels << " on, " << off.light_cap_pixels << " off");
    CHECK(differ == 0);
    CHECK(culled.light == whole.light);
    CHECK(on.light_cap_pixels == off.light_cap_pixels);
    return std::make_pair(on, off);
  };
  CapturedFrame cut_on, cut_off, default_on, default_off;
  const auto cut = pair("renderer.shadow.light_rays=3", cut_on, cut_off);
  (void)pair("renderer.shadow.light_rays=8", default_on, default_off);
  CapturedFrame culled, whole;
  const auto [on, off] = pair("renderer.shadow.light_rays=0", culled, whole);
  CHECK(on.light_cap_pixels == 0);
  if (shadows == ShadowMode::RayTraced) {
    // The cap was taken at 3: pixels stopped at it with the share unmet (their untraced lamps
    // are faint enough here that the halves need not move).
    CHECK(cut.first.light_cap_pixels > 0);
  } else {
    // Under the maps no lamp is traced, and the cap is never asked.
    CHECK(cut_on.light == culled.light);
    CHECK(default_on.light == culled.light);
  }
  CHECK(on.lamp_lights == 63);
  CHECK(on.fire_lights == 6);
  CHECK(on.light_grid_cells > 100);
  CHECK(off.light_grid_cells == 0);
  CHECK(off.light_grid_refs == 0);
  // It culled: on average a cell holds a small share of the 69 lights.
  const f64 per_cell = static_cast<f64>(on.light_grid_refs) / on.light_grid_cells;
  MESSAGE(std::string(name) << ": " << on.light_grid_cells << " cells, " << on.light_grid_refs
                            << " set bits, " << per_cell << " lights a cell of 69");
  CHECK(per_cell < 8.0);
  REQUIRE(culled.light.size() == size_t{k_width} * k_height * 3);
  REQUIRE(whole.light.size() == culled.light.size());
  // And the floor is lit: the lamps reach it (the frame is not the moonless dark of none).
  u32 lit = 0;
  for (u32 i = 0; i < culled.light.size(); ++i)
    lit += culled.light[i] > 1e-3f;
  CHECK(lit > culled.light.size() / 8);
}

// **The cap on the shadow rays a pixel traces** (renderer.md; R213): twelve lamps whose reach
// covers the whole floor, some low beside the slab so that it shadows them over parts of it, drawn
// with every ray traced (`renderer.shadow.light_rays=0`), with three rays a pixel and at the
// default's eight. Where the floor sees every lamp, the capped picture is the traced one (the
// traced lamps' visibility, 1, is what the untraced are added at); every value lies between the
// fills that leave the untraced lamps out and light them unshadowed, and so does every ray's; the
// default's error is held to what was measured; the pixels that stopped at the cap are counted,
// fewer for a larger share, and the same frame twice is the same bytes; where the cap is not taken
// (its edge, compiled in or out) the bytes are every ray's; drawn by class the frame is the one
// draw's; and under the maps, which trace no lamp, the cap changes no byte. The default's error on
// the cap's floor against every ray, as a display's codes (below): what R213's mend measured there
// and a margin (renderer.md, "What it keeps").
constexpr u32 k_default_over2_most = 0;  // measured 0: none can be, with the worst held to 2
constexpr i32 k_default_worst_most = 2;  // measured 1, and a code's margin

void shadow_ray_cap(ShadowMode shadows, const char* name) {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return;
  }
  const test::TempDir dir("renderer_shadow_ray_cap");
  std::string room;
  REQUIRE(write_room(dir, room));
  Vector<FireDesc> lamps;
  for (u32 k = 0; k < 12; ++k) {
    FireDesc lamp;
    lamp.lamp = true;
    lamp.name = "lamp";
    const f64 a = 0.5236 * k;  // round the slab, at two radii and three heights
    const f64 r = (k % 2 == 0) ? 1.6 : 3.4;
    lamp.position = WorldPos{1.3 + r * std::cos(a), 0.45 + 0.6 * (k % 3), r * std::sin(a)};
    lamp.intensity = 0.6f + 0.15f * static_cast<f32>(k % 4);
    lamp.color =
        Vec3{0.8f + 0.04f * static_cast<f32>(k % 5), 1.0f, 0.7f + 0.05f * static_cast<f32>(k % 4)};
    lamp.color = lamp.color * (1.0f / luminance(lamp.color));
    lamp.reach_m = 20.0f;
    lamps.push_back(lamp);
  }
  LampRig rig;
  if (!rig.build(device, room, shadows, nullptr, std::span<const FireDesc>(lamps))) {
    REQUIRE_MESSAGE(rig.error == "unavailable", rig.error);
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  LampRig dark;
  REQUIRE_MESSAGE(dark.build(device, room, shadows, nullptr), dark.error);
  FrameDesc frame;
  frame.camera.position = WorldPos{1.5, 7.0, 3.0};
  frame.camera.target = WorldPos{1.5, 0.0, 0.0};
  frame.camera.fov_y = 60.0f * k_pi / 180.0f;
  frame.camera.znear = 0.05f;
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.shadow.light_rays=8");
      (void)tunables::apply_overrides("renderer.shadow.light_cap_share=0.002");
      (void)tunables::apply_overrides("renderer.shadow.light_cap_fill=0");
    }
  } restore;
  const auto draw = [&](const char* overrides, CapturedFrame& out, u32& capped) {
    REQUIRE(tunables::apply_overrides(overrides));
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, out, &rig.error), rig.error);
    capped = rig.renderer.stats().light_cap_pixels;
  };
  CapturedFrame every, three, three_again, three_wide, eight, none_lit;
  u32 every_capped = 0, three_capped = 0, again_capped = 0, wide_capped = 0, eight_capped = 0;
  // Every side is the rig's first frame of its kind: the chain's first frame, which sizes its
  // capacity from nothing (renderer.md, "The ray tracing chain's memory"), left no caster out here.
  draw("renderer.shadow.light_rays=0", every, every_capped);
  draw("renderer.shadow.light_rays=8", eight, eight_capped);
  draw("renderer.shadow.light_rays=3", three, three_capped);
  draw("renderer.shadow.light_rays=3", three_again, again_capped);
  draw("renderer.shadow.light_cap_share=1", three_wide, wide_capped);
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_cap_share=0.002"));
  REQUIRE_MESSAGE(dark.renderer.capture(frame, channels, none_lit, &dark.error), dark.error);
  REQUIRE(every.light.size() == size_t{k_width} * k_height * 3);
  REQUIRE(three.light.size() == every.light.size());
  CHECK(every_capped == 0);
  // The cap is deterministic: the same frame twice is the same bytes and the same count.
  CHECK(three_again.light == three.light);
  CHECK(again_capped == three_capped);
  if (shadows != ShadowMode::RayTraced) {
    // Under the maps no lamp is traced: the cap is not asked, and counts nothing.
    CHECK(three.light == every.light);
    CHECK(eight.light == every.light);
    CHECK(three_capped == 0);
    CHECK(eight_capped == 0);
    return;
  }
  // The fills at three rays: the untraced lamps unshadowed (1) and not at all (2), which bracket
  // the estimate (0, the default) and every ray's picture.
  CapturedFrame three_open, three_dark;
  u32 open_capped = 0, dark_capped = 0;
  draw("renderer.shadow.light_cap_fill=1", three_open, open_capped);
  draw("renderer.shadow.light_cap_fill=2", three_dark, dark_capped);
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_cap_fill=0"));
  CHECK(open_capped == three_capped);  // the fill moves no cut
  CHECK(dark_capped == three_capped);
  // The lamps unshadowed: the same rig under the cascaded maps, which shadow no lamp.
  LampRig open;
  REQUIRE_MESSAGE(
      open.build(device, room, ShadowMode::Cascaded, nullptr, std::span<const FireDesc>(lamps)),
      open.error);
  LampRig open_dark;  // its own floor with no lamp, since the two rigs' sun may differ
  REQUIRE_MESSAGE(open_dark.build(device, room, ShadowMode::Cascaded, nullptr), open_dark.error);
  CapturedFrame unshadowed, unshadowed_base;
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=0"));
  REQUIRE_MESSAGE(open.renderer.capture(frame, channels, unshadowed, &open.error), open.error);
  REQUIRE_MESSAGE(open_dark.renderer.capture(frame, channels, unshadowed_base, &open_dark.error),
                  open_dark.error);
  MESSAGE(std::string(name) << ": " << three_capped << " pixels stopped at three rays with the "
                            << "0.2% share unmet, " << wide_capped << " with a share of 1, "
                            << eight_capped << " at the default's eight");
  CHECK(three_capped > 0);
  CHECK(wide_capped <= three_capped);
  u32 seen_all = 0, differ = 0, over = 0, bracket_out = 0;
  f64 worst_seen = 0.0, worst_bound = 0.0, worst_bracket = 0.0;
  const auto at = [](const CapturedFrame& f, u32 i) { return static_cast<f64>(f.light[i]); };
  // The target is halves: two sums of the same terms in another order may round apart by a step
  // of the pixel's whole light.
  const auto step = [](f64 x) { return std::ldexp(1.0, std::ilogb(std::max(x, 1e-30)) - 10); };
  // A pixel whose every channel is lit as with no lamp shadowed: it sees every lamp.
  Vector<u8> sees;
  sees.resize(size_t{k_width} * k_height);
  for (u32 px = 0; px < sees.size(); ++px) {
    bool all = true;
    for (u32 ch = 0; ch < 3; ++ch) {
      const u32 i = px * 3 + ch;
      const f64 open_light = at(unshadowed, i) - at(unshadowed_base, i);
      const f64 ref = at(every, i) - at(none_lit, i);
      all = all && open_light > 1e-4 && std::fabs(ref - open_light) <= 1e-5 * open_light;
    }
    sees[px] = all ? 1 : 0;
  }
  for (u32 i = 0; i < every.light.size(); ++i) {
    const f64 base = at(none_lit, i);
    const f64 ref = at(every, i) - base;
    const f64 got = at(three, i) - base;
    const f64 open_light = at(unshadowed, i) - at(unshadowed_base, i);
    differ += three.light[i] != every.light[i];
    // The fills' bracket, every pixel: the untraced lamps at 0 and at 1 hold the estimate between
    // them, and every ray's picture, whose untraced lamps are seen in part, too — to a step of the
    // pixel's light, since every ray adds them in the array's order and the cap after the walk.
    {
      const f64 lo = at(three_dark, i), hi = at(three_open, i);
      const f64 slack = step(std::max(std::fabs(hi), std::fabs(at(every, i))));
      const f64 e =
          std::max({lo - at(three, i), at(three, i) - hi, lo - at(every, i), at(every, i) - hi}) /
          slack;
      worst_bracket = std::max(worst_bracket, e);
      if (e > 1.0 && bracket_out < 6) {
        MESSAGE("value " << i << ": dark fill " << lo << ", estimate " << at(three, i)
                         << ", every ray " << at(every, i) << ", open fill " << hi);
      }
      bracket_out += e > 1.0;
    }
    if (open_light <= 1e-4) continue;
    // Within the untraced lamps' light: no fill moves a pixel by more than every lamp's.
    const f64 bound = std::fabs(got - ref) / (open_light * (1.0 + 1e-3) + 1e-5);
    worst_bound = std::max(worst_bound, bound);
    CHECK(bound <= 1.0);
    // The floor that sees every lamp: the capped picture is the traced one, to the sum's rounding
    // (the traced lamps' rays are the walk's own, one body capped or not, and their visibility, 1,
    // is what the untraced are added at).
    const u32 px = i / 3, x = px % k_width, y = px / k_width;
    if (sees[px] == 0) continue;
    ++seen_all;
    const f64 e = std::fabs(got - ref) / (1e-4 * open_light + step(at(every, i)));
    worst_seen = std::max(worst_seen, e);
    if (e > 1.0 && over < 6) {
      MESSAGE("pixel " << x << "," << y << " channel " << i % 3 << ": capped " << got
                       << ", every ray " << ref << ", unshadowed " << open_light << ", base "
                       << base);
    }
    over += e > 1.0;
  }
  MESSAGE(std::string(name) << ": " << differ << " light values differ from every ray's; "
                            << seen_all << " see every lamp, worst there " << worst_seen
                            << " of a half's step and 1e-4 of the light; the worst elsewhere "
                            << worst_bound << " of the lamps' unshadowed light; the fills' "
                            << "bracket worst at " << worst_bracket << " of a step, " << bracket_out
                            << " values outside it");
  CHECK(differ > 0);  // three rays of twelve changed the picture where the slab shadows
  CHECK(seen_all > 1000);
  CHECK(over == 0);
  CHECK(bracket_out == 0);

  // **The default's error on this floor** (renderer.md, "What it keeps"): eight rays of twelve at
  // the 0.2% share against every ray, as a display's code of each value (x / (1 + x), sRGB, 8
  // bits): the values more than 2 codes off and the worst, each held to what was measured here plus
  // a stated margin.
  const auto code = [](f64 x) {
    const f64 t = std::max(x, 0.0) / (1.0 + std::max(x, 0.0));
    const f64 s = t <= 0.0031308 ? 12.92 * t : 1.055 * std::pow(t, 1.0 / 2.4) - 0.055;
    return static_cast<i32>(std::lround(s * 255.0));
  };
  u32 eight_over2 = 0;
  i32 eight_worst = 0;
  for (u32 i = 0; i < every.light.size(); ++i) {
    const i32 d = std::abs(code(at(eight, i)) - code(at(every, i)));
    eight_over2 += d > 2;
    eight_worst = std::max(eight_worst, d);
  }
  MESSAGE(std::string(name) << ": the default (8 rays, 0.2%) against every ray: " << eight_over2
                            << " values over 2 codes of 255, the worst " << eight_worst);
  CHECK(eight_over2 <= k_default_over2_most);
  CHECK(eight_worst <= k_default_worst_most);

  // **Where the cap is not taken** (renderer.md, "What it keeps"): four of the lamps, and a fifth
  // far off the floor whose reach meets nothing here, so the whole array lists five where four
  // reach. Made with the cap at four, the capped walk is compiled in (the leading two and five
  // lamps are more than four); at four rays with the grid off the ranking is entered (five listed)
  // and finds four candidates, the cap's edge, and cuts nothing; at eight it is not entered. Both
  // are every ray's bytes. Made at the default's eight, the walk is compiled out, and that
  // pipeline draws the same bytes as well.
  Vector<FireDesc> four;
  for (u32 k = 0; k < 4; ++k)
    four.push_back(lamps[k]);
  FireDesc far = lamps[0];
  far.position = WorldPos{40.0, 0.5, 0.0};
  far.reach_m = 1.0f;
  four.push_back(far);
  struct Grid {
    ~Grid() { (void)tunables::apply_overrides("renderer.lights.grid=true"); }
  } grid;
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=4"));
  CHECK(shadow_light_cap_compiled(0, four.size(), false));
  LampRig few;
  REQUIRE_MESSAGE(few.build(device, room, shadows, nullptr, std::span<const FireDesc>(four)),
                  few.error);
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=8"));
  CHECK_FALSE(shadow_light_cap_compiled(0, four.size(), false));
  LampRig few_out;
  REQUIRE_MESSAGE(few_out.build(device, room, shadows, nullptr, std::span<const FireDesc>(four)),
                  few_out.error);
  REQUIRE(tunables::apply_overrides("renderer.lights.grid=false"));
  const auto draw_few = [&](LampRig& r, const char* rays, CapturedFrame& out) {
    REQUIRE(tunables::apply_overrides(rays));
    REQUIRE_MESSAGE(r.renderer.capture(frame, channels, out, &r.error), r.error);
    CHECK(r.renderer.stats().light_cap_pixels == 0);
  };
  CapturedFrame few_every, few_edge, few_eight, few_grid, out_every, out_eight;
  draw_few(few, "renderer.shadow.light_rays=0", few_every);
  draw_few(few, "renderer.shadow.light_rays=0", few_every);
  draw_few(few, "renderer.shadow.light_rays=4", few_edge);
  draw_few(few, "renderer.shadow.light_rays=8", few_eight);
  REQUIRE(tunables::apply_overrides("renderer.lights.grid=true"));
  draw_few(few, "renderer.shadow.light_rays=4", few_grid);
  draw_few(few_out, "renderer.shadow.light_rays=0", out_every);
  draw_few(few_out, "renderer.shadow.light_rays=0", out_every);
  draw_few(few_out, "renderer.shadow.light_rays=8", out_eight);
  CHECK(few_edge.light == few_every.light);
  CHECK(few_eight.light == few_every.light);
  CHECK(few_grid.light == few_every.light);
  CHECK(out_every.light == few_every.light);
  CHECK(out_eight.light == few_every.light);

  // **The resolve by class keeps its early depth test** (renderer.md, "A cap on the shadow rays a
  // pixel traces"; R151): drawn by class, depth-equal, the capped frame is the one draw's bytes and
  // counts the same pixels, none of another class's.
  tunables::Tunable* classes = tunables::find("renderer.resolve.classes");
  REQUIRE(classes != nullptr);
  std::string previous;
  classes->append_value(previous);
  struct Classes {
    tunables::Tunable* t;
    const std::string& was;
    ~Classes() { (void)t->set_from_text(was); }
  } classes_back{classes, previous};
  REQUIRE(classes->set_from_text("draws"));
  LampRig classed;
  REQUIRE_MESSAGE(classed.build(device, room, shadows, nullptr, std::span<const FireDesc>(lamps)),
                  classed.error);
  REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=3"));
  CapturedFrame by_class;
  REQUIRE_MESSAGE(classed.renderer.capture(frame, channels, by_class, &classed.error),
                  classed.error);
  REQUIRE_MESSAGE(classed.renderer.capture(frame, channels, by_class, &classed.error),
                  classed.error);
  MESSAGE(std::string(name) << ": by class, " << classed.renderer.resolve_classes_drawn()
                            << " classes drawn, " << classed.renderer.stats().light_cap_pixels
                            << " capped pixels");
  CHECK(classed.renderer.resolve_classes_drawn() > 0);
  CHECK(by_class.light == three.light);
  CHECK(classed.renderer.stats().light_cap_pixels == three_capped);
}

// **A lamp that casts no shadow takes none of the cap's rays** (R464; renderer.md, "A lamp that
// casts no shadow"): two lamps that both reach the whole floor, drawn at one ray a pixel and at
// every ray. Where both cast, the cap cuts one of them and pixels stop at it with the share unmet.
// Where the stronger casts none, the weaker is the only candidate, so nothing is cut and one ray
// draws every ray's bytes.
void unshadowed_takes_no_ray() {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return;
  }
  const test::TempDir dir("renderer_unshadowed_cap");
  std::string room;
  REQUIRE(write_room(dir, room));
  Vector<FireDesc> lamps;
  for (u32 k = 0; k < 2; ++k) {
    FireDesc lamp;
    lamp.lamp = true;
    lamp.name = "lamp";
    lamp.position = WorldPos{k == 0 ? 3.0 : 1.3, 1.2, k == 0 ? 0.0 : 1.6};  // beside the slab
    lamp.intensity = k == 0 ? 4.0f : 2.0f;
    lamp.reach_m = 20.0f;
    lamps.push_back(lamp);
  }
  struct Restore {
    ~Restore() { (void)tunables::apply_overrides("renderer.shadow.light_rays=8"); }
  } restore;
  FrameDesc frame;
  frame.camera.position = WorldPos{1.5, 7.0, 3.0};
  frame.camera.target = WorldPos{1.5, 0.0, 0.0};
  frame.camera.fov_y = 60.0f * k_pi / 180.0f;
  frame.camera.znear = 0.05f;
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  for (const bool casts : {true, false}) {
    CAPTURE(casts);
    lamps[0].shadow = casts;
    // Made at one ray, so the capped walk is compiled in either way.
    REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=1"));
    CHECK(shadow_light_cap_compiled(0, lamps.size(), false));
    LampRig rig;
    if (!rig.build(device, room, ShadowMode::RayTraced, nullptr,
                   std::span<const FireDesc>(lamps.data(), lamps.size()))) {
      REQUIRE_MESSAGE(rig.error == "unavailable", rig.error);
      MESSAGE("skipped: traced shadows are not available here");
      return;
    }
    CapturedFrame every, one;
    REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=0"));
    // Twice: a renderer's first frame sizes its structures from nothing.
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, every, &rig.error), rig.error);
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, every, &rig.error), rig.error);
    REQUIRE(tunables::apply_overrides("renderer.shadow.light_rays=1"));
    REQUIRE_MESSAGE(rig.renderer.capture(frame, channels, one, &rig.error), rig.error);
    const u32 capped = rig.renderer.stats().light_cap_pixels;
    MESSAGE(std::string(casts ? "both cast: " : "the stronger casts none: ")
            << capped << " pixels stopped at one ray");
    REQUIRE(one.light.size() == size_t{k_width} * k_height * 3);
    if (casts) {
      CHECK(capped > 0);
    } else {
      CHECK(capped == 0);
      CHECK(one.light == every.light);
    }
  }
}

// **A spot lamp** (R239; renderer.md, "A lamp that throws its light one way"): the globe of the
// floor's case pointed straight down with a cone of 20 and 35 degrees. Inside the outer cone the
// lamp's light (the frame with it less the frame without) is `brdf_reference.h`'s `direct` times
// its `spot_attenuation`, within the floor case's 2% and 0.002; past it, by a margin, the lamp adds
// not a bit to any value. Then 63 spots of short reach turned every way, drawn with the light grid
// and without it at every ray, at the cap's default and at three rays: the same bytes; and the lamp
// and a fire with `scene_lights` off (engine-view's `--no-lights`): the bytes of no lamp, none lit.
void spot_on_the_floor(ShadowMode shadows, const char* name) {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) ||
      !device.features().buffer_int64_atomics) {
    MESSAGE("skipped: no device with 64-bit buffer atomics: " << error);
    return;
  }
  const test::TempDir dir("renderer_spot_floor");
  std::string room;
  REQUIRE(write_room(dir, room));
  constexpr f64 k_degree = 3.14159265358979323846 / 180.0;
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "spot";
  lamp.position = WorldPos{static_cast<f64>(k_lamp_at.x), static_cast<f64>(k_lamp_at.y),
                           static_cast<f64>(k_lamp_at.z)};
  lamp.intensity = 4.0f;
  lamp.color = Vec3{1.25f, 0.95f, 0.7f};
  lamp.color = lamp.color * (1.0f / luminance(lamp.color));
  lamp.radius_m = k_globe_radius;
  lamp.direction = Vec3{0.0f, -1.0f, 0.0f};
  lamp.cos_inner = static_cast<f32>(std::cos(20.0 * k_degree));
  lamp.cos_outer = static_cast<f32>(std::cos(35.0 * k_degree));
  const Vec3 eye{1.5f, 7.0f, 3.0f};
  const Vec3 target{1.5f, 0.0f, 0.0f};
  const f32 fov_y = 60.0f * k_pi / 180.0f;
  FrameDesc frame;
  frame.camera.position =
      WorldPos{static_cast<f64>(eye.x), static_cast<f64>(eye.y), static_cast<f64>(eye.z)};
  frame.camera.target =
      WorldPos{static_cast<f64>(target.x), static_cast<f64>(target.y), static_cast<f64>(target.z)};
  frame.camera.fov_y = fov_y;
  frame.camera.znear = 0.05f;
  frame.world_time_s = 1.5;

  LampRig lit;
  if (!lit.build(device, room, shadows, &lamp)) {
    REQUIRE_MESSAGE(lit.error == "unavailable", lit.error);
    MESSAGE("skipped: " << std::string(name) << " is not available here");
    return;
  }
  LampRig dark;
  REQUIRE_MESSAGE(dark.build(device, room, shadows, nullptr), dark.error);
  CaptureChannels channels;
  channels.color = false;
  channels.light = true;
  CapturedFrame a, b;
  REQUIRE_MESSAGE(lit.renderer.capture(frame, channels, a, &lit.error), lit.error);
  REQUIRE_MESSAGE(dark.renderer.capture(frame, channels, b, &dark.error), dark.error);
  CHECK(lit.renderer.stats().lamp_lights == 1);
  REQUIRE(a.light.size() == size_t{k_width} * k_height * 3);
  REQUIRE(b.light.size() == a.light.size());

  const Vec3 f = normalize(target - eye);
  const Vec3 sv = normalize(cross(f, Vec3{0.0f, 1.0f, 0.0f}));
  const Vec3 uv = cross(sv, f);
  const f64 t = std::tan(0.5 * static_cast<f64>(fov_y));
  const f64 aspect = static_cast<f64>(k_width) / k_height;
  const brdf_ref::Dvec3 lamp_at = brdf_ref::dvec3(k_lamp_at);
  const brdf_ref::Dvec3 axis = brdf_ref::dvec3(lamp.direction);
  const f64 reach = static_cast<f64>(fire_light_reach(lamp.intensity));
  u32 inside = 0, banded = 0, outside = 0, moved_outside = 0;
  f64 worst = 0.0;
  for (u32 py = 0; py < k_height; ++py) {  // every pixel: the inner cone is a small disc
    for (u32 px = 0; px < k_width; ++px) {
      const f64 xn = (2.0 * (px + 0.5) / k_width - 1.0) * t * aspect;
      const f64 yn = (1.0 - 2.0 * (py + 0.5) / k_height) * t;
      const brdf_ref::Dvec3 d = brdf_ref::normalize(brdf_ref::dvec3(f) + brdf_ref::dvec3(sv) * xn +
                                                    brdf_ref::dvec3(uv) * yn);
      const brdf_ref::Dvec3 e = brdf_ref::dvec3(eye);
      {  // the globe seen from above, and a margin about it: not the floor
        f64 t0 = 0.0, t1 = 1e30;
        const f64 lo[3] = {lamp_at.x - 0.15, lamp_at.y - 0.15, lamp_at.z - 0.15};
        const f64 hi[3] = {lamp_at.x + 0.15, lamp_at.y + 0.15, lamp_at.z + 0.15};
        const f64 o[3] = {e.x, e.y, e.z}, dd[3] = {d.x, d.y, d.z};
        for (u32 k = 0; k < 3; ++k) {
          const f64 a0 = (lo[k] - o[k]) / dd[k], a1 = (hi[k] - o[k]) / dd[k];
          t0 = std::max(t0, std::min(a0, a1));
          t1 = std::min(t1, std::max(a0, a1));
        }
        if (t0 <= t1) continue;
      }
      const f64 ts = (static_cast<f64>(k_slab_y) - e.y) / d.y;  // the slab and a margin
      const f64 sx = e.x + d.x * ts, sz = e.z + d.z * ts;
      if (sx > static_cast<f64>(k_slab_x0) - 0.15 && sx < static_cast<f64>(k_slab_x1) + 0.15 &&
          std::fabs(sz) < static_cast<f64>(k_slab_z) + 0.15)
        continue;
      const f64 tf = -e.y / d.y;
      const brdf_ref::Dvec3 p{e.x + d.x * tf, 0.0, e.z + d.z * tf};
      if (std::fabs(p.x) > 5.5 || std::fabs(p.z) > 5.5) continue;
      const brdf_ref::Dvec3 to_light = lamp_at - p;
      const f64 d2 = brdf_ref::dot(to_light, to_light);
      const brdf_ref::Dvec3 from_light = brdf_ref::normalize(p - lamp_at);
      const f64 cos_axis = brdf_ref::dot(from_light, axis);
      const u32 i = (py * k_width + px) * 3;
      if (cos_axis < static_cast<f64>(lamp.cos_outer) - 0.01) {
        // Past the cone: the lamp adds nothing, to the bit.
        for (u32 ch = 0; ch < 3; ++ch)
          moved_outside += a.light[i + ch] != b.light[i + ch];
        ++outside;
        continue;
      }
      if (d2 >= reach * reach) continue;
      brdf_ref::Surface surface;
      surface.position = p;
      surface.normal = brdf_ref::Dvec3{0.0, 1.0, 0.0};
      surface.view = brdf_ref::normalize(e - p);
      surface.albedo = brdf_ref::splat(static_cast<f64>(k_albedo));
      surface.roughness = 1.0;
      const f64 cone = brdf_ref::spot_attenuation(
          from_light, axis, static_cast<f64>(lamp.cos_inner), static_cast<f64>(lamp.cos_outer));
      const brdf_ref::Dvec3 radiance =
          brdf_ref::dvec3(lamp.color) *
          (static_cast<f64>(lamp.intensity) * brdf_ref::distance_attenuation(d2, reach) * cone);
      const brdf_ref::Dvec3 expected =
          brdf_ref::direct(surface, brdf_ref::normalize(to_light), radiance);
      for (u32 ch = 0; ch < 3; ++ch) {
        const f64 got = static_cast<f64>(a.light[i + ch]) - static_cast<f64>(b.light[i + ch]);
        const f64 want = ch == 0 ? expected.x : (ch == 1 ? expected.y : expected.z);
        const f64 err = std::fabs(got - want) / (std::fabs(want) * 0.02 + 2e-3);
        worst = std::max(worst, err);
        if (err > 1.0) {
          MESSAGE("pixel " << px << "," << py << " (" << p.x << ", " << p.z << ") channel " << ch
                           << ": " << got << " against the reference's " << want);
        }
        CHECK(err <= 1.0);
      }
      (cos_axis >= static_cast<f64>(lamp.cos_inner) ? inside : banded) += 1;
    }
  }
  MESSAGE(std::string(name) << ": " << inside << " floor pixels inside the inner cone and "
                            << banded << " in its falloff held to the reference (worst at " << worst
                            << " of the allowance); " << outside << " past the outer cone, "
                            << moved_outside << " values moved there");
  CHECK(inside > 300);
  CHECK(banded > 600);
  CHECK(outside > 20000);
  CHECK(moved_outside == 0);

  // Spots of short reach turned every way, the light grid on and off, under the cap too.
  Vector<FireDesc> spots;
  for (u32 j = 0; j < 7; ++j) {
    for (u32 i = 0; i < 9; ++i) {
      FireDesc s = lamp;
      s.position = WorldPos{-5.0 + 1.25 * i, 0.4 + 0.15 * ((i + j) % 5), -4.5 + 1.5 * j};
      s.intensity = 0.4f + 0.05f * static_cast<f32>((i * 7 + j) % 9);
      s.reach_m = 1.0f + 0.25f * static_cast<f32>((i + 2 * j) % 6);
      s.radius_m = 0.0f;
      const Vec3 aim{0.7f * static_cast<f32>(static_cast<i32>(i % 3) - 1), -1.0f,
                     0.7f * static_cast<f32>(static_cast<i32>(j % 3) - 1)};
      s.direction = normalize(aim);
      s.cos_inner = static_cast<f32>(std::cos((10.0 + 5.0 * (i % 3)) * k_degree));
      s.cos_outer = static_cast<f32>(std::cos((30.0 + 12.0 * (j % 4)) * k_degree));
      spots.push_back(s);
    }
  }
  LampRig many;
  REQUIRE_MESSAGE(many.build(device, room, shadows, nullptr, std::span<const FireDesc>(spots)),
                  many.error);
  struct Restore {
    ~Restore() {
      (void)tunables::apply_overrides("renderer.lights.grid=true");
      (void)tunables::apply_overrides("renderer.shadow.light_rays=8");
    }
  } restore;
  u32 lit_values = 0;
  for (const char* rays : {"renderer.shadow.light_rays=0", "renderer.shadow.light_rays=8",
                           "renderer.shadow.light_rays=3"}) {
    CAPTURE(rays);
    REQUIRE(tunables::apply_overrides(rays));
    REQUIRE(tunables::apply_overrides("renderer.lights.grid=true"));
    CapturedFrame culled, whole;
    REQUIRE_MESSAGE(many.renderer.capture(frame, channels, culled, &many.error), many.error);
    const auto on = many.renderer.stats();
    REQUIRE(tunables::apply_overrides("renderer.lights.grid=false"));
    REQUIRE_MESSAGE(many.renderer.capture(frame, channels, whole, &many.error), many.error);
    const auto off = many.renderer.stats();
    u32 differ = 0;
    lit_values = 0;
    for (u32 i = 0; i < culled.light.size(); ++i) {
      differ += culled.light[i] != whole.light[i];
      lit_values += culled.light[i] != b.light[i];
    }
    MESSAGE(std::string(name) << ", " << std::string(rays) << ": " << differ
                              << " values differ with the grid off; " << on.light_grid_cells
                              << " cells, " << on.light_grid_refs << " set bits; capped pixels "
                              << on.light_cap_pixels << " on, " << off.light_cap_pixels << " off");
    CHECK(differ == 0);
    CHECK(on.light_cap_pixels == off.light_cap_pixels);
    CHECK(on.lamp_lights == 63);
    CHECK(on.light_grid_cells > 100);
    CHECK(off.light_grid_cells == 0);
  }
  CHECK(lit_values > b.light.size() / 16);  // the spots light the floor

  // `scene_lights` off: the lamp and a fire beside it light nothing, and the frame is no lamp's.
  FireDesc fire;
  fire.name = "fire";
  fire.position = WorldPos{-2.0, 0.0, 1.0};
  fire.intensity = 2.0f;
  LampRig off;
  REQUIRE_MESSAGE(
      off.build(device, room, shadows, &lamp, std::span<const FireDesc>(&fire, 1), false),
      off.error);
  CapturedFrame none;
  REQUIRE_MESSAGE(off.renderer.capture(frame, channels, none, &off.error), off.error);
  CHECK(off.renderer.stats().lamp_lights == 0);
  CHECK(off.renderer.stats().fire_lights == 0);
  // It still burns, for the medium: `Stats::fires` is the size of the list the frame passes are
  // handed (`FramePassContext::fires`). That the flame's pixels are the same bytes with the switch
  // off is volumetrics' to show: this module's tests link no medium (renderer.md, "Lamps").
  CHECK(off.renderer.stats().fires == 1);
  u32 moved = 0;
  for (u32 i = 0; i < none.light.size(); ++i)
    moved += none.light[i] != b.light[i];
  MESSAGE(std::string(name) << ": with scene_lights off " << moved
                            << " values differ from no lamp");
  CHECK(moved == 0);
}

}  // namespace

TEST_CASE("lamp: a lamp-lit floor is the model's, shadowed by a slab under traced shadows") {
  lamp_on_the_floor(ShadowMode::RayTraced, "--shadows rt");
}

TEST_CASE("lamp: a lamp-lit floor is the model's, unshadowed under the cascaded maps") {
  lamp_on_the_floor(ShadowMode::Cascaded, "--shadows csm");
}

// R464 (renderer.md, "A lamp that casts no shadow"). The traced case fails with `light_casts` left
// out of the resolve's walk (the slab's shadow comes back), the last with it left out of the cap's
// ranking; under the maps no ray goes toward a lamp, and that case holds the word to move nothing.
TEST_CASE("lamp: one that casts no shadow is the model with nothing removed, traced") {
  lamp_on_the_floor(ShadowMode::RayTraced, "--shadows rt, casting none", false);
}

TEST_CASE("lamp: one that casts no shadow is the lamp that casts, under the cascaded maps") {
  lamp_on_the_floor(ShadowMode::Cascaded, "--shadows csm, casting none", false);
}

TEST_CASE("lamp: one that casts no shadow takes none of a pixel's shadow rays") {
  unshadowed_takes_no_ray();
}

TEST_CASE("lamp: lights culled by reach draw the bytes of every light, under traced shadows") {
  lights_by_reach(ShadowMode::RayTraced, "--shadows rt");
}

TEST_CASE("lamp: lights culled by reach draw the bytes of every light, under the cascaded maps") {
  lights_by_reach(ShadowMode::Cascaded, "--shadows csm");
}

TEST_CASE(
    "lamp: the cap on the shadow rays a pixel traces holds the picture, under traced shadows") {
  shadow_ray_cap(ShadowMode::RayTraced, "--shadows rt");
}

TEST_CASE(
    "lamp: the cap on the shadow rays a pixel traces changes nothing under the cascaded maps") {
  shadow_ray_cap(ShadowMode::Cascaded, "--shadows csm");
}

TEST_CASE(
    "lamp: a spot lamp's cone is the model's, culled and capped alike, under traced shadows") {
  spot_on_the_floor(ShadowMode::RayTraced, "--shadows rt");
}

TEST_CASE("lamp: a spot lamp's cone is the model's, culled alike, under the cascaded maps") {
  spot_on_the_floor(ShadowMode::Cascaded, "--shadows csm");
}
