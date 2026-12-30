// Which lights of a sky reach what a frame shades (light_reach.h; docs/subsystems/renderer.md, "A
// sun that reaches nothing asks no ray"; roadmap R450).
//
// **Without a device**, the decision against the shaders' own answer. `sky_light_at` (sky.slang)
// gives a point no light where `sky_hits_ground` says the planet stands in the way; the cases ask
// that question in the shader's own float32 form and in the mirror's double
// (domain/gfx/tests/sky_reference.h), and hold the rule to it: over the earth provider's year, at
// every height, no light is dropped that either gives to any point under the top, and one that
// stands lower than the margin is. The same over planets no provider here has.
//
// **With one**, the pictures: a night drawn with the setting on is the bytes it is with it off,
// with the bounce off and on and under the cascaded maps, while the sun's shadow view says the
// sun's queries were left out. No run has seen these; every count they rest on is printed.
#include "masked_card_scene.h"
#include "sky_reference.h"
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/sky.h>
#include <domain/gfx/visibility_resolve.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/scene_gen/sky.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/light_reach.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/sky.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::renderer;
namespace sref = engine::sky_ref;

namespace {

constexpr const char* k_setting = "renderer.shadow.skip_unreaching";

// ---- the shaders' answer --------------------------------------------------------------------

// sky.slang's `sky_height_of` and `sky_hits_ground` in its own arithmetic, from a point's metres
// over y = 0: whether a light whose direction's y is `mu` is let through to it.
bool shader_gives(f32 bottom_km, f32 world_y, f32 mu) {
  const f32 h = std::max(world_y * 0.001f, gfx::k_sky_min_altitude_km);
  const f32 r = bottom_km + h;
  return !(mu < 0.0f && r * r * mu * mu >= h * (2.0f * bottom_km + h));
}

// The same in double, by the mirror's own functions.
bool mirror_gives(f32 bottom_km, f64 world_y, f32 mu) {
  const f64 bottom = static_cast<f64>(bottom_km);
  const f64 h = sref::height_of({0.0, world_y, 0.0});
  return !sref::hits_ground(bottom, bottom + h, h, static_cast<f64>(mu));
}

// Whether either gives the light to a point at any of a few heights from the ground to `top_m`. The
// top is the one that decides; the others are asked so that the rule does not rest on that.
bool any_gives(f32 bottom_km, f64 top_m, f32 mu) {
  for (const f64 share : {1.0, 0.999, 0.5, 0.0}) {
    const f64 y = top_m * share;
    if (shader_gives(bottom_km, static_cast<f32>(y), mu) || mirror_gives(bottom_km, y, mu))
      return true;
  }
  return false;
}

// Heights of a scene's top, metres: under the world's zero, at it, a town, hills, the highest
// ground there is, and the top of the earth's air.
constexpr f64 k_tops[] = {-400.0, 0.0, 9.0, 60.0, 800.0, 2500.0, 8900.0, 100000.0};

scene_gen::SkyProvider make_earth(const scene::Sky& entry) {
  scene_gen::SkyProvider provider;
  const scene_gen::SkyProviderDesc* desc = scene_gen::GeneratorRegistry::global().find_sky("earth");
  REQUIRE(desc != nullptr);
  std::string error;
  REQUIRE_MESSAGE(desc->make(entry, provider, &error), error);
  return provider;
}

struct Sweep {
  u32 asked = 0;
  u32 dropped = 0;
  u32 dropped_given = 0;  // the fault: dropped, and given to some point
  u32 kept_dark = 0;      // kept though nothing is given: the margin's
  f64 least_spare = 1e9;  // of the dropped, the least angle under the top's horizon, radians
};

// `mu` as the shaders read it: the y of the direction normalized in float32, as `frame_lighting`
// hands the sun over.
void ask(const scene_gen::Atmosphere& air, Vec3 towards, f32 radius, f32 illuminance, f64 top_m,
         Sweep& out) {
  const f32 mu = normalize(towards).y;
  const bool reaches = light_can_reach(air, mu, radius, illuminance, top_m);
  const bool given = illuminance != 0.0f && any_gives(air.bottom_radius_km, top_m, mu);
  ++out.asked;
  if (!reaches) {
    ++out.dropped;
    if (given) ++out.dropped_given;
    if (illuminance != 0.0f) {
      const f64 h = sref::height_of({0.0, top_m, 0.0});
      const f64 bottom = static_cast<f64>(air.bottom_radius_km);
      const f64 dip = std::acos(bottom / (bottom + h));
      out.least_spare = std::min(out.least_spare, -std::asin(static_cast<f64>(mu)) - dip);
    }
  } else if (!given) {
    ++out.kept_dark;
  }
}

}  // namespace

