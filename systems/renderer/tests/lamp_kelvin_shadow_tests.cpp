// A lamp's temperature and its word for casting no shadow (roadmap R464;
// docs/subsystems/renderer.md, "A lamp by its temperature" and "A lamp that casts no shadow"), with
// no device: the two fields read from a scene's lamp and a prop's, each refusal by its name, what
// the light array carries, a lamp that names neither being the light it was, and which pipelines
// are given the constant. What is drawn is held where the rigs are: the resolve in lamp_tests.cpp,
// a traced hit in hit_lamps_tests.cpp, the reference path tracer in reference_lamps_tests.cpp.

#include <core/math/world.h>
#include <domain/gfx/visibility_resolve.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>

#include <schemas/scene.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

f32 luminance(Vec3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

// A scene of `lamps` and `props`, each the inside of a JSON array.
std::string scene_text(const std::string& lamps, const std::string& props = {}) {
  return R"({"format":"engine.scene.v1","name":"lamps","terrain":{"size":17,"extent":16,"seed":1},)"
         R"("lamps":[)" +
         lamps + R"(],"props":[)" + props + "]}";
}

// The array's light for one lamp standing at its own position.
gfx::ResolveLight light_of(const FireDesc& desc) {
  const FrameFire lamp = burn_lamp(desc, desc.position, 1.0f);
  FrameLighting lighting;
  lighting.light_count = 0;
  REQUIRE(add_lamp_lights(std::span<const FrameFire>(&lamp, 1), WorldPos{0.0, 1.0, 0.0},
                          lighting) == 1);
  return lighting.lights[0];
}

bool same_bytes(const gfx::ResolveLight& a, const gfx::ResolveLight& b) {
  return std::memcmp(&a, &b, sizeof(a)) == 0;
}

u32 constant_of(const gfx::Specialization& spec, u32 id) {
  for (u32 i = 0; i < spec.count; ++i)
    if (spec.ids[i] == id) return spec.values[i];
  return ~0u;  // not given
}

FireDesc lamp_casting(bool casts) {
  FireDesc lamp;
  lamp.lamp = true;
  lamp.name = "lamp";
  lamp.position = WorldPos{0.0, 2.0, 0.0};
  lamp.intensity = 10.0f;
  lamp.shadow = casts;
  return lamp;
}

}  // namespace

TEST_CASE("lamp: a temperature is the lamp's chromaticity and leaves its intensity") {
  const test::TempDir tmp("renderer_lamp_kelvin");
  const std::string path = tmp.file("lamps.json");
  const std::string text = scene_text(
      R"({"name":"warm","position":[0,2,0],"color_k":2700,"intensity":35},)"
      R"({"name":"cool","position":[1,2,0],"color_k":6500,)"
      R"("direction":[0,-1,0],"outer_cone_deg":30},)"
      R"({"name":"low","position":[2,2,0],"color_k":1667},)"
      R"({"name":"high","position":[3,2,0],"color_k":25000},)"
      R"({"name":"none","position":[4,2,0]})",
      R"({"name":"lantern","mesh":"lantern.glb",)"
      R"("lamp":{"name":"globe","position":[0,0.4,0],"color_k":2200}})");
  REQUIRE(io::write_file(path, text) == io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.lamps.size() == 5);
  // The one formula, a fire's: the same bits.
  const FireDesc& warm = desc.lamps[0];
  CHECK(warm.color == blackbody_rgb(2700.0f));
  CHECK(luminance(warm.color) == doctest::Approx(1.0).epsilon(1e-5));
  CHECK(warm.color.x > warm.color.y);
  CHECK(warm.color.y > warm.color.z);
  CHECK(warm.intensity == 35.0f);  // candela still, whatever the temperature
  const FireDesc& cool = desc.lamps[1];
  CHECK(cool.color == blackbody_rgb(6500.0f));
  CHECK(cool.intensity == 40.0f);
  CHECK(cool.direction == Vec3{0.0f, -1.0f, 0.0f});  // beside a cone
  // Both ends are read, where the fit clamps nothing.
  CHECK(desc.lamps[2].color == blackbody_rgb(k_lamp_min_kelvin));
  CHECK(desc.lamps[3].color == blackbody_rgb(k_lamp_max_kelvin));
  CHECK(desc.lamps[3].color.z > desc.lamps[3].color.x);
  CHECK(desc.lamps[4].color == Vec3{1.0f, 1.0f, 1.0f});  // neither: white, as it was
  REQUIRE(desc.props.size() == 1);
  REQUIRE(desc.props[0].lamp.has_value());
  CHECK(desc.props[0].lamp->color == blackbody_rgb(2200.0f));
  // The light it reaches the array as.
  const gfx::ResolveLight light = light_of(warm);
  CHECK(light.color_intensity.xyz() == warm.color);
  CHECK(light.color_intensity.w == 35.0f);
}

