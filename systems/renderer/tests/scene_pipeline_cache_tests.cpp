// A scene's pipeline list as the name of its cache file (roadmap R381; scene_pipeline_cache.h;
// gfx.md, "A file a list"). What must hold off any device: one description and one set of settings
// name one list however often they are asked; whatever keys a pipeline names another; and what a
// mesh file is called, or where it is, names nothing, since no mesh file has been opened when the
// name is wanted. On a device: a load names its own list's file, and a device that keeps one cache
// names none. The caches themselves are gfx's (`pipeline_cache_tests.cpp`, "pipeline cache by
// list: ..."). No key's value is written here: it moves with every shader, on purpose.

#include "test_device.h"

#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_pipeline_cache.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr gfx::Format k_target = gfx::Format::R8G8B8A8Unorm;

// The early compile's case's heightfield, with a material pack that is not there, so a checkout's
// own pack decides nothing.
SceneDesc plain_hills(const test::TempDir& tmp) {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  desc.materials = tmp.file("no-pack");
  return desc;
}

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

}  // namespace

TEST_CASE("renderer: a pipeline cache a list is off unless it is asked for") {
  const tunables::Tunable* tunable = tunables::find("renderer.pipelines.cache_by_list");
  REQUIRE(tunable != nullptr);
  REQUIRE(tunable->kind() == tunables::Kind::Bool);
  CHECK_FALSE(static_cast<const tunables::Bool*>(tunable)->default_value());
  CHECK_FALSE(gfx::DeviceOptions{}.pipeline_cache_by_list);
}