// ---- the decision, without a device ---------------------------------------------------------

TEST_CASE("light reach: no light the earth's sky gives to a point is dropped, at any hour") {
  // The equator, the desert's latitude, a mid one, past the arctic circle and the far south, at the
  // year's four corners, every five minutes of the day; the moon a different age in each.
  Sweep sun;
  Sweep moon;
  f32 age = 0.0f;
  for (const f32 latitude : {0.0f, 31.1f, 52.0f, 69.0f, -54.0f}) {
    for (const f32 day : {1.0f, 80.0f, 172.0f, 266.0f}) {
      scene::Sky entry;
      entry.latitude_deg = latitude;
      entry.day_of_year = day;
      entry.moon_age_days = age;
      age = age > 26.0f ? 0.5f : age + 2.9f;
      const scene_gen::SkyProvider provider = make_earth(entry);
      const scene_gen::Atmosphere& air = provider.atmosphere();
      for (u32 step = 0; step < 288; ++step) {
        scene_gen::SkyState state;
        provider.state(static_cast<f64>(step) * 300.0, state);
        for (const f64 top : k_tops) {
          ask(air, state.sun, state.sun_radius, state.sun_illuminance, top, sun);
          ask(air, state.moon, state.moon_radius, state.moon_illuminance, top, moon);
        }
      }
    }
  }
  for (const Sweep* s : {&sun, &moon}) {
    const std::string which = s == &sun ? "sun" : "moon";
    CAPTURE(which);
    MESSAGE(which << ": " << s->asked << " asked, " << s->dropped << " dropped, " << s->kept_dark
                  << " kept with nothing to give; the least drop stands " << s->least_spare
                  << " rad under the top's horizon");
    CHECK(s->asked == 5u * 4u * 288u * 8u);
    CHECK(s->dropped_given == 0);
    // A rule that never drops would pass the line above: a light is under the horizon near half of
    // all the hours there are, and the margin is a fraction of a degree of them.
    CHECK(s->dropped > s->asked / 4);
    CHECK(s->kept_dark < s->asked / 50);
    // And what it drops is under by the disc's radius at least (4.2 mrad: the moon's least).
    CHECK(s->least_spare > 4.2e-3);
  }
}

TEST_CASE("light reach: the limit is the highest point's horizon and the disc's radius under it") {
  // Swept in elevation and not in hours, on the earth, on a planet a tenth its size and on one ten
  // times it, with a disc as the sun's, none, and a wide one.
  for (const f32 bottom : {6360.0f, 636.0f, 63600.0f}) {
    scene_gen::Atmosphere air;
    air.bottom_radius_km = bottom;
    air.top_radius_km = bottom + 100.0f;
    for (const f32 disc : {4.65e-3f, 0.0f, 0.05f}) {
      for (const f64 top : k_tops) {
        CAPTURE(bottom);
        CAPTURE(disc);
        CAPTURE(top);
        u32 dropped_given = 0;
        u32 returned = 0;  // a higher light dropped after a lower one was kept
        bool reached = false;
        f64 limit = -2.0;  // the lowest elevation kept, radians
        for (i32 i = -15000; i <= 1000; ++i) {
          const f64 elevation = static_cast<f64>(i) * 1e-4;
          const f32 mu = static_cast<f32>(std::sin(elevation));
          const bool reaches = light_can_reach(air, mu, disc, 1.0f, top);
          if (!reaches && any_gives(bottom, top, mu)) ++dropped_given;
          if (!reaches && reached) ++returned;
          if (reaches && !reached) limit = elevation;
          reached = reached || reaches;
        }
        CHECK(dropped_given == 0);
        CHECK(returned == 0);
        REQUIRE(limit > -1.5);
        // The limit worked again from the page's formula, to the sweep's step.
        const f64 h = std::max(top, 1e3 * static_cast<f64>(gfx::k_sky_min_altitude_km)) * 1e-3 +
                      k_light_reach_slack_m * 1e-3;
        const f64 radius = static_cast<f64>(bottom);
        const f64 dip = std::acos(radius / (radius + h)) + static_cast<f64>(disc);
        CHECK(std::fabs(-limit - dip) < 1.5e-4);
      }
    }
  }
}

