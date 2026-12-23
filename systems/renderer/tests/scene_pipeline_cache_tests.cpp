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

  // The settings that pick modules, and the format every colour attachment is made for.
  ResolvedSettings traced = resolved;
  traced.shadows = !traced.shadows;
  CHECK(scene_pipeline_list_key(hills, traced, k_target) != key);
  CHECK(scene_pipeline_list_key(hills, resolved, gfx::Format::B8G8R8A8Unorm) != key);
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