TEST_CASE("renderer: a scene's pipeline list is named by what keys its pipelines alone") {
  const test::TempDir tmp{"renderer_list_key"};
  REQUIRE(tmp.ok());
  const ResolvedSettings resolved{};
  const SceneDesc hills = plain_hills(tmp);
  const u64 key = scene_pipeline_list_key(hills, resolved, k_target);
  CHECK(key != 0);
  CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);

  // A mesh by another name, in another place, that does not exist: the same list.
  SceneDesc renamed = hills;
  renamed.meshes[0] = tmp.file("one.clusters");
  const u64 with_mesh = scene_pipeline_list_key(renamed, resolved, k_target);
  renamed.meshes[0] = tmp.file("elsewhere/two.clusters");
  CHECK(scene_pipeline_list_key(renamed, resolved, k_target) == with_mesh);
  // The grid's size and the detail setting key no pipeline.
  SceneDesc finer = hills;
  finer.heightfield_grid = 129;
  CHECK(scene_pipeline_list_key(finer, resolved, k_target) == key);

  // A sky adds its tables, and water is another resolve.
  SceneDesc skied = hills;
  skied.sky.emplace();
  const u64 with_sky = scene_pipeline_list_key(skied, resolved, k_target);
  CHECK(with_sky != key);
  SceneDesc lake = hills;
  lake.mesh_info.resize(lake.meshes.size());
  REQUIRE_FALSE(lake.mesh_info.empty());
  lake.mesh_info.back().water.emplace();
  const u64 with_water = scene_pipeline_list_key(lake, resolved, k_target);
  CHECK(with_water != key);
  CHECK(with_water != with_sky);

  // What the file says that a constant or a pass answers. A tint (R261) is another resolve.
  SceneDesc tinted = hills;
  tinted.tints.push_back(InstanceTint{0, 1});
  CHECK(scene_pipeline_list_key(tinted, resolved, k_target) != key);
  // So is a lamp that throws a picture (R459), beside the same lamp throwing none.
  REQUIRE(resolved.settings.scene_lights);
  SceneDesc lamped = hills;
  FireDesc projector;
  projector.lamp = true;
  projector.direction = Vec3{0.0f, -1.0f, 0.0f};
  lamped.lamps.push_back(projector);
  const u64 with_lamp = scene_pipeline_list_key(lamped, resolved, k_target);
  lamped.lamps.back().picture = 1u;
  CHECK(scene_pipeline_list_key(lamped, resolved, k_target) != with_lamp);
  // A surface the rain has wet (W408) is another resolve too, and takes both a wetness and a
  // material that is said to take it.
  SceneDesc rained = hills;
  rained.surface_wetness = 1.0f;
  CHECK(scene_pipeline_list_key(rained, resolved, k_target) == key);
  rained.mesh_info.resize(rained.meshes.size());
  REQUIRE_FALSE(rained.mesh_info.empty());
  rained.mesh_info[0].wetting.push_back(SceneMeshInfo::MaterialWetting{-1, 0.326f});
  CHECK(scene_pipeline_list_key(rained, resolved, k_target) != key);
  rained.surface_wetness = 0.0f;
  CHECK(scene_pipeline_list_key(rained, resolved, k_target) == key);
  // Standing water (W409) is another again, where a terrain is there to hold it; how much stands
  // and where is the map's, and keys nothing.
  SceneDesc puddled = hills;
  puddled.terrain.standing_water.emplace();
  puddled.terrain.standing_water->amount_mm = 5.0f;
  CHECK(scene_pipeline_list_key(puddled, resolved, k_target) == key);
  puddled.terrain.enabled = true;
  const u64 with_puddles = scene_pipeline_list_key(puddled, resolved, k_target);
  puddled.terrain.standing_water->amount_mm = 20.0f;
  CHECK(scene_pipeline_list_key(puddled, resolved, k_target) == with_puddles);
  puddled.terrain.standing_water.reset();
  CHECK(scene_pipeline_list_key(puddled, resolved, k_target) != with_puddles);
  // So is the ground's snow on things (W410), and where its line stands keys nothing.
  SceneDesc snowy = hills;
  snowy.terrain.enabled = true;
  snowy.terrain.materials.emplace();
  snowy.terrain.masks.emplace();
  snowy.terrain.masks->priors.emplace();
  const u64 bare = scene_pipeline_list_key(snowy, resolved, k_target);
  snowy.terrain.masks->priors->snow_on_things = true;
  const u64 with_snow = scene_pipeline_list_key(snowy, resolved, k_target);
  CHECK(with_snow != bare);
  snowy.terrain.masks->priors->snowline_m = 500.0f;
  CHECK(scene_pipeline_list_key(snowy, resolved, k_target) == with_snow);
  // So is a decal (R467), whichever it is: the constant says only where the scene's are.
  SceneDesc painted = hills;
  painted.decals.push_back(DecalDesc{});
  const u64 with_decal = scene_pipeline_list_key(painted, resolved, k_target);
  CHECK(with_decal != key);
  painted.decals.push_back(DecalDesc{});
  CHECK(scene_pipeline_list_key(painted, resolved, k_target) == with_decal);
  // So is a detail map (R468), with its switch on at the load: off, what the file lays names nothing.
  {
    SceneDesc detailed = hills;
    detailed.mesh_info.resize(detailed.meshes.size());
    REQUIRE_FALSE(detailed.mesh_info.empty());
    detailed.mesh_info.back().detail.push_back(MaterialDetail{});
    CHECK(scene_pipeline_list_key(detailed, resolved, k_target) == key);
    const ScopedTunable detail("renderer.material.detail_map", "true");
    CHECK(scene_pipeline_list_key(detailed, resolved, k_target) != key);
    CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);
  }
  // Whitecaps (W133) are water's: the switch names nothing on dry ground.
  {
    const ScopedTunable caps("renderer.water.whitecaps", "true");
    CHECK(scene_pipeline_list_key(lake, resolved, k_target) != with_water);
    CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);
  }
  CHECK(scene_pipeline_list_key(lake, resolved, k_target) == with_water);
  // A live grid body's fitted levels (W241) bring three passes over the same grid without them,
  // and a body the grid's own test refuses is not live and brings none.
  SceneDesc live = lake;
  SceneWater& body = *live.mesh_info.back().water;
  body.body.shape.grid.emplace();
  body.body.shape.grid->nx = 64;
  body.body.shape.grid->nz = 64;
  body.body.shape.grid->cell_m = 0.5f;
  const u64 finest = scene_pipeline_list_key(live, resolved, k_target);
  body.live_levels = true;
  CHECK(scene_pipeline_list_key(live, resolved, k_target) != finest);
  body.body.shape.grid->nx = 1;
  CHECK(scene_pipeline_list_key(live, resolved, k_target) == with_water);

  // The settings that pick modules, and the format every colour attachment is made for.
  ResolvedSettings traced = resolved;
  traced.shadows = !traced.shadows;
  CHECK(scene_pipeline_list_key(hills, traced, k_target) != key);
  CHECK(scene_pipeline_list_key(hills, resolved, gfx::Format::B8G8R8A8Unorm) != key);
  // A lamp that casts no shadow (R464) is a constant of the resolve that traces, and of no other.
  SceneDesc lamplit = hills;
  FireDesc lamp;
  lamp.lamp = true;
  lamp.intensity = 10.0f;
  lamplit.lamps.push_back(lamp);
  SceneDesc filled = lamplit;
  filled.lamps[0].shadow = false;
  CHECK(scene_pipeline_list_key(filled, traced, k_target) !=
        scene_pipeline_list_key(lamplit, traced, k_target));
  CHECK(scene_pipeline_list_key(filled, resolved, k_target) ==
        scene_pipeline_list_key(lamplit, resolved, k_target));

  // T477: two switches the description carries. The highlight's (R458) is a constant of every
  // resolve pipeline, so it names another list over any scene, and each of its two choices its own
  // (R539).
  {
    const ScopedTunable highlight("renderer.ambient.highlight", "along_lobe");
    const u64 along = scene_pipeline_list_key(hills, resolved, k_target);
    CHECK(along != key);
    const ScopedTunable horizon("renderer.ambient.highlight", "horizon");
    const u64 by_horizon = scene_pipeline_list_key(hills, resolved, k_target);
    CHECK(by_horizon != key);
    CHECK(by_horizon != along);
  }
  CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);
  // The water's walk through the depth (R462) is another module and a constant where there is water
  // and the resolve traces nothing, and nothing anywhere else.
  REQUIRE_FALSE(resolved.shadows);
  const u64 with_traced_water = scene_pipeline_list_key(lake, traced, k_target);
  CHECK(with_traced_water != with_water);
  {
    const ScopedTunable march("renderer.water.march_steps", "16");
    const u64 marched = scene_pipeline_list_key(lake, resolved, k_target);
    CHECK(marched != with_water);
    // Its value is in the constant, so another count of steps is another compile and another list;
    // this is the constant alone, since both counts take the one module.
    const ScopedTunable longer("renderer.water.march_steps", "24");
    CHECK(scene_pipeline_list_key(lake, resolved, k_target) != marched);
    CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);
    CHECK(scene_pipeline_list_key(lake, traced, k_target) == with_traced_water);
  }
  CHECK(scene_pipeline_list_key(lake, resolved, k_target) == with_water);
  // A clear coat (R469) is a mesh file's to state, and none has been opened when the list is named:
  // its switch names nothing, and a scene that does hold one keeps its pipelines in this file.
  {
    const ScopedTunable coat("renderer.material.clear_coat", "1");
    CHECK(scene_pipeline_list_key(hills, resolved, k_target) == key);
  }
}