TEST_CASE("light reach: the margin is worth a hundred metres of height") {
  // What stands above the bounds a little — a wave, a tree's sway, a body's step — is still lit by
  // every light the rule drops: a point a hundred metres over the top is given none of them.
  const scene_gen::Atmosphere air{};
  const f32 discs[] = {4.57e-3f, 4.28e-3f};  // the least the sun's and the moon's are in a year
  for (const f32 disc : discs) {
    for (const f64 top : k_tops) {
      CAPTURE(disc);
      CAPTURE(top);
      const f64 lifted = std::max(top, 0.0) + 100.0;
      u32 given = 0;
      u32 dropped = 0;
      for (i32 i = -3000; i <= 0; ++i) {
        const f32 mu = static_cast<f32>(std::sin(static_cast<f64>(i) * 1e-4));
        if (light_can_reach(air, mu, disc, 1.0f, top)) continue;
        ++dropped;
        if (any_gives(air.bottom_radius_km, lifted, mu)) ++given;
      }
      CHECK(dropped > 0);
      CHECK(given == 0);
    }
  }
}

TEST_CASE("light reach: a light of no strength reaches nothing, and what is not known is kept") {
  const scene_gen::Atmosphere air{};
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  const f32 inf = std::numeric_limits<f32>::infinity();
  // Overhead, and of no strength: a new moon.
  CHECK_FALSE(light_can_reach(air, 1.0f, 4.5e-3f, 0.0f, 0.0));
  CHECK(light_can_reach(air, 1.0f, 4.5e-3f, 1.6e-6f, 0.0));
  // Straight down, which is dropped, and the same with each number in turn unknown.
  CHECK_FALSE(light_can_reach(air, -1.0f, 4.65e-3f, 1.0f, 0.0));
  CHECK(light_can_reach(air, nan, 4.65e-3f, 1.0f, 0.0));
  CHECK(light_can_reach(air, -1.0f, nan, 1.0f, 0.0));
  CHECK(light_can_reach(air, -1.0f, inf, 1.0f, 0.0));
  CHECK(light_can_reach(air, -1.0f, 4.65e-3f, 1.0f, static_cast<f64>(nan)));
  CHECK(light_can_reach(air, -1.0f, 4.65e-3f, 1.0f, static_cast<f64>(inf)));
  scene_gen::Atmosphere none;
  none.bottom_radius_km = 0.0f;
  CHECK(light_can_reach(none, -1.0f, 4.65e-3f, 1.0f, 0.0));
  // A disc that would reach past a quarter turn is never wholly hidden.
  CHECK(light_can_reach(air, -1.0f, 1.6f, 1.0f, 0.0));
}

TEST_CASE("light reach: the highest point is the bounds' or, where they may be passed, the air's") {
  scene_gen::Atmosphere air;
  air.bottom_radius_km = 1000.0f;
  air.top_radius_km = 1064.0f;
  SceneData scene;
  scene.center = WorldPos{5000.0, 300.0, -20.0};
  scene.radius = 120.0f;
  CHECK(shaded_top_m(scene, air, false, 0.0) == 420.0);
  // An eye over y = 0 changes nothing; one under it lifts every point by as much, which is how the
  // shaders read a height from the eye's.
  CHECK(shaded_top_m(scene, air, false, 2000.0) == 420.0);
  CHECK(shaded_top_m(scene, air, false, -50.0) == 470.0);
  // Whatever may stand past the load's bounds takes the air's top.
  CHECK(shaded_top_m(scene, air, true, 0.0) == 64000.0);
  scene.dynamic = true;
  CHECK(shaded_top_m(scene, air, false, 0.0) == 64000.0);
  scene.dynamic = false;
  scene.world.enabled = true;
  CHECK(shaded_top_m(scene, air, false, 0.0) == 64000.0);
  scene.world.enabled = false;
  scene.terrain.enabled = true;
  CHECK(shaded_top_m(scene, air, false, 0.0) == 64000.0);
  // And never less than bounds that stand higher still.
  scene.radius = 128000.0f;
  CHECK(shaded_top_m(scene, air, false, 0.0) == 128300.0);
}

