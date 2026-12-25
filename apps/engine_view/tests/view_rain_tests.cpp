// A scene's rain in engine-view (view_rain.h; docs/subsystems/precipitation.md, "What a scene
// without rain executes"), with no device: a scene that names none registers no frame pass, and one
// that names some is taken only while the tunable `precipitation.rain`, off by default, is on.

#include "../view_rain.h"

#include <core/json/json.h>
#include <core/json/json_value.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;

namespace {

renderer::SceneData under_a_sky(const char* precipitation) {
  renderer::SceneData data;
  scene::Sky sky;
  if (precipitation != nullptr) REQUIRE(parse_json(precipitation, sky.precipitation).ok);
  data.sky = sky;
  return data;
}

// Whether the scene's rain is taken, after which the passes the renderer holds are none: `start`
// is asked only where nothing was taken, since registering a pass needs a device.
bool taken(const renderer::SceneData& data) {
  view::ViewRain rain;
  std::string error;
  REQUIRE_MESSAGE(rain.take(data, &error), error);
  if (rain.taken()) return true;
  const gfx::Device device;
  renderer::SceneRenderer renderer;
  const u32 before = renderer.frame_pass_count();
  REQUIRE_MESSAGE(rain.start(device, renderer, &error), error);
  CHECK(renderer.frame_pass_count() == before);
  return false;
}

constexpr const char* k_heavy = R"({"rain": {"rate_mm_h": 10, "seed": 407}})";

}  // namespace

TEST_CASE("view rain: a scene that names no rain registers no frame pass") {
  tunables::Tunable* on = tunables::find("precipitation.rain");
  // On, so that what is held is the scene's word alone and not the switch's.
  if (on != nullptr) REQUIRE(on->set_from_text("true"));
  CHECK_FALSE(taken(renderer::SceneData{}));  // no sky at all
  CHECK_FALSE(taken(under_a_sky(nullptr)));
  CHECK_FALSE(taken(under_a_sky("{}")));
  CHECK_FALSE(taken(under_a_sky(R"({"rain": {"rate_mm_h": 0}})")));
  if (on != nullptr) on->reset();
}

TEST_CASE("view rain: a scene's rain is drawn only where the tunable is on, and it is off") {
  tunables::Tunable* on = tunables::find("precipitation.rain");
#if ENGINE_VIEW_PRECIPITATION
  REQUIRE(on != nullptr);
  on->reset();  // the default itself, whatever ran before
  std::string at_first;
  on->append_value(at_first);
  CHECK(at_first == "false");
  CHECK_FALSE(taken(under_a_sky(k_heavy)));
  REQUIRE(on->set_from_text("true"));
  CHECK(taken(under_a_sky(k_heavy)));
  on->reset();
#else
  // The capability is not in this build: the scene loads, and the build says it draws none.
  CHECK(on == nullptr);
  CHECK_FALSE(taken(under_a_sky(k_heavy)));
#endif
}