TEST_CASE("renderer: a load names its own list's cache file, and none on a device that keeps one") {
  const test::TempDir tmp{"renderer_list_file"};
  REQUIRE(tmp.ok());
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  const SceneDesc hills = plain_hills(tmp);
  SceneDesc skied = hills;
  skied.sky.emplace();
  const RenderSettings settings;
  gfx::DeviceOptions options = renderer_test::device_options();
  options.pipeline_cache_dir = tmp.file("pipeline-cache");
  std::string error;
  {
    gfx::Device one;
    if (!one.create(options, &error)) {
      MESSAGE("skipped: device unavailable: " << error);
      return;
    }
    const std::string path = one.pipeline_cache().path;
    CHECK(scene_pipeline_list_for(one, hills, settings, k_target) == 0);
    CHECK(open_scene_pipeline_list(one, hills, settings, k_target) == 0);
    CHECK(one.pipeline_cache().path == path);
  }
  options.pipeline_cache_by_list = true;
  gfx::Device device;
  REQUIRE_MESSAGE(device.create(options, &error), error);
  CHECK(device.pipeline_cache().path.empty());  // no file before a list is named
  const auto file_of = [](u64 key) {
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.bin", static_cast<unsigned long long>(key));
    return std::string(name);
  };
  const u64 first = open_scene_pipeline_list(device, hills, settings, k_target);
  REQUIRE(first != 0);
  const std::string first_path = device.pipeline_cache().path;
  CHECK_MESSAGE(first_path.ends_with(file_of(first)), first_path);
  const u64 second = open_scene_pipeline_list(device, skied, settings, k_target);
  CHECK(second != first);
  const std::string second_path = device.pipeline_cache().path;
  CHECK_MESSAGE(second_path.ends_with(file_of(second)), second_path);
  CHECK(open_scene_pipeline_list(device, hills, settings, k_target) == first);
  CHECK(device.pipeline_cache().path == first_path);
}