TEST_CASE("light reach: leaving the sun out clears its two bits and nothing else") {
  gfx::ResolveParams block{};
  block.shadow_flags = gfx::k_shadow_sun | gfx::k_shadow_lights | gfx::k_shadow_cascades |
                       gfx::k_shadow_alpha_masks | gfx::k_shadow_hybrid;
  block.far_word = 0x1234u | gfx::k_far_word_sun;
  gfx::ResolveParams cleared{};
  // Byte for byte, padding and all: the comparison below is of bytes.
  std::memcpy(static_cast<void*>(&cleared), static_cast<const void*>(&block), sizeof(block));
  clear_sun_queries(cleared);
  CHECK(cleared.shadow_flags == (gfx::k_shadow_lights | gfx::k_shadow_cascades |
                                 gfx::k_shadow_alpha_masks | gfx::k_shadow_hybrid));
  CHECK(cleared.far_word == 0x1234u);
  cleared.shadow_flags = block.shadow_flags;
  cleared.far_word = block.far_word;
  CHECK(std::memcmp(static_cast<const void*>(&cleared), static_cast<const void*>(&block),
                    sizeof(block)) == 0);
}

namespace {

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

TEST_CASE("light reach: the setting is off, and a scene with no sky is untouched with it on") {
  tunables::Tunable* setting = tunables::find(k_setting);
  REQUIRE(setting != nullptr);
  CHECK(setting->is_default());
  CHECK_FALSE(skip_unreaching_tunable());
  // The stand-in's sun under its horizon, no provider made: nothing to ask, so nothing dropped. A
  // pass that was never created is what a scene without a sky has.
  const ScopedTunable on(k_setting, "true");
  CHECK(skip_unreaching_tunable());
  SkyPass sky;
  REQUIRE_FALSE(sky.active());
  GpuScene scene;
  gfx::ResolveParams block{};
  block.sun = Vec4{0.0f, -1.0f, 0.0f, 1.0f};
  block.shadow_flags = gfx::k_shadow_sun | gfx::k_shadow_lights;
  block.far_word = gfx::k_far_word_sun;
  drop_unreaching_sun(block, sky, FrameSky{}, scene, 0.0);
  CHECK(block.shadow_flags == (gfx::k_shadow_sun | gfx::k_shadow_lights));
  CHECK(block.far_word == gfx::k_far_word_sun);
}

// The bounce's pass reads either light's bit as "this frame traces" where it read the sun's alone
// (gi_update.slang, `k_gi_traced`; R523). The two readings are one on every block the renderer
// starts, whatever the shadows, so with the setting off the change draws nothing new; they part
// where the sun is taken out of a block that has the lights' bit, which the setting alone does.
TEST_CASE("light reach: no block has the lights' bit without the sun's until the sun is left out") {
  REQUIRE_FALSE(skip_unreaching_tunable());
  const auto sun_read = [](u32 flags) { return (flags & gfx::k_shadow_sun) != 0u; };
  const auto either_read = [](u32 flags) {
    return (flags & (gfx::k_shadow_sun | gfx::k_shadow_lights)) != 0u;
  };
  const u32 traced = traced_shadow_flags(true);
  // The values themselves, so that a function that set no bit at all would not pass.
  CHECK(traced == (gfx::k_shadow_sun | gfx::k_shadow_lights));
  CHECK(traced_shadow_flags(false) == 0u);
  CHECK(mapped_shadow_flags(false) == (gfx::k_shadow_sun | gfx::k_shadow_cascades));
  CHECK(mapped_shadow_flags(true) ==
        (gfx::k_shadow_sun | gfx::k_shadow_cascades | gfx::k_shadow_lights));
  struct Start {
    const char* name;
    u32 flags;
    bool parts;  // whether the readings differ once the sun is out: the lights' bit was there
  };
  const Start starts[] = {
      {"no shadows", traced_shadow_flags(false), false},
      {"rays", traced, true},
      {"rays near, maps far", traced | gfx::k_shadow_cascades | gfx::k_shadow_hybrid, true},
      {"the sun's maps", mapped_shadow_flags(false), false},
      {"maps that are a light's of the array", mapped_shadow_flags(true), true},
  };
  for (const Start& start : starts) {
    const std::string name = start.name;
    CAPTURE(name);
    CHECK(sun_read(start.flags) == either_read(start.flags));
    gfx::ResolveParams block{};
    block.shadow_flags = start.flags;
    clear_sun_queries(block);
    CHECK_FALSE(sun_read(block.shadow_flags));
    CHECK(either_read(block.shadow_flags) == start.parts);
  }
}

// ---- the pictures, on a device --------------------------------------------------------------

namespace {

constexpr u32 k_width = 192;
constexpr u32 k_height = 108;

struct Gpu {
  gfx::Device device;
  std::string why;
  bool ok = false;
  bool traces = false;
  Gpu() {
    std::string error;
    if (!device.create(renderer_test::device_options(), &error)) {
      why = "no Vulkan device: " + error;
      return;
    }
    if (!device.features().buffer_int64_atomics) {
      why = std::string(device.adapter().name) + " has no 64-bit buffer atomics";
      return;
    }
    ok = true;
    traces = device.features().cluster_acceleration_structure && device.features().ray_query;
  }
};

// The built-in hills: 20 m square, slopes to about 50 degrees, so a sun 20 degrees down still
// stands on the lit side of some of them and the resolve asks its ray. The bounds are the origin
// and 10 m, so the limit is 0.41 degrees under the horizon.
SceneDesc hills(bool moon) {
  scene::Sky entry;
  entry.latitude_deg = 31.1f;
  entry.day_of_year = 100.0f;
  entry.moon_age_days = 14.0f;
  entry.turbidity = 1.6f;
  entry.moon = moon;
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 65;
  desc.cache = false;
  desc.sky = entry;
  return desc;
}

// The first moment after noon, by steps of ten seconds, that the sun's direction's y is at most
// `below`; with `moon_up`, and the moon well over the horizon.
f64 moment_below(const scene::Sky& entry, f32 below, bool moon_up) {
  const scene_gen::SkyProvider provider = make_earth(entry);
  scene_gen::SkyState state;
  for (f64 t = 12.0 * 3600.0; t < 30.0 * 3600.0; t += 10.0) {
    provider.state(t, state);
    if (state.sun.y <= below && (!moon_up || state.moon.y > 0.2f)) return t;
  }
  REQUIRE_MESSAGE(false, "the sun never stands that low on this calendar");
  return 0.0;
}

struct Ask {
  ShadowMode shadows = ShadowMode::RayTraced;
  const char* gi = "off";
  bool moon = true;
  f64 time_s = 0.0;
  u32 frames = 1;
  // Stops over the sky's own exposure rule, which shows a night as dark as it looks: enough that
  // its codes are neither black nor white, where a difference could not be seen.
  f32 stops = 6.0f;
  const char* setting = "false";
  // A glTF of masked_card_scene.h's in place of the hills, square, from sun_region_tests.cpp's own
  // camera, which stands the ground the card covers in the frame's outer thirds.
  std::string card;
};

struct Shot {
  CapturedFrame picture;
  CapturedFrame shadow;  // the sun's shadow view of the same frame
  u32 gi_samples = 0;
};

// One picture and one shadow view, from a renderer of its own, so that no run reads what another
// left in the bounce's cache. Every light is traced: none takes the sun's answer in place of its
// own (`light_tolerance`), which is the one term of the picture the rule may move.
void draw(const gfx::Device& device, const Ask& wanted, Shot& out) {
  const ScopedTunable setting(k_setting, wanted.setting);
  const ScopedTunable gi("renderer.gi.mode", wanted.gi);
  const ScopedTunable tolerance("renderer.shadow.light_tolerance", "0");
  std::string error;
  SceneData data;
  SceneDesc desc = hills(wanted.moon);
  const bool card = !wanted.card.empty();
  if (card) desc.meshes[0] = wanted.card;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.shadows = wanted.shadows;
  settings.dither = false;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = card ? k_height : k_width;
  rd.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = WorldPos{0.0, 7.0, 13.0};
  frame.camera.target = WorldPos{0.0, 0.0, 0.0};
  frame.camera.fov_y = 0.9f;
  if (card) {
    frame.camera.position = WorldPos{-2.5, 4.0, -2.5};
    frame.camera.target = WorldPos{-0.4, 0.0, -0.4};
  }
  frame.camera.znear = 0.05f;
  frame.sky_time_s = wanted.time_s;
  frame.exposure.compensation_ev = wanted.stops;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  for (u32 f = 0; f < wanted.frames; ++f) {
    frame.frame_index = f;
    REQUIRE_MESSAGE(renderer.render_offscreen(frame, &error), error);
  }
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.picture, &error), error);
  out.gi_samples = renderer.stats().gi.samples;
  frame.view_mode = static_cast<u32>(gfx::ResolveMode::Shadow);
  ++frame.frame_index;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.shadow, &error), error);
}