TEST_CASE("lamp: a temperature out of range, not a number or beside a colour is refused by name") {
  const auto refusal = [](f32 kelvin, Vec3 color) {
    scene::Lamp lamp;
    lamp.position = WorldPos{0.0, 2.0, 0.0};
    lamp.color_k = kelvin;
    lamp.color = color;
    FireDesc out;
    std::string error;
    const bool read = read_lamp(lamp, out, &error);
    CHECK(read == error.empty());
    return error;
  };
  const Vec3 none{};
  CHECK(refusal(0.0f, none).empty());
  CHECK(refusal(1667.0f, none).empty());
  CHECK(refusal(25000.0f, none).empty());
  CHECK(refusal(0.0f, Vec3{1.0f, 0.8f, 0.6f}).empty());
  const std::string below = refusal(1666.0f, none);
  CHECK(below.find("color_k is below 1667") != std::string::npos);
  CHECK(refusal(-2700.0f, none) == below);
  const std::string above = refusal(25001.0f, none);
  CHECK(above.find("color_k is above 25000") != std::string::npos);
  const std::string not_a_number = refusal(std::numeric_limits<f32>::quiet_NaN(), none);
  CHECK(not_a_number.find("color_k is not a number") != std::string::npos);
  CHECK(refusal(std::numeric_limits<f32>::infinity(), none) == not_a_number);
  const std::string both = refusal(2700.0f, Vec3{0.0f, 0.0f, 0.5f});
  CHECK(both.find("color and color_k are both given") != std::string::npos);

  // Through a scene file: the lamp named, a scene's and a prop's.
  const test::TempDir tmp("renderer_lamp_kelvin_bad");
  const std::string path = tmp.file("bad.json");
  SceneDesc desc;
  std::string error;
  REQUIRE(io::write_file(path, scene_text(R"({"name":"x","position":[0,2,0],"color_k":900})")) ==
          io::Status::Ok);
  CHECK_FALSE(read_scene_file(path, desc, error));
  MESSAGE(error);
  CHECK(error.find("lamps 0 (\"x\")") != std::string::npos);
  CHECK(error.find("color_k is below 1667") != std::string::npos);
  REQUIRE(io::write_file(path, scene_text("", R"({"name":"lantern","mesh":"lantern.glb","lamp":)"
                                              R"({"name":"globe","position":[0,0.4,0],)"
                                              R"("color":[1,0.8,0.6],"color_k":2700}})")) ==
          io::Status::Ok);
  SceneDesc prop;
  CHECK_FALSE(read_scene_file(path, prop, error));
  MESSAGE(error);
  CHECK(error.find("lantern") != std::string::npos);
  CHECK(error.find("color and color_k are both given") != std::string::npos);
}

TEST_CASE("lamp: one that casts no shadow reaches the array so, and any other as it was") {
  const test::TempDir tmp("renderer_lamp_unshadowed");
  const std::string path = tmp.file("lamps.json");
  const std::string text = scene_text(
      R"({"name":"absent","position":[0,2,0],"radius_m":0.25},)"
      R"({"name":"said","position":[0,2,0],"radius_m":0.25,"shadow":true,"color_k":0},)"
      R"({"name":"fill","position":[0,2,0],"radius_m":0.25,"shadow":false},)"
      R"({"name":"spot","position":[0,2,0],"radius_m":0.25,"direction":[0,-1,0]},)"
      R"({"name":"spot fill","position":[0,2,0],"radius_m":0.25,)"
      R"("direction":[0,-1,0],"shadow":false})",
      R"({"name":"lantern","mesh":"lantern.glb",)"
      R"("lamp":{"name":"globe","position":[0,0.4,0],"shadow":false}})");
  REQUIRE(io::write_file(path, text) == io::Status::Ok);
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  REQUIRE(desc.lamps.size() == 5);
  CHECK(desc.lamps[0].shadow);
  CHECK(desc.lamps[1].shadow);
  CHECK_FALSE(desc.lamps[2].shadow);
  CHECK_FALSE(desc.lamps[4].shadow);
  // A lamp naming neither field is the light R86 wrote, to the byte; the defaults written out too.
  const gfx::ResolveLight absent = light_of(desc.lamps[0]);
  gfx::ResolveLight was{};
  was.position_radius = Vec4{Vec3{0.0f, 1.0f, 0.0f}, fire_light_reach(40.0f)};
  was.color_intensity = Vec4{Vec3{1.0f, 1.0f, 1.0f}, 40.0f};
  was.direction_type = Vec4{0.0f, 0.0f, 0.0f, gfx::k_light_point};
  was.spot = Vec4{0.0f, 0.0f, 0.25f, 0.0f};
  CHECK(same_bytes(absent, was));
  CHECK(same_bytes(light_of(desc.lamps[1]), was));
  // One that casts none differs in the radius's place alone, a point and a spot.
  gfx::ResolveLight fill = light_of(desc.lamps[2]);
  CHECK(fill.spot.z == gfx::k_light_unshadowed);
  fill.spot.z = 0.25f;
  CHECK(same_bytes(fill, was));
  gfx::ResolveLight spot_fill = light_of(desc.lamps[4]);
  CHECK(spot_fill.spot.z == gfx::k_light_unshadowed);
  spot_fill.spot.z = 0.25f;
  CHECK(same_bytes(spot_fill, light_of(desc.lamps[3])));
  // No radius a lamp may have is the word.
  CHECK(gfx::k_light_unshadowed < 0.0f);

  // A prop's, on every placed instance.
  REQUIRE(desc.props.size() == 1);
  REQUIRE(desc.props[0].lamp.has_value());
  CHECK_FALSE(desc.props[0].lamp->shadow);
  SceneData scene;
  scene.parts.resize(2);
  SceneProp lantern{"lantern", 1u};
  lantern.lamp = desc.props[0].lamp;
  scene.props.push_back(lantern);
  FireSet set;
  set.reset(scene);
  SceneInstance placed;
  placed.mesh = 1;
  set.place(std::span<const SceneInstance>(&placed, 1));
  Vector<FrameFire> burnt;
  set.burn_lamps(1.0f, burnt);
  REQUIRE(burnt.size() == 1);
  CHECK_FALSE(burnt[0].shadow);
}