template <typename T>
bool same(const Vector<T>& a, const Vector<T>& b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}

struct ShadowCount {
  u32 lit = 0;      // over the grey of a surface that faces away
  u32 blocked = 0;  // under it
  u32 away = 0;     // the grey itself
};

// The shadow view's covered pixels: half of white is the grey of a surface nothing is asked for.
// The maps answer a filtered fraction, so some of their penumbra counts as that grey too.
ShadowCount count_shadow(const CapturedFrame& shot) {
  ShadowCount out;
  for (u32 i = 0; i < shot.width * shot.height; ++i) {
    if (!(shot.depth[i] > 0.0f)) continue;
    const u32 v = shot.color[4 * i];
    if (v > 230u) {
      ++out.lit;
    } else if (v < 60u) {
      ++out.blocked;
    } else {
      ++out.away;
    }
  }
  return out;
}

// Off against on, at one moment: the same ids, depth and colour, and what the sun's shadow view
// says of each. `skipped`: the rule is to act there.
void check_pair(const Gpu& gpu, Ask wanted, bool skipped) {
  Shot off;
  Shot again;
  Shot on;
  wanted.setting = "false";
  draw(gpu.device, wanted, off);
  draw(gpu.device, wanted, again);
  wanted.setting = "true";
  draw(gpu.device, wanted, on);
  // Two runs with the setting off are the same bytes, or the comparison below says nothing.
  REQUIRE(same(off.picture.color, again.picture.color));
  CHECK(off.picture.covered > k_width * k_height / 4);
  CHECK(same(off.picture.ids, on.picture.ids));
  CHECK(same(off.picture.depth, on.picture.depth));
  CHECK(same(off.picture.color, on.picture.color));
  // A picture of black pixels, or of white ones, would pass the line above.
  u32 seen = 0;
  for (u32 i = 0; i < off.picture.width * off.picture.height; ++i) {
    const u32 green = off.picture.color[4 * i + 1];
    if (off.picture.depth[i] > 0.0f && green > 8u && green < 250u) ++seen;
  }
  const ShadowCount a = count_shadow(off.shadow);
  const ShadowCount b = count_shadow(on.shadow);
  MESSAGE(off.picture.covered << " covered, " << seen << " of them seen; the sun's view with the "
                              << "setting off " << a.lit << " lit, " << a.blocked << " blocked, "
                              << a.away << " facing away; on " << b.lit << ", " << b.blocked << ", "
                              << b.away << "; the bounce's samples " << off.gi_samples << " and "
                              << on.gi_samples);
  CHECK(seen > off.picture.covered / 2);
  if (skipped) {
    // Nothing is asked, which the view shows as nothing in the way: what was blocked is lit, and
    // with rays, which answer all or nothing, what faces away is what faced away.
    CHECK(a.lit < b.lit);
    CHECK(b.blocked == 0);
    CHECK(b.away <= a.away);
    if (wanted.shadows == ShadowMode::RayTraced) CHECK(b.away == a.away);
  } else {
    CHECK(a.blocked > 0);
    CHECK(same(off.shadow.color, on.shadow.color));
  }
  CHECK(off.gi_samples == on.gi_samples);
  if (std::string(wanted.gi) != "off") CHECK(on.gi_samples > 0);
}

}  // namespace

TEST_CASE("light reach: a night asks nothing of the sun and draws the same bytes") {
  Gpu gpu;
  if (!gpu.ok || !gpu.traces) {
    MESSAGE("skipped: " << (gpu.ok ? std::string("the device cannot trace") : gpu.why));
    return;
  }
  Ask wanted;
  wanted.time_s = moment_below(*hills(true).sky, -0.35f, true);
  check_pair(gpu, wanted, true);
}

TEST_CASE("light reach: the bounce still runs on a night whose sun asks nothing") {
  Gpu gpu;
  if (!gpu.ok || !gpu.traces) {
    MESSAGE("skipped: " << (gpu.ok ? std::string("the device cannot trace") : gpu.why));
    return;
  }
  Ask wanted;
  wanted.time_s = moment_below(*hills(true).sky, -0.35f, true);
  wanted.frames = 6;
  for (const char* mode : {"sky", "bounce"}) {
    const std::string name = mode;
    CAPTURE(name);
    wanted.gi = mode;
    check_pair(gpu, wanted, true);
  }
}

// The bounce's open-sky ray asks with both lights' bits and is the sun's ray from there on
// (`shadow_ray_blocked`, visibility_resolve.slang). What rests on that is the rule that takes the
// sun's casters as solid (R139): on a night with the setting on, the moon and the lamps ask with
// their own bit and the sun asks nothing, so that ray is the only one the rule can reach. Under a
// masked card the open sky then closes with the rule on; were the ray no longer the sun's, the
// rule would move nothing. With the bounce off there is no such ray, and nothing moves.
TEST_CASE("light reach: the bounce's open-sky ray is the sun's, whose casters may be solid") {
  Gpu gpu;
  if (!gpu.ok || !gpu.traces) {
    MESSAGE("skipped: " << (gpu.ok ? std::string("the device cannot trace") : gpu.why));
    return;
  }
  test::TempDir tmp{"light_reach"};
  const std::filesystem::path dir(tmp.path());
  REQUIRE(renderer_test::write_mask_image(dir));
  REQUIRE(renderer_test::write_card_scene(dir, "masked.gltf", "MASK"));
  // A micromap's own holes stay open under the rule (sun_region_tests.cpp), so the card has none.
  const ScopedTunable micromaps("renderer.shadow.micromaps", "false");
  Ask wanted;
  wanted.card = (dir / "masked.gltf").string();
  wanted.time_s = moment_below(*hills(true).sky, -0.35f, true);
  wanted.frames = 6;
  wanted.setting = "true";
  for (const char* mode : {"off", "sky"}) {
    const std::string name = mode;
    CAPTURE(name);
    wanted.gi = mode;
    Shot as_set;
    Shot again;
    Shot solid;
    draw(gpu.device, wanted, as_set);
    draw(gpu.device, wanted, again);
    {
      const ScopedTunable sides("renderer.shadow.solid_sides", "0");
      draw(gpu.device, wanted, solid);
    }
    // Two runs of one setting are the same bytes, or a difference says nothing of the rule.
    REQUIRE(same(as_set.picture.color, again.picture.color));
    CHECK(as_set.picture.covered > k_height * k_height / 4);
    CHECK(same(as_set.picture.ids, solid.picture.ids));
    u32 moved = 0;
    for (u32 i = 0; i < k_height * k_height; ++i) {
      if (std::memcmp(&as_set.picture.color[4 * i], &solid.picture.color[4 * i], 4) != 0) ++moved;
    }
    MESSAGE("the bounce " << name << ": " << moved << " of " << as_set.picture.covered
                          << " covered pixels moved with the sun's casters solid in the sides; "
                          << as_set.gi_samples << " samples");
    if (name == "off") {
      CHECK(moved == 0);
    } else {
      CHECK(as_set.gi_samples > 0);
      CHECK(moved > 0);
    }
  }
}

TEST_CASE("light reach: a sun a fifth of a degree down still asks its rays") {
  Gpu gpu;
  if (!gpu.ok || !gpu.traces) {
    MESSAGE("skipped: " << (gpu.ok ? std::string("the device cannot trace") : gpu.why));
    return;
  }
  Ask wanted;
  wanted.time_s = moment_below(*hills(true).sky, -0.0035f, false);
  wanted.stops = 0.0f;  // the sun is just gone and the rule's own exposure shows it
  check_pair(gpu, wanted, false);
}

TEST_CASE("light reach: the cascaded maps are not read for a sun that reaches nothing") {
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("skipped: " << gpu.why);
    return;
  }
  // No moon, so the maps are the sun's at night too.
  Ask wanted;
  wanted.shadows = ShadowMode::Cascaded;
  wanted.moon = false;
  wanted.time_s = moment_below(*hills(false).sky, -0.35f, false);
  check_pair(gpu, wanted, true);
}