TEST_CASE("lamp: only a scene that lights one casting no shadow gives a pipeline the constant") {
  // The renderer's reading of its loaded scene and the early compile's of the file, a scene's lamp
  // and a prop's: set only where such a lamp is lit, and in the resolve's key only where it traces.
  for (const bool on_a_prop : {false, true}) {
    for (const bool casts : {true, false}) {
      SceneDesc file;
      SceneData loaded;
      if (on_a_prop) {
        file.props.emplace_back();
        file.props.back().lamp = lamp_casting(casts);
        loaded.props.push_back(file.props.back());
      } else {
        file.lamps.push_back(lamp_casting(true));
        file.lamps.push_back(lamp_casting(casts));
        for (const FireDesc& lamp : file.lamps)
          loaded.lamps.push_back(lamp);
      }
      for (const bool scene_lights : {true, false}) {
        for (const bool shadows : {true, false}) {
          CAPTURE(on_a_prop);
          CAPTURE(casts);
          CAPTURE(scene_lights);
          CAPTURE(shadows);
          ResolvedSettings resolved;
          resolved.shadows = shadows;
          resolved.settings.scene_lights = scene_lights;
          CHECK(scene_light_bits(resolved, loaded).unshadowed == (scene_lights && !casts));
          CHECK(scene_light_bits(resolved, file).unshadowed == (scene_lights && !casts));
          const ResolveVariant variant =
              predict_resolve_variant(file, resolved, gfx::Format::R8G8B8A8Unorm);
          CHECK(variant.unshadowed == (scene_lights && !casts && shadows));
        }
      }
    }
  }

  const u32 id = gfx::k_spec_scene_unshadowed_lamps;
  for (const bool water : {false, true}) {
    CAPTURE(water);
    ScenePipelineFacts without;
    without.water = water;
    ScenePipelineFacts with = without;
    with.unshadowed_lamps = true;
    // The resolve that traces: one constant more, 1, and nothing else moved.
    const ResolvePipelineChoice off = resolve_pipeline_choice(without, true, 0);
    const ResolvePipelineChoice on = resolve_pipeline_choice(with, true, 0);
    CHECK(std::string(on.module) == off.module);
    CHECK(constant_of(off.specialization, id) == ~0u);
    CHECK(constant_of(on.specialization, id) == 1u);
    REQUIRE(on.specialization.count == off.specialization.count + 1u);
    for (u32 i = 0; i < off.specialization.count; ++i) {
      CHECK(constant_of(on.specialization, off.specialization.ids[i]) ==
            off.specialization.values[i]);
    }
    // Under the maps, or with no shadows, no ray goes toward a lamp: the pipeline it was.
    const ResolvePipelineChoice maps = resolve_pipeline_choice(with, false, 0);
    const ResolvePipelineChoice maps_off = resolve_pipeline_choice(without, false, 0);
    CHECK(maps.specialization.count == maps_off.specialization.count);
    CHECK(constant_of(maps.specialization, id) == ~0u);
    // The bounce's hits: with their lamps' bit alone.
    const u32 lamps = gfx::k_resolve_diagnose_hit_lamps;
    CHECK(constant_of(scene_gi_sample_specialization(without, lamps, 0), id) == ~0u);
    CHECK(constant_of(scene_gi_sample_specialization(with, lamps, 0), id) == 1u);
    CHECK(constant_of(scene_gi_sample_specialization(with, 0, 0), id) == ~0u);
  }
}
