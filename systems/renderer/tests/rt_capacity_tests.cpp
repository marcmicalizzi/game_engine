// The ray tracing chain sized by the frame (docs/subsystems/renderer.md, "The ray tracing chain's
// memory"). Three things hold it:
//
// - the capacity policy's arithmetic, on the CPU: it grows ahead of the demand, shrinks only after
//   a whole window of wall time has peaked below half of what it holds, rounds to its step, and
//   never passes its limit; and since R116 a growth goes back to the largest capacity of the last
//   minute and a shrink keeps half of it, so a view that returns regrows once;
// - a renderer whose chain shrinks to its frames and grows back **draws exactly what a renderer
//   whose chain holds the whole scene draws**, colour and ids, frame after frame, while the camera
//   moves between a cut that wants little and one that wants much — on the mesh path with traced
//   shadows and on the ray path, where a structure the chain did not build would be a hole;
// - past the budget, a frame drops whole instances' structures and says so, and what that costs is
//   shadows: the surfaces are the same surfaces, and no pixel is shadowed that the full chain left
//   lit;
// - the chain's **index space** — the geometry indices it names, the scene's pairs times the views,
//   three times that with the shadow casters — is bounded by the device and not by the budget, and
//   a scene past it starts anyway, with the casters dropped first and the chain second (the
//   settings resolution, on the CPU against a made-up limit).
//
// The scene is the procedural heightfield as a grid of instances, so it needs no content. The GPU
// cases skip on a device without cluster acceleration structures and ray queries.
#include "test_device.h"

#include <core/json/json.h>
#include <core/log/log.h>
#include <core/schema/json_reflect.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_cache_growth.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/rt_memory_sample.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_width = 320;
constexpr u32 k_height = 240;

// A tunable set for the length of a scope, and put back after it: the policy reads
// `renderer.rt.*` once, when a renderer is created, and the other cases in the binary must see
// the defaults.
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
};

SceneDesc terrain_grid() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 129;
  desc.grid_instances = 3;  // nine instances, so there is something to drop whole
  desc.cache = false;
  return desc;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  // `reversed`: the same placements listed last first, each instance's pairs moved with it (R174).
  bool build(const gfx::Device& device, const RenderSettings& settings, std::string& error,
             const SceneDesc& desc_in = terrain_grid(), bool reversed = false) {
    if (!load_scene(desc_in, data, error)) return false;
    if (reversed) {
      std::reverse(data.instances.begin(), data.instances.end());
      std::reverse(data.instance_joints.begin(), data.instance_joints.end());
      u32 first = 0;
      for (gfx::InstanceDesc& instance : data.instances) {
        instance.first_pair = first;
        first += data.parts[instance.mesh].cluster_count;
      }
      if (first != data.pair_count) {
        error = "the reversed instances do not cover the scene's pairs";
        return false;
      }
    }
    resolve_settings(settings, device.features(), &data, resolved);
    if (!resolved.rt_chain) {
      error = "the settings resolved to no ray tracing chain";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc desc;
    desc.width = k_width;
    desc.height = k_height;
    return renderer.create(device, scene, resolved, desc, &error);
  }
  ~Rig() {
    renderer.destroy();
    scene.destroy();
  }
};

bool traces(const gfx::Device& device) {
  return device.features().cluster_acceleration_structure && device.features().ray_query;
}

FrameDesc frame_at(const SceneData& data, f32 distance, u64 index, u32 view_mode = ~u32{0}) {
  FrameDesc frame;
  frame.camera = orbit_camera(data.center, data.radius, distance, 0);
  frame.frame_index = index;
  frame.view_mode = view_mode;
  return frame;
}

// The budget case's body, in a function of its own so that its scenes and renderers are gone
// before the device they were made on.
void run_starved(const gfx::Device& device);

}  // namespace

TEST_CASE("rt index space: compact casters share the drawn bound without refusing the chain") {
  CHECK(rt_max_geometry_index(1000, 1, false) == 999);
  CHECK(rt_max_geometry_index(1000, 3, true) == 2999);
  CHECK(rt_max_geometry_index(0, 3, true) == 0);
  CHECK(rt_max_geometry_index(3699274, 3, true) == 11097821);
  CHECK(rt_max_geometry_index(0xffffffffu, 3, true) == u64{3} * 0xffffffffu - 1);
  // The pair count is a u64 all the way in (`PairAccount::frame_pairs()` is one): a count past
  // 2^32 must not wrap to a small bound. The layout holds it to k_max_pairs, so this is the guard.
  CHECK(rt_max_geometry_index(u64{1} << 32, 3, true) == (u64{3} << 32) - 1);
  CHECK(rt_max_geometry_index(u64{k_max_pairs}, 3, true) == u64{3} * k_max_pairs - 1);
  gfx::DeviceFeatures features;
  features.mesh_shader = features.buffer_int64_atomics = true;
  features.acceleration_structure = features.cluster_acceleration_structure = features.ray_query =
      true;
  SceneData scene;
  scene.pair_count = 1000;
  PairAccount account;
  account.prefix_pairs = 1000;
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.views = ViewLayout::Surround3;
  ResolvedSettings resolved;
  features.cluster_max_geometry_index = 2999;
  resolve_settings(settings, features, &scene, resolved, &account);
  CHECK(resolved.casters);
  features.cluster_max_geometry_index = 2998;
  resolve_settings(settings, features, &scene, resolved, &account);
  CHECK_FALSE(resolved.casters);
  CHECK(resolved.caster_index_fallback);
  CHECK(resolved.shadows);
  CHECK(resolved.rt_chain);
  CHECK(check_availability(resolved, features) == RenderAvailability::Ok);
  settings.raster = RasterMode::RayTrace;
  resolve_settings(settings, features, &scene, resolved, &account);
  CHECK(resolved.ray_path);
  CHECK(resolved.shadows);
  settings.views = ViewLayout::Single;
  resolve_settings(settings, features, &scene, resolved, &account);
  CHECK(resolved.casters);
  settings.views = ViewLayout::Surround3;
  resolve_settings(settings, features, &scene, resolved);
  CHECK(resolved.casters);  // provisional resolution defers admission until terrain is known
}
TEST_CASE("rt reporting: final scene settings and typed creation differences under a tiny budget") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("cluster ray tracing unavailable: " << error);
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  RenderSettings settings;
  settings.shadows = ShadowMode::RayTraced;
  settings.rt_budget_mib = 1;
  // Lower only this device object's advertised limit, as the CPU case does, so a small scene
  // exercises the real GpuScene admission fallback. Every build remains below the real device
  // limit; no large visibility buffers or driver mock are needed. Restore it before teardown.
  struct IndexLimit {
    gfx::DeviceFeatures& features;
    u32 previous;
    explicit IndexLimit(gfx::Device& dev, u32 limit)
        : features(const_cast<gfx::DeviceFeatures&>(dev.features())),
          previous(features.cluster_max_geometry_index) {
      features.cluster_max_geometry_index = limit;
    }
    ~IndexLimit() { features.cluster_max_geometry_index = previous; }
  } index_limit(device, data.pair_count - 2);
  ResolvedSettings requested;
  resolve_settings(settings, device.features(), &data, requested);
  REQUIRE(requested.casters);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, requested, &error), error);
  CHECK_FALSE(scene.resolved().casters);
  REQUIRE(scene.resolved().caster_index_fallback);
  // Check the other creation-difference fields on the same line as the actual admission change.
  requested.ray_path = !scene.resolved().ray_path;
  requested.rt_chain = !scene.resolved().rt_chain;
  requested.static_forms = !scene.resolved().static_forms;
  requested.caster_index_fallback = !scene.resolved().caster_index_fallback;
  struct CaptureLog {
    log::RingSink sink{512};
    CaptureLog() { log::add_sink(&sink); }
    ~CaptureLog() { log::remove_sink(&sink); }
  } capture;
  SceneRenderer renderer;
  SceneRenderer::Desc desc;
  desc.width = k_width;
  desc.height = k_height;
  REQUIRE_MESSAGE(renderer.create(device, scene, requested, desc, &error), error);
  u32 lines = 0;
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.message != "scene settings resolved") return;
    ++lines;
    CHECK(entry.level == log::Level::Info);
    REQUIRE(entry.fields.size() == 11);
    CHECK(entry.fields[0].kind == log::Field::Kind::String);
    CHECK(entry.fields[0].string() == "the pair account");
    const bool expected[] = {true,
                             false,
                             requested.ray_path,
                             scene.resolved().ray_path,
                             requested.rt_chain,
                             scene.resolved().rt_chain,
                             requested.static_forms,
                             scene.resolved().static_forms,
                             requested.caster_index_fallback,
                             scene.resolved().caster_index_fallback};
    const char* keys[] = {"requested_casters",
                          "resolved_casters",
                          "requested_ray_path",
                          "resolved_ray_path",
                          "requested_rt_chain",
                          "resolved_rt_chain",
                          "requested_static_forms",
                          "resolved_static_forms",
                          "requested_caster_index_fallback",
                          "resolved_caster_index_fallback"};
    for (u32 i = 0; i < 10; ++i) {
      bool found = false;
      for (const log::Field& field : entry.fields) {
        if (field.key != keys[i]) continue;
        found = true;
        CHECK(field.kind == log::Field::Kind::Bool);
        CHECK(field.value.b == expected[i]);
      }
      CHECK(found);
    }
  });
  CHECK(lines == 1);
  CHECK(renderer.stats().rt.caster_index_fallbacks == 1);
  CHECK(renderer.stats().rt.geometry_index_max == scene.rt_capacity() - 1);
  CHECK(renderer.stats().rt.geometry_index_required == data.pair_count - 1);
  CHECK(renderer.stats().rt.geometry_index_limit == device.features().cluster_max_geometry_index);
  scene::FlythroughRt report;
  summarize_rt(renderer.stats().rt, report);
  CHECK(report.geometry_index_need == report.geometry_index_max);
  CHECK(report.geometry_index_required == data.pair_count - 1);
  renderer.reset_stats();
  CHECK(renderer.stats().rt.caster_index_fallbacks == 1);
  renderer.destroy();
  capture.sink.clear();
  REQUIRE_MESSAGE(renderer.create(device, scene, scene.resolved(), desc, &error), error);
  capture.sink.for_each(0, [&](const log::RingSink::Entry& entry) {
    CHECK(entry.message != "scene settings resolved");
  });
}
TEST_CASE("rt capacity: grows ahead, shrinks late, steps, and stops at the limit") {
  RtCapacityConfig config;
  config.limit = 100000;
  config.step = 4096;
  config.headroom_pct = 25;
  config.shrink_frames = 8;
  // R107's arithmetic alone: a window of frames with no seconds to it, and neither the peak's
  // memory nor the floor (R116; the cases below hold those).
  config.shrink_seconds = 0.0;
  config.peak_seconds = 0.0;
  config.peak_frames = 0;
  config.floor_pct = 0;
  RtCapacity policy;
  f64 t = 0.0;
  policy.reset(config, 65536, t);
  CHECK(policy.capacity() == 65536);
  CHECK(policy.target(1000) == 4096);     // 1,250 rounds up to one step
  CHECK(policy.target(4000) == 8192);     // 5,000 rounds up to two
  CHECK(policy.target(90000) == 100000);  // clamped to the limit

  // A window of frames that want little: nothing moves until the window is whole.
  for (u32 f = 0; f < 7; ++f)
    CHECK(policy.observe(1000, t += 1.0) == 65536);
  const u32 shrunk = policy.observe(1000, t += 1.0);
  CHECK(shrunk == 4096);
  policy.resized(shrunk, t);

  // Into the headroom but not past half of it: no growth. Past half of it: growth, to the demand
  // plus the whole headroom, in steps.
  CHECK(policy.observe(3600, t += 1.0) == 4096);     // 3,600 + 12.5% = 4,050 still fits
  const u32 grown = policy.observe(3700, t += 1.0);  // 4,162.5 does not
  CHECK(grown == 8192);
  policy.resized(grown, t);

  // A demand that swings between two cuts settles on the larger: the window's peak is what a
  // shrink is judged by, and 3,300 with its headroom still rounds up to the 8,192 it holds.
  for (u32 f = 0; f < 32; ++f)
    CHECK(policy.observe(f % 2 == 0 ? 500u : 3300u, t += 1.0) == 8192);

  // Past the limit there is nothing to grow into: the capacity stops there and stays.
  const u32 limited = policy.observe(250000, t += 1.0);
  CHECK(limited == 100000);
  policy.resized(limited, t);
  CHECK(policy.observe(250000, t += 1.0) == 100000);
  CHECK(policy.capacity() == 100000);
}

// R116's rules, from the owner's v25 walk (docs/experiments/rt-capacity-2026-11-02.md): the
// defaults, a limit of the RTX 5090's budget, and frames at 60 a second unless a case says.
namespace {

RtCapacityConfig v25_config() {
  RtCapacityConfig config;
  config.limit = 336348;
  return config;
}

// Feeds `frames` frames of `wanted`, `dt` seconds apart, from `t`, and resizes on every answer the
// way the renderer does; counts the growths and shrinks.
struct Driven {
  RtCapacity policy;
  f64 t = 0.0;
  u32 grows = 0;
  u32 shrinks = 0;
  u32 least = ~u32{0};
  void run(u32 wanted, u32 frames, f64 dt = 1.0 / 60.0) {
    for (u32 f = 0; f < frames; ++f) {
      t += dt;
      const u32 before = policy.capacity();
      const u32 next = policy.observe(wanted, t);
      if (next != before) {
        grows += next > before ? 1u : 0u;
        shrinks += next < before ? 1u : 0u;
        // A shrink never takes away what the frame that asked for it built, with half the headroom.
        if (next < before) CHECK(u64{next} * 200 >= u64{wanted} * 225);
        policy.resized(next, t);
      }
      least = std::min(least, policy.capacity());
    }
  }
};

}  // namespace

TEST_CASE("rt capacity: a demand that falls to a tenth and returns regrows once, to the peak") {
  Driven drive;
  drive.policy.reset(v25_config(), 65536, 0.0);
  // The forest: one growth, to 200,000 and its headroom.
  drive.run(200000, 30 * 60);
  const u32 forest = drive.policy.capacity();
  CHECK(forest == 253952);  // 250,000 rounded up to the step
  CHECK(drive.grows == 1);

  // A second at a tenth of it — a glance at the sky — frees nothing: the window is ten seconds.
  drive.run(20000, 60);
  drive.run(200000, 60);
  CHECK(drive.shrinks == 0);
  CHECK(drive.grows == 1);
  CHECK(drive.policy.capacity() == forest);

  // Twenty-five seconds at a tenth — a look at the sea — holds a whole window: one shrink, to the
  // floor.
  drive.run(20000, 25 * 60);
  CHECK(drive.shrinks == 1);
  CHECK(drive.policy.capacity() == 126976);  // half the forest's, rounded up to the step
  CHECK(drive.policy.capacity() == drive.policy.floor(drive.t));

  // And back: the demand climbs faster than the headroom (the walk's 47,773 → 58,308 → 205,282),
  // which grew in a staircase of resizes; now the first growth goes straight to the peak.
  const u32 grows = drive.grows;
  for (const u32 wanted : {40000u, 60000u, 120000u, 200000u, 210000u})
    drive.run(wanted, 1);
  drive.run(200000, 60);
  CHECK(drive.grows == grows + 1);
  CHECK(drive.policy.capacity() == forest);
}

TEST_CASE("rt capacity: a window of fast frames does not shrink") {
  // A streamed world's load draws frames that want little as fast as it can; 240 of them were a
  // whole window three seconds after the owner's v25 walk began (336,348 → 40,960).
  Driven drive;
  drive.policy.reset(v25_config(), 336348, 0.0);
  drive.run(31447, 2000, 0.001);  // two seconds of 1 ms frames
  CHECK(drive.shrinks == 0);
  CHECK(drive.policy.capacity() == 336348);
  // A whole window of wall time is: to half of what the chain held, not to the load's demand.
  drive.run(31447, 9000, 0.001);
  CHECK(drive.shrinks == 1);
  CHECK(drive.policy.capacity() == 172032);  // 168,174 rounded up to the step
  // And the world arriving grows it once, back to what it held.
  drive.run(54701, 1);
  drive.run(206379, 1);
  drive.run(206379, 60);
  CHECK(drive.grows == 1);
  CHECK(drive.policy.capacity() == 336348);

  // Nor does a handful of slow frames — a replay whose ground took a second a frame made a window
  // of ten seconds out of 14 frames — and a peak is kept for its frames as well as its minute.
  // 200 s of frames wanting little: the window that closes in them began in the forest's frames,
  // and the next is twenty frames old.
  drive.run(20000, 200, 1.0);
  CHECK(drive.shrinks == 1);
  drive.run(20000, 250, 1.0);  // a whole window of them now, to half of what it held
  CHECK(drive.shrinks == 2);
  CHECK(drive.policy.capacity() == 172032);
  drive.run(20000, 100, 1.0);  // 130 s on: the peak is past its minute but not its 3,600 frames
  drive.run(206379, 1, 1.0);
  CHECK(drive.grows == 2);
  CHECK(drive.policy.capacity() == 336348);
}

TEST_CASE("rt capacity: the floor holds half the last minute's peak, and halves once a minute") {
  Driven drive;
  drive.policy.reset(v25_config(), 65536, 0.0);
  drive.run(260000, 20 * 60);
  const u32 forest = drive.policy.capacity();
  CHECK(forest == 327680);  // 325,000 rounded up to the step
  // Nothing in view for ten minutes: the chain gives half back at the first window, and half of
  // what is left once the minute in which it held more is over, and so on down to the demand.
  Vector<u32> capacities;
  Vector<f64> times;
  for (u32 f = 0; f < 600 * 60; ++f) {
    const u32 before = drive.policy.capacity();
    drive.run(1000, 1);
    if (drive.policy.capacity() != before) {
      capacities.push_back(drive.policy.capacity());
      times.push_back(drive.t);
    }
  }
  REQUIRE(capacities.size() >= 2);
  CHECK(drive.grows == 1);
  CHECK(capacities[0] == forest / 2);        // 163,840: the floor, not the demand's 4,096
  CHECK(times[0] - 20.0 <= 2 * 10.0 + 0.1);  // the first whole window after the fall
  for (u32 i = 1; i < capacities.size(); ++i) {
    CAPTURE(i);
    CHECK(capacities[i] < capacities[i - 1]);
    CHECK(u64{capacities[i]} * 2 >= capacities[i - 1]);  // never below half of what it held
    CHECK(times[i] - times[i - 1] >= 60.0);              // and that held for a minute
  }
  CHECK(drive.policy.capacity() == drive.policy.target(1000));  // and in the end the demand
}

// R81 (2026-11-17; docs/experiments/rt-structures-memory-2026-11-17.md): the village's walk at
// 3840x2160 held the budget's 330,125 clusters, its first capacity, for frames that built at most
// 6,457. A first capacity under the union is a guess, and its first window gives back what the
// frames did not want; the renderer's windows (120 s to shrink, a minute's peak) and frames at 160
// a second.
namespace {

RtCapacityConfig village_config(f64 first_seconds) {
  RtCapacityConfig config;
  config.limit = 330125;
  config.shrink_seconds = 120.0;
  config.first_seconds = first_seconds;
  return config;
}

}  // namespace

TEST_CASE("rt capacity: a first capacity that was a guess is given back after its first window") {
  constexpr f64 k_dt = 1.0 / 160.0;
  Driven drive;
  // A streamed world: the chain is made for the prefix, and made again when the first tiles arrive,
  // before any frame. Neither capacity was asked for by a frame, and neither is a peak.
  drive.policy.reset(village_config(10.0), 56466, 0.0);
  drive.policy.resized(330125, 1.0);
  CHECK(drive.policy.provisional());
  CHECK(drive.policy.peak(1.0) == 330125);
  // A load of 30 s before the first frame is no part of the window: its clock starts at the frames.
  drive.t = 30.0;
  drive.run(6457, 9 * 160, k_dt);  // nine seconds of them: nothing moves
  CHECK(drive.shrinks == 0);
  CHECK(drive.policy.capacity() == 330125);
  drive.run(6457, 2 * 160, k_dt);  // ten are a window
  CHECK(drive.shrinks == 1);
  CHECK(drive.policy.capacity() == 8192);  // 6,457 and its quarter, rounded up to the step
  CHECK(drive.policy.guess_given_back() == 330125);
  CHECK_FALSE(drive.policy.provisional());
  CHECK(drive.policy.peak(drive.t) == 8192);  // nothing held before it is remembered
  // The guess is no peak: the forest coming into view grows to what its frames want, not back to
  // the budget, and from here the capacity is an ordinary one, floor and all.
  drive.run(200000, 60, k_dt);
  CHECK(drive.grows == 1);
  CHECK(drive.policy.capacity() == 253952);
  // (The window that saw the forest closes first and leaves it; the next one is the fall's.)
  drive.run(6457, 245 * 160, k_dt);
  CHECK(drive.shrinks == 2);
  CHECK(drive.policy.capacity() == 126976);  // half of what the frames asked for and held

  // The rule before (`first_seconds` 0): the guess is held for the shrink window, then halved.
  Driven before;
  before.policy.reset(village_config(0.0), 330125, 0.0);
  CHECK_FALSE(before.policy.provisional());
  before.run(6457, 119 * 160, k_dt);
  CHECK(before.policy.capacity() == 330125);
  before.run(6457, 2 * 160, k_dt);
  CHECK(before.shrinks == 1);
  CHECK(before.policy.capacity() == 167936);  // half the guess, rounded up to the step
}

TEST_CASE("rt capacity: a guess the frames wanted half of, or a whole union, is held") {
  constexpr f64 k_dt = 1.0 / 160.0;
  // 150,000 with its quarter is more than half of the guess: the window leaves it, as an ordinary
  // capacity whose fall is to the floor after the shrink window.
  Driven drive;
  drive.policy.reset(village_config(10.0), 330125, 0.0);
  drive.run(150000, 11 * 160, k_dt);
  CHECK(drive.shrinks == 0);
  CHECK(drive.policy.capacity() == 330125);
  CHECK_FALSE(drive.policy.provisional());
  CHECK(drive.policy.guess_given_back() == 0);
  drive.run(6457, 245 * 160, k_dt);  // the window that saw the 150,000 leaves it; the next halves
  CHECK(drive.shrinks == 1);
  CHECK(drive.policy.capacity() == 167936);

  // A chain that holds its whole union is a guarantee, not a guess (`first_is_guess(false)`).
  Driven whole;
  whole.policy.reset(village_config(10.0), 330125, 0.0);
  whole.policy.first_is_guess(false);
  CHECK_FALSE(whole.policy.provisional());
  whole.run(6457, 60 * 160, k_dt);
  CHECK(whole.shrinks == 0);
  CHECK(whole.policy.capacity() == 330125);
  // And once frames have been observed the answer is not taken back.
  whole.policy.first_is_guess(true);
  CHECK_FALSE(whole.policy.provisional());
}

TEST_CASE("rt capacity: a world still arriving starts the guess's window again") {
  constexpr f64 k_dt = 1.0 / 160.0;
  // R116's v25 walk: the load's frames are fast and want little, and the world arrives after them.
  // While what a frame could build keeps growing the renderer says so (`scene_grew`), and the
  // window that judges the guess begins again: the load's own frames never judge it.
  Driven drive;
  drive.policy.reset(village_config(10.0), 330125, 0.0);
  for (u32 second = 0; second < 25; ++second) {
    drive.run(31447, 160, k_dt);
    if (second < 20) drive.policy.scene_grew(drive.t);  // tiles arriving for twenty seconds
  }
  CHECK(drive.shrinks == 0);
  CHECK(drive.policy.capacity() == 330125);
  CHECK(drive.policy.provisional());
  // The world is here: its frames want two thirds of the guess, and the guess stands.
  drive.run(206379, 6 * 160, k_dt);
  CHECK(drive.shrinks == 0);
  CHECK(drive.grows == 0);
  CHECK(drive.policy.capacity() == 330125);
  CHECK_FALSE(drive.policy.provisional());
}

TEST_CASE("rt capacity: a give-back stands until the caller has resized") {
  // The renderer cannot start a step in a frame that is taking one, so the answer is given again,
  // and it follows what the frames since have wanted.
  RtCapacity policy;
  policy.reset(village_config(10.0), 330125, 0.0);
  f64 t = 0.0;
  u32 answer = 330125;
  for (u32 f = 0; f < 12 * 160 && answer == 330125; ++f)
    answer = policy.observe(6457, t += 1.0 / 160.0);
  CHECK(answer == 8192);
  CHECK(policy.capacity() == 330125);  // not resized yet
  CHECK(policy.observe(6457, t += 0.01) == 8192);
  CHECK(policy.observe(9000, t += 0.01) == 12288);  // 11,250 rounded up: more was wanted since
  policy.resized(12288, t);
  CHECK(policy.capacity() == 12288);
  CHECK(policy.observe(9000, t += 0.01) == 12288);
  CHECK(policy.peak(t) == 12288);  // the guess is not remembered
}

// F45 (rt_capacity.h, `StepDeferral`; renderer.md, "The frame loop allocates nothing"): a step of
// the visible list's runs asked with no run dropped waits, at most the window, for a busy frame; a
// drop takes it at once; the newest answer stands and a later frame asking nothing keeps it; runs
// laid out past it by something else forget it; a window of 0 is the rule before. Each part fails
// a deferral written another way: one that never waits, one that waits past the window, one that
// takes a waiting shrink on a drop, one that forgets a shrink the policy asked for once.
TEST_CASE("runs' step: headroom waits for a busy frame, at most the window, and a drop does not") {
  using Take = StepDeferral::Take;
  // The window the renderer derives: the policy's projection (4 frames) less the read-back's two.
  constexpr u32 k_window = StepDeferral::window_for(4, 2);
  static_assert(k_window == 2);
  static_assert(StepDeferral::window_for(0, 2) == 0);  // no projection: the rule before
  static_assert(StepDeferral::window_for(2, 2) == 0);
  constexpr u32 k_held = 65536;
  constexpr u32 k_grown = 131072;
  Take take = Take::None;
  {
    // Nothing asked: nothing waits.
    StepDeferral d;
    CHECK(d.step(k_held, k_held, false, false, k_window, take) == k_held);
    CHECK(take == Take::None);
    CHECK_FALSE(d.waiting());
  }
  {
    // A growth with no busy frame waits the window, then is taken on the frame after it.
    StepDeferral d;
    for (u32 f = 0; f < k_window; ++f) {
      CHECK(d.step(k_grown, k_held, false, false, k_window, take) == k_held);
      CHECK(take == Take::None);
      CHECK(d.waiting());
      CHECK(d.waited() == f + 1);
    }
    CHECK(d.step(k_grown, k_held, false, false, k_window, take) == k_grown);
    CHECK(take == Take::Late);
    CHECK_FALSE(d.waiting());
  }
  {
    // A busy frame inside the window takes it, and the frames before it laid nothing out.
    StepDeferral d;
    CHECK(d.step(k_grown, k_held, false, false, k_window, take) == k_held);
    CHECK(d.step(k_grown, k_held, false, true, k_window, take) == k_grown);
    CHECK(take == Take::Busy);
    CHECK_FALSE(d.waiting());
  }
  {
    // A busy frame takes a step asked on it at once.
    StepDeferral d;
    CHECK(d.step(k_grown, k_held, false, true, k_window, take) == k_grown);
    CHECK(take == Take::Busy);
  }
  {
    // A frame that read back a drop takes the policy's answer at once, and that answer replaces a
    // waiting shrink even when it is the capacity held (a growth at the limit): no shrink on a
    // drop.
    StepDeferral d;
    CHECK(d.step(k_held, k_grown, false, false, k_window, take) == k_grown);  // a shrink waits
    CHECK(d.waiting());
    CHECK(d.step(k_grown, k_grown, true, false, k_window, take) == k_grown);
    CHECK(take == Take::None);
    CHECK_FALSE(d.waiting());
    CHECK(d.step(k_grown + 65536, k_grown, true, false, k_window, take) == k_grown + 65536);
    CHECK(take == Take::Drop);
  }
  {
    // A shrink is asked once (the policy's window then starts again): frames that ask nothing
    // after it keep it, and the newest answer replaces it.
    constexpr u32 k_large = 262144;
    StepDeferral d;
    CHECK(d.step(k_held, k_large, false, false, k_window, take) == k_large);
    CHECK(d.step(k_large, k_large, false, false, k_window, take) == k_large);
    CHECK(d.pending() == k_held);
    CHECK(d.step(k_grown, k_large, false, true, k_window, take) == k_grown);  // not the shrink
    CHECK(take == Take::Busy);
    CHECK_FALSE(d.waiting());
  }
  {
    // The runs laid out by something else while a step waited (a measured frame, a frame somebody
    // waited for): the step was asked of runs that are gone.
    constexpr u32 k_measured = k_grown + 65536;
    StepDeferral d;
    CHECK(d.step(k_grown, k_held, false, false, k_window, take) == k_held);
    CHECK(d.step(k_measured, k_measured, false, true, k_window, take) == k_measured);
    CHECK(take == Take::None);
    CHECK_FALSE(d.waiting());
  }
  {
    // A window of 0 is the rule before: every step at once.
    StepDeferral d;
    CHECK(d.step(k_grown, k_held, false, false, 0, take) == k_grown);
    CHECK(take == Take::Unwaited);
    CHECK_FALSE(d.waiting());
  }
}

TEST_CASE("rt capacity: removing the last untraced tile restores the frame estimate") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  SceneData data;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  data.dynamic = true;
  // A synthetic mesh with the field's policy exercises admission without a grass cook.
  data.sources.resize(data.parts.size());
  data.sources[0].species = "sward";
  // Both contracts (R110): with a rasterized picture an untraced pair is never built, so the
  // estimate leaves the grass out; on the ray path its drawn entries are the picture's. Until R152
  // the frame built them there, so the ray path's estimate counted every pair, the tile's included
  // while it stands. Since R152 a rigid untraced instance references the resident cache on the
  // ray path, like any rigid instance, so where the scene has a cache the frame's own estimate
  // leaves its pairs out on both paths and the references' estimate holds them; without a cache
  // the ray path still counts every pair.
  for (const bool ray_path : {false, true}) {
    CAPTURE(ray_path);
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    if (ray_path) settings.raster = RasterMode::RayTrace;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    REQUIRE(resolved.ray_path == ray_path);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    SceneInstance placed;
    placed.mesh = 0;
    GpuScene::TileChange added;
    REQUIRE_MESSAGE(scene.set_dynamic_instances(std::span(&placed, 1), {}, added, nullptr, &error),
                    error);
    CHECK(scene.flora_stats().untraced == data.instances.size() + 1);
    const u64 untraced_with_tile = u64{data.pair_count} + data.parts[0].cluster_count;
    const bool built_here = ray_path && !scene.rt_cache();  // no cache: the frame builds them
    CHECK(scene.rt_frame_estimate() ==
          u64{scene.pair_stride()} - (built_here ? 0u : untraced_with_tile));
    if (ray_path && scene.rt_cache()) CHECK(scene.rt_reference_estimate() == untraced_with_tile);
    GpuScene::TileChange removed;
    REQUIRE_MESSAGE(scene.set_dynamic_instances({}, {}, removed, nullptr, &error), error);
    CHECK(removed.layout.freed == 1);
    CHECK(removed.slots_written == 0);
    CHECK(scene.flora_stats().untraced == data.instances.size());
    CHECK(scene.rt_frame_estimate() ==
          u64{scene.pair_stride()} - (built_here ? 0u : u64{data.pair_count}));
  }
}

// R94: the first capacity is what the scene could want, clamped to the budget and the union, with
// `renderer.rt.initial_clusters` as a floor — where it used to be the union or 65,536, whichever
// was less, which a streamed forest's first frames outgrew one growth at a time.
TEST_CASE("rt capacity: the first capacity is the scene's estimate, the budget its ceiling") {
  // A scene inside the budget is allocated for every pair: it never drops anything.
  CHECK(first_rt_capacity(150000, 20000, 20000, 65536) == 20000);
  // W51-6: a scene past it starts at the floor, not at the budget, which is the card's share and
  // no frame's demand: the forest's staging, whose first frame built 6,306 of the budget's 337,597.
  CHECK(first_rt_capacity(118214, 7284526, 7284526, 65536) == 65536);
  CHECK(first_rt_capacity(337597, 16777216, 13216067, 65536) == 65536);
  // A budget smaller than the floor is still the ceiling; a floor of 2^24 is the rule before.
  CHECK(first_rt_capacity(40000, 3400000, 3400000, 65536) == 40000);
  CHECK(first_rt_capacity(118214, 7284526, 7284526, 1u << 24) == 118214);
  // An estimate past the budget whose union the budget holds whole is not past it.
  CHECK(first_rt_capacity(30000, 30000, 45000, 4096) == 30000);
  // W51-6: the references start at the floor, whatever their estimate; a union under it whole.
  CHECK(first_rt_references(803698, 16777216, 65536) == 65536);
  CHECK(first_rt_references(803698, 20000, 65536) == 20000);
  CHECK(first_rt_references(40000, 3400000, 65536) == 40000);
  // What the static forms take off the estimate is not allocated: 3.3 M pairs of forms in a union
  // of 3.4 M leave 80,000 a frame can build.
  CHECK(first_rt_capacity(150000, 3400000, 80000, 4096) == 80000);
  // The floor where the union is larger than the estimate, never past the union or the budget.
  CHECK(first_rt_capacity(150000, 3400000, 1000, 65536) == 65536);
  CHECK(first_rt_capacity(150000, 30000, 1000, 65536) == 30000);
  CHECK(first_rt_capacity(40000, 3400000, 1000, 65536) == 40000);
  CHECK(first_rt_capacity(150000, 0, 0, 0) == 1);
}

// R107: the default budget follows the device — a sixteenth of its device-local memory, never
// under 512 MiB nor over 4,096 — and the setting, then the tunable, override it. Until 2026-10-27
// it was 1,024 MiB on every card, which the forest proof of concept's 243,604 structures a frame
// at 11520×2160 outgrew on a 32 GB card.
TEST_CASE("rt capacity: the default budget is a sixteenth of the device, 512 to 4096 MiB") {
  constexpr u64 k_mib = u64{1} << 20;
  // The card classes the runners and the owner have, by the heaps' size the driver reports.
  CHECK(rt_device_budget_mib(32404 * k_mib) == 2025);  // RTX 5090
  CHECK(rt_device_budget_mib(24 * 1024 * k_mib) == 1536);
  CHECK(rt_device_budget_mib(16 * 1024 * k_mib) == 1024);  // the old default
  CHECK(rt_device_budget_mib(12 * 1024 * k_mib) == 768);   // TITAN X, TITAN Xp
  CHECK(rt_device_budget_mib(8 * 1024 * k_mib) == 512);    // an 8 GB laptop card
  // The floor: a 6 GB card, and a device that reports no device-local memory at all.
  CHECK(rt_device_budget_mib(6 * 1024 * k_mib) == k_rt_budget_floor_mib);
  CHECK(rt_device_budget_mib(0) == k_rt_budget_floor_mib);
  // The ceiling: 64 GB and up.
  CHECK(rt_device_budget_mib(64 * 1024 * k_mib) == k_rt_budget_ceiling_mib);
  CHECK(rt_device_budget_mib(96 * 1024 * k_mib) == k_rt_budget_ceiling_mib);
  CHECK(rt_device_budget_mib(~u64{0}) == k_rt_budget_ceiling_mib);
  // Rounded down to whole MiB, never up: a budget is a ceiling.
  CHECK(rt_device_budget_mib(16 * 1024 * k_mib + 15 * k_mib) == 1024);

  // The setting first, then the tunable, then the device.
  const RtBudget named = resolve_rt_budget(1536, 2048, 32404 * k_mib);
  CHECK(named.mib == 1536);
  CHECK(named.source == RtBudgetSource::Setting);
  const RtBudget tuned = resolve_rt_budget(0, 2048, 32404 * k_mib);
  CHECK(tuned.mib == 2048);
  CHECK(tuned.source == RtBudgetSource::Tunable);
  const RtBudget device = resolve_rt_budget(0, 0, 12 * 1024 * k_mib);
  CHECK(device.mib == 768);
  CHECK(device.source == RtBudgetSource::Device);
  // An explicit budget is not clamped by the rule: a setting below the floor or above the ceiling
  // is what the caller asked for (the tests' 1 MiB budgets, a measurement's 8 GiB).
  CHECK(resolve_rt_budget(1, 0, 32404 * k_mib).mib == 1);
  CHECK(resolve_rt_budget(0, 8192, 32404 * k_mib).mib == 8192);
  CHECK(std::string(rt_budget_source_name(RtBudgetSource::Setting)) == "setting");
  CHECK(std::string(rt_budget_source_name(RtBudgetSource::Tunable)) == "tunable");
  CHECK(std::string(rt_budget_source_name(RtBudgetSource::Device)) == "device");
  CHECK(std::string(rt_budget_source_name(RtBudgetSource::DeviceMicromaps)) == "device-micromaps");
}

// R120, batch 53: the device's rule follows the micromaps' slot growth, so the chain holds as many
// clusters with them as without — 8,832 bytes a slot over 6,144 on the RTX 5090 is 1.4375 — before
// the floor and the ceiling, and a named budget is untouched.
TEST_CASE("rt capacity: the device's budget is scaled by the micromaps' slot growth") {
  constexpr u64 k_mib = u64{1} << 20;
  constexpr u64 k_gib = u64{1} << 30;
  CHECK(rt_device_budget_mib(32 * k_gib, 8832, 6144) == 2944);
  CHECK(rt_device_budget_mib(32404 * k_mib, 8832, 6144) == 2910);  // the RTX 5090's heaps
  const RtBudget scaled = resolve_rt_budget(0, 0, 32 * k_gib, 8832, 6144);
  CHECK(scaled.mib == 2944);
  CHECK(scaled.source == RtBudgetSource::DeviceMicromaps);
  // No growth, no ratio, or a slot cheaper than its base: the rule as it was, and its name.
  const RtBudget same = resolve_rt_budget(0, 0, 32 * k_gib, 6144, 6144);
  CHECK(same.mib == 2048);
  CHECK(same.source == RtBudgetSource::Device);
  CHECK(resolve_rt_budget(0, 0, 32 * k_gib, 8832, 0).source == RtBudgetSource::Device);
  CHECK(rt_device_budget_mib(32 * k_gib, 6144, 8832) == 2048);
  CHECK(rt_device_budget_mib(32 * k_gib) == 2048);
  // An explicit budget is exactly what was named.
  const RtBudget named = resolve_rt_budget(1536, 2048, 32 * k_gib, 8832, 6144);
  CHECK(named.mib == 1536);
  CHECK(named.source == RtBudgetSource::Setting);
  const RtBudget tuned = resolve_rt_budget(0, 2048, 32 * k_gib, 8832, 6144);
  CHECK(tuned.mib == 2048);
  CHECK(tuned.source == RtBudgetSource::Tunable);
  // The floor and the ceiling still apply, after the ratio: 4 GiB's 256 MiB times 1.4375 is 368,
  // under the floor; 64 GiB's 4,096 times it is 5,888, over the ceiling; 2,048 MiB of a 48 GiB
  // card's 3,072 times it is 4,416, over the ceiling too.
  CHECK(rt_device_budget_mib(4 * k_gib, 8832, 6144) == k_rt_budget_floor_mib);
  CHECK(rt_device_budget_mib(64 * k_gib, 8832, 6144) == k_rt_budget_ceiling_mib);
  CHECK(rt_device_budget_mib(48 * k_gib, 8832, 6144) == k_rt_budget_ceiling_mib);
  CHECK(rt_device_budget_mib(16 * k_gib, 8832, 6144) == 1472);
  CHECK(rt_device_budget_mib(~u64{0}, 8832, 6144) == k_rt_budget_ceiling_mib);
}

// **The cache's slots by size** (R268): a cluster's bin is the smallest bound at or over its
// triangles, and a ceiling shared by two classes gives each its need where both fit and one factor
// of it where they do not, under the ceiling's bytes and slots. The slot bytes are T129's with
// micromaps on the RTX 5090 (2,560 at 32 triangles, 8,832 at 124).
TEST_CASE("rt capacity: the cache's two slot classes share a ceiling by their need") {
  CHECK(rt_cache_class_bin(1) == 0);
  CHECK(rt_cache_class_bin(32) == 0);
  CHECK(rt_cache_class_bin(33) == 1);
  CHECK(rt_cache_class_bin(48) == 1);
  CHECK(rt_cache_class_bin(64) == 2);
  CHECK(rt_cache_class_bin(96) == 3);
  CHECK(rt_cache_class_bin(97) == 4);
  CHECK(rt_cache_class_bin(124) == 4);
  constexpr u64 k_small = 2560;
  constexpr u64 k_large = 8832;
  constexpr u64 k_none = 0x7fffffffu;
  // Both fit: each class its two forms a cluster and its slot 0, as one class has today.
  const RtCacheClassPlan fits =
      rt_cache_class_plan(100, 50, k_small, k_large, u64{1} << 30, k_none);
  CHECK(fits.small_slots == 201);
  CHECK(fits.large_slots == 101);
  // Past 256 MiB: the need is 80,001 small and 40,001 large slots, 558,091,392 bytes, so the
  // factor is 268,435,456 / 558,091,392 = 0.4809883: 38,479.55 and 19,240.01 slots, floored (a
  // unit either way for the doubles), 268,433,920 bytes. One class at 8,832 bytes holds 30,393, so
  // the two hold more than 1.8 times as many.
  constexpr u64 k_256 = u64{256} << 20;
  const RtCacheClassPlan cut = rt_cache_class_plan(40000, 20000, k_small, k_large, k_256, k_none);
  CHECK(cut.small_slots >= 38478);
  CHECK(cut.small_slots <= 38479);
  CHECK(cut.large_slots >= 19239);
  CHECK(cut.large_slots <= 19240);
  CHECK(u64{cut.small_slots} * k_small + u64{cut.large_slots} * k_large <= k_256);
  CHECK(u64{cut.small_slots} + cut.large_slots > k_256 / k_large * 18 / 10);
  // The slot ceiling binds alike, slot 0s included.
  const RtCacheClassPlan slots = rt_cache_class_plan(100, 100, k_small, k_large, u64{1} << 30, 101);
  CHECK(u64{slots.small_slots} + slots.large_slots <= 101);
  CHECK(slots.small_slots >= 2);
  CHECK(slots.large_slots >= 2);
  // A class with no cluster gets no slot; a ceiling under four slots leaves each its floor.
  const RtCacheClassPlan one = rt_cache_class_plan(0, 70, k_small, k_large, u64{1} << 30, k_none);
  CHECK(one.small_slots == 0);
  CHECK(one.large_slots == 141);
  const RtCacheClassPlan floor = rt_cache_class_plan(10, 10, k_small, k_large, 1, k_none);
  CHECK(floor.small_slots == 2);
  CHECK(floor.large_slots == 2);
}

// The cluster cache's ceiling follows the device too (R114): a sixty-fourth of the heaps, never
// under the 256 MiB every card had before nor over 1,024; the tunable, when it is not zero, as
// given.
TEST_CASE("rt capacity: the cache's ceiling is a sixty-fourth of the device, 256 to 1024 MiB") {
  constexpr u64 k_mib = u64{1} << 20;
  CHECK(rt_device_cache_mib(32404 * k_mib) == 506);  // RTX 5090: 86,357 slots at 6,144 bytes
  CHECK(rt_device_cache_mib(24 * 1024 * k_mib) == 384);
  CHECK(rt_device_cache_mib(16 * 1024 * k_mib) == 256);  // the old ceiling, on every card
  CHECK(rt_device_cache_mib(12 * 1024 * k_mib) == k_rt_cache_floor_mib);
  CHECK(rt_device_cache_mib(8 * 1024 * k_mib) == k_rt_cache_floor_mib);
  CHECK(rt_device_cache_mib(0) == k_rt_cache_floor_mib);
  CHECK(rt_device_cache_mib(64 * 1024 * k_mib) == k_rt_cache_ceiling_mib);
  CHECK(rt_device_cache_mib(~u64{0}) == k_rt_cache_ceiling_mib);
  // v24's wanted set, 53,000 to 55,000 cached clusters a frame, fits the 5090's with room.
  CHECK(u64{rt_device_cache_mib(32404 * k_mib)} * k_mib / 6144 > 55000);
  const RtBudget device = resolve_rt_cache_mib(0, 32404 * k_mib);
  CHECK(device.mib == 506);
  CHECK(device.source == RtBudgetSource::Device);
  const RtBudget tuned = resolve_rt_cache_mib(64, 32404 * k_mib);
  CHECK(tuned.mib == 64);
  CHECK(tuned.source == RtBudgetSource::Tunable);
}

// ---- the cluster cache grown from use (R268; rt_cache_growth.h; renderer.md, "The cache grown
// from use"): counters in, a decision out ----

namespace {

// 8,832 bytes a slot (the RTX 5090 with micromaps) and the 60,074 slots 506 MiB hold of them.
constexpr u64 k_growth_slot_bytes = 8832;
constexpr u32 k_growth_slots = 60074;

RtCacheGrowth growth_of(u32 cap_mib, u32 frames = 8) {
  RtCacheGrowthConfig config;
  config.held_mib = 506;
  config.cap_mib = cap_mib;
  config.step_mib = 128;
  config.sustain_frames = frames;
  config.headroom_pct = 25;
  RtCacheGrowth growth;
  growth.reset(config, k_growth_slots, k_growth_slot_bytes);
  return growth;
}

}  // namespace

// Fails if a growth is asked for before `sustain_frames` of overflow: a camera cut's frame, a cut
// every so often, and a run cut short each ask for nothing, and the run is forgotten with its size.
TEST_CASE("rt cache growth: a frame's overflow grows nothing, a run of them does") {
  RtCacheGrowth cut = growth_of(2048);
  REQUIRE(cut.on());
  CHECK(cut.observe(100000) == 0);  // the cut
  for (u32 f = 0; f < 100; ++f)
    CHECK(cut.observe(0) == 0);
  CHECK(cut.run() == 0);
  // A cut every third frame, for ever: up one, down two.
  for (u32 f = 0; f < 300; ++f)
    CHECK(cut.observe(f % 3 == 0 ? 100000u : 0u) == 0);
  // Every other frame, for ever: up one, down one, so half the frames ask for nothing.
  for (u32 f = 0; f < 300; ++f)
    CHECK(cut.observe(f % 2 == 0 ? 100000u : 0u) == 0);
  CHECK(cut.run() == 0);
  // Seven of eight, then as many without: nothing.
  for (u32 f = 0; f < 7; ++f)
    CHECK(cut.observe(5000) == 0);
  for (u32 f = 0; f < 7; ++f)
    CHECK(cut.observe(0) == 0);
  CHECK(cut.run() == 0);
  // Eight in a row: on the eighth, and it stands while the frames go on overflowing.
  for (u32 f = 0; f < 7; ++f)
    CHECK(cut.observe(5000) == 0);
  CHECK(cut.observe(5000) != 0);
  CHECK(cut.observe(5000) != 0);
  CHECK(cut.observe(0) == 0);  // and not on a frame that had room
  // Frames that overflow two in three are answered as well: the count leaks, it does not restart.
  RtCacheGrowth street = growth_of(2048);
  u32 asked = 0;
  for (u32 f = 0; f < 60 && asked == 0; ++f)
    asked = street.observe(f % 3 == 2 ? 0u : 5000u);
  CHECK(asked != 0);
}

// Fails if the size is taken from a frame alone in its run, or from the misses without the slots.
TEST_CASE("rt cache growth: the size is the run's second largest frame, in steps with headroom") {
  // 60,074 slots and 5,000 past them, a quarter more: 81,342 slots of 8,832 bytes, 686 MiB (685.1
  // up), 180 past the 506 held: two steps of 128.
  RtCacheGrowth steady = growth_of(4096);
  RtCacheGrowth spiked = growth_of(4096);
  u32 steady_mib = 0;
  u32 spiked_mib = 0;
  for (u32 f = 0; f < 8; ++f) {
    steady_mib = steady.observe(5000);
    spiked_mib = spiked.observe(f == 3 ? 900000u : 5000u);
  }
  CHECK(steady_mib == 506 + 2 * 128);
  CHECK(spiked_mib == steady_mib);
  // Two frames that ask it are a demand.
  RtCacheGrowth twice = growth_of(4096);
  u32 twice_mib = 0;
  for (u32 f = 0; f < 8; ++f)
    twice_mib = twice.observe(f == 3 || f == 5 ? 100000u : 5000u);
  // 160,074 slots and a quarter: 200,092 of them, 1,686 MiB, 1,180 past: ten steps.
  CHECK(twice_mib == 506 + 10 * 128);
  // At least one step, however little is missing and with no headroom asked.
  RtCacheGrowthConfig bare = steady.config();
  bare.headroom_pct = 0;
  CHECK(rt_cache_grow_target_mib(bare, k_growth_slots, k_growth_slot_bytes, 1) == 506 + 128);
}

// Fails if anything passes the cap, or if the default cap — today's figure — ever asks.
TEST_CASE("rt cache growth: never past the cap, and nothing at the default") {
  for (const u32 cap : {0u, 1u, 505u, 506u}) {
    RtCacheGrowth off = growth_of(cap);
    CHECK_FALSE(off.on());
    for (u32 f = 0; f < 100; ++f)
      CHECK(off.observe(~u32{0}) == 0);
    CHECK(off.run() == 0);
  }
  CHECK_FALSE(RtCacheGrowth{}.on());
  // The most a frame could count, against a cap that is no whole number of steps: the cap itself.
  RtCacheGrowth capped = growth_of(1000);
  u32 mib = 0;
  for (u32 f = 0; f < 8; ++f)
    mib = capped.observe(~u32{0});
  CHECK(mib == 1000);
  capped.grown(1000, 118724, k_growth_slot_bytes);
  CHECK_FALSE(capped.on());
  for (u32 f = 0; f < 100; ++f)
    CHECK(capped.observe(50000) == 0);
  // The tunables' own defaults: the cap is the load's, on every device.
  CHECK(rt_cache_grow_mib_tunable() == 0);
  constexpr u64 k_mib = u64{1} << 20;
  CHECK(rt_cache_grow_cap_mib(0, 32404 * k_mib) == 0);
  // A sixteenth of the device holds a cap somebody chose on a larger one.
  CHECK(rt_cache_grow_cap_mib(1359, 32404 * k_mib) == 1359);
  CHECK(rt_cache_grow_cap_mib(4096, 32404 * k_mib) == 2025);
  CHECK(rt_cache_grow_cap_mib(1359, 12 * 1024 * k_mib) == 768);
  CHECK(rt_cache_grow_cap_mib(1359, 8 * 1024 * k_mib) == 512);
  CHECK(rt_cache_grow_cap_mib(1359, 0) == 0);  // a device that does not say
}

// Fails if a growth, or one refused, leaves its run standing: the next ask takes a run of its own,
// measured against the cache as it is; and no count of quiet frames ever asks for less.
TEST_CASE("rt cache growth: after a growth or a refusal a whole run asks again, and none shrinks") {
  RtCacheGrowth growth = growth_of(4096);
  u32 mib = 0;
  for (u32 f = 0; f < 8; ++f)
    mib = growth.observe(5000);
  REQUIRE(mib == 762);
  growth.forget();  // refused: the device had no room
  for (u32 f = 0; f < 7; ++f)
    CHECK(growth.observe(5000) == 0);
  CHECK(growth.observe(5000) == 762);
  growth.grown(762, 90468, k_growth_slot_bytes);
  CHECK(growth.config().held_mib == 762);
  for (u32 f = 0; f < 7; ++f)
    CHECK(growth.observe(1000) == 0);
  CHECK(growth.observe(1000) > 762);
  for (u32 f = 0; f < 100000; ++f)
    REQUIRE(growth.observe(0) == 0);
  CHECK(growth.config().held_mib == 762);
}

// Fails if a flight's summary leaves out a growth, a refusal, or what the slots stand under, or
// says one for another: no frame's own `buffers` shows a growth, whose memory a worker makes.
TEST_CASE("rt cache growth: a flight's summary carries the growths, the refusals and the ceiling") {
  RtStats stats;
  stats.cache_ceiling_mib = 762;
  stats.cache_grows = 3;
  stats.cache_grows_refused = 2;
  scene::FlythroughRt report;
  summarize_rt(stats, report);
  CHECK(report.cache_ceiling_mib == 762);
  CHECK(report.cache_grows == 3);
  CHECK(report.cache_grows_refused == 2);
}

// The same rule on a real scene: with nothing named, the chain's limit is the device's budget in
// clusters, and the scene and its renderer say where it came from.
TEST_CASE("rt capacity: a scene with no budget named takes the device's, and says so") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("cluster ray tracing unavailable: " << error);
    return;
  }
  gfx::MemoryBudget memory;
  REQUIRE(device.memory_budget(memory));
  SceneData data;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  const auto made = [&](u32 setting_mib, RtBudgetSource source, u32 mib) {
    RenderSettings settings;
    settings.shadows = ShadowMode::RayTraced;
    settings.rt_budget_mib = setting_mib;
    ResolvedSettings resolved;
    resolve_settings(settings, device.features(), &data, resolved);
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    CAPTURE(setting_mib);
    CHECK(scene.rt_budget_source() == source);
    CHECK(scene.rt_budget_mib() == mib);
    REQUIRE(scene.rt_bytes_per_cluster() > 0);
    const u64 clusters = u64{mib} * 1024 * 1024 / scene.rt_bytes_per_cluster();
    CHECK(scene.rt_capacity_limit() == std::min<u64>(clusters, scene.rt_union_clusters()));
    SceneRenderer renderer;
    SceneRenderer::Desc desc;
    desc.width = k_width;
    desc.height = k_height;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, desc, &error), error);
    REQUIRE(renderer.render_offscreen(FrameDesc{}, &error));
    CHECK(renderer.stats().rt.budget_mib == mib);
    CHECK(renderer.stats().rt.budget_source == source);
    renderer.destroy();
    scene.destroy();
  };
  const u32 rule = rt_device_budget_mib(memory.device_local_bytes);
  MESSAGE("device-local " << (memory.device_local_bytes >> 20) << " MiB: the default budget is "
                          << rule << " MiB");
  made(0, RtBudgetSource::Device, rule);
  made(64, RtBudgetSource::Setting, 64);
  {
    const ScopedTunable tuned("renderer.rt.budget_mib", "96");
    made(0, RtBudgetSource::Tunable, 96);
    made(64, RtBudgetSource::Setting, 64);
  }
}

// R94: past the capacity a frame spends it nearest first — the prefix, then the rings inside out,
// one ring's blocks by tile key, a block's slots in order — whatever order the blocks were laid
// out in, so the same instances are dropped every run.
TEST_CASE("rt capacity: a drop names the bound it met") {
  // **The warning names its bound** (R143; renderer.md, "The warning names its bound"): four
  // bounds, each in cluster structures, judged against the capacities the frame was recorded
  // against. The owner's v38 walk: 86,971 wanted of a capacity of 86,016 under a budget of 338,072
  // — a growth in flight, which the old line could not say. The proof of concept's v40 captures:
  // 124,490 wanted at a capacity that is the 1,024 MiB budget's 117,271.
  CHECK(rt_drop_bound(86971, 86016, 338072, 0, 0, 0) == k_rt_bound_capacity);
  CHECK(std::string(rt_bound_name(k_rt_bound_capacity)) == "capacity");
  CHECK(rt_drop_bound(124490, 117271, 117271, 62131, 180224, 605949) == k_rt_bound_budget);
  CHECK(std::string(rt_bound_name(k_rt_bound_budget)) == "budget");
  CHECK(std::string(rt_bound_remedy(k_rt_bound_budget)) == "raise RenderSettings::rt_budget_mib");
  // The references: under their ceiling, at it, and both kinds short at once.
  CHECK(rt_drop_bound(10, 100, 200, 5000, 4096, 8192) == k_rt_bound_references);
  CHECK(rt_drop_bound(10, 100, 200, 9000, 8192, 8192) == k_rt_bound_reference_ceiling);
  const u32 both = rt_drop_bound(300, 200, 200, 9000, 8192, 8192);
  CHECK(both == (k_rt_bound_budget | k_rt_bound_reference_ceiling));
  CHECK(std::string(rt_bound_name(both)) == "budget+reference-ceiling");
  CHECK(std::string(rt_bound_name(k_rt_bound_capacity | k_rt_bound_references)) ==
        "capacity+references");
  // A frame that fits met none, and a growth in flight asks for nothing.
  CHECK(rt_drop_bound(100, 100, 200, 0, 0, 0) == 0u);
  CHECK(std::string(rt_bound_name(0)) == "none");
  CHECK(std::string(rt_bound_remedy(k_rt_bound_capacity)).rfind("none", 0) == 0);
}

TEST_CASE("rt capacity: a chain sized by the frame draws what a chain sized by the scene draws") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  if (!traces(device)) {
    MESSAGE("no cluster acceleration structures or ray queries: nothing to size");
    return;
  }
  // The per-frame chain's policy: the grid is rigid, so with the cluster cache (renderer.md, "The
  // resident cluster structure cache") it would build nothing per frame and have nothing to size.
  ScopedTunable per_frame("renderer.rt.cache", "false");
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    // The whole-scene reference: a shrink window no run reaches, so its chain keeps the union
    // `GpuScene` gave a scene this small, exactly as every build before this one did.
    Rig whole;
    {
      ScopedTunable never("renderer.rt.shrink_frames", "1000000");
      REQUIRE_MESSAGE(whole.build(device, settings, error), error);
    }
    // The frame-sized one: a window of four frames, no headroom and a step of 64 clusters, so it
    // shrinks onto its cut at once and has to grow for every cut larger than the last — with R116's
    // seconds, floor and memory of a peak switched off, which would hold it at the first cut's.
    Rig frame;
    {
      ScopedTunable soon("renderer.rt.shrink_frames", "4");
      ScopedTunable no_seconds("renderer.rt.shrink_seconds", "0");
      ScopedTunable no_floor("renderer.rt.floor_pct", "0");
      ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
      ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
      ScopedTunable tight("renderer.rt.headroom_pct", "0");
      ScopedTunable fine("renderer.rt.step_clusters", "64");
      REQUIRE_MESSAGE(frame.build(device, settings, error), error);
    }
    REQUIRE(whole.scene.rt_capacity() == whole.scene.rt_union_clusters());
    REQUIRE(frame.scene.rt_capacity() == frame.scene.rt_union_clusters());

    // Far, near, far, nearer: each near cut wants more than the far one left room for.
    const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f};
    u32 smallest = frame.scene.rt_capacity();
    u32 frame_index = 0;
    u32 differing_colour = 0;
    u32 differing_ids = 0;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 8; ++k, ++frame_index) {
        REQUIRE_MESSAGE(
            whole.renderer.render_offscreen(frame_at(whole.data, distance, frame_index), &error),
            error);
        REQUIRE_MESSAGE(
            frame.renderer.render_offscreen(frame_at(frame.data, distance, frame_index), &error),
            error);
        smallest = std::min(smallest, frame.scene.rt_capacity());
      }
      CapturedFrame a;
      CapturedFrame b;
      REQUIRE_MESSAGE(whole.renderer.capture(frame_at(whole.data, distance, frame_index),
                                             {.color = true, .ids = true}, a, &error),
                      error);
      // The one frame that can outgrow a shrunk chain is a blocking one here, and a blocking
      // frame is drawn complete (`render_offscreen` grows and draws it again).
      REQUIRE_MESSAGE(frame.renderer.capture(frame_at(frame.data, distance, frame_index),
                                             {.color = true, .ids = true}, b, &error),
                      error);
      ++frame_index;
      REQUIRE(a.color.size() == b.color.size());
      REQUIRE(a.ids.size() == b.ids.size());
      u32 colour = 0;
      for (u32 i = 0; i < a.color.size(); ++i)
        colour += a.color[i] != b.color[i] ? 1u : 0u;
      u32 ids = 0;
      for (u32 i = 0; i < a.ids.size(); ++i)
        ids += a.ids[i] != b.ids[i] ? 1u : 0u;
      differing_colour += colour;
      differing_ids += ids;
      MESSAGE(std::string(raster_name(raster))
              << " at " << distance << " radii: wanted " << frame.renderer.stats().rt.wanted
              << ", capacity " << frame.scene.rt_capacity() << " of "
              << frame.scene.rt_union_clusters() << "; " << colour << " colour bytes and " << ids
              << " id words differ");
    }
    const RtStats& rt = frame.renderer.stats().rt;
    MESSAGE(std::string(raster_name(raster))
            << ": " << rt.grows << " grows, " << rt.shrinks << " shrinks, smallest capacity "
            << smallest << " of " << frame.scene.rt_union_clusters() << ", peak wanted "
            << rt.peak_wanted << ", bytes " << rt.bytes << " against " << whole.scene.rt_bytes());
    CHECK(differing_colour == 0);
    CHECK(differing_ids == 0);
    // And the frame-sized chain really was sized by the frames: it shrank under the union, grew
    // back for the near cuts, and ends holding less than the scene-sized one.
    CHECK(rt.shrinks > 0);
    CHECK(rt.grows > 0);
    CHECK(smallest < frame.scene.rt_union_clusters());
    CHECK(frame.scene.rt_capacity() <= frame.scene.rt_union_clusters());
  }
  device.destroy();
}

TEST_CASE("rt capacity: past the budget a frame drops whole instances and costs only shadows") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return;
  }
  if (!traces(device)) {
    MESSAGE("no cluster acceleration structures or ray queries: nothing to size");
    return;
  }
  run_starved(device);
  device.destroy();
}

namespace {

void run_starved(const gfx::Device& device) {
  std::string error;
  // The frame's own builds past their budget; the cache's references have a ceiling of their own
  // (`renderer.rt.reference_mib`), which the grid's cut is nowhere near.
  ScopedTunable per_frame("renderer.rt.cache", "false");
  RenderSettings settings;
  settings.raster = RasterMode::Hardware;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;  // the sun alone, which is what the shadow view shows
  // A quarter-pixel threshold and a camera among the instances: a cut of several hundred clusters,
  // which is several times what the budget below holds.
  settings.lod_px = 0.25f;
  Rig full;
  REQUIRE_MESSAGE(full.build(device, settings, error), error);
  // One mebibyte is about 165 clusters of the driver's worst case: well under what the grid wants
  // up close, so the frame keeps the instances that fit and drops the rest.
  settings.rt_budget_mib = 1;
  Rig starved;
  REQUIRE_MESSAGE(starved.build(device, settings, error), error);
  REQUIRE(starved.scene.rt_capacity_limit() < starved.scene.rt_union_clusters());

  const f32 distance = 0.8f;
  const u32 shadow_view = static_cast<u32>(gfx::ResolveMode::Shadow);
  CapturedFrame a;
  CapturedFrame b;
  for (u32 f = 0; f < 6; ++f) {
    REQUIRE_MESSAGE(full.renderer.render_offscreen(frame_at(full.data, distance, f), &error),
                    error);
    REQUIRE_MESSAGE(starved.renderer.render_offscreen(frame_at(starved.data, distance, f), &error),
                    error);
  }
  REQUIRE_MESSAGE(full.renderer.capture(frame_at(full.data, distance, 6, shadow_view),
                                        {.color = true, .ids = true}, a, &error),
                  error);
  REQUIRE_MESSAGE(starved.renderer.capture(frame_at(starved.data, distance, 6, shadow_view),
                                           {.color = true, .ids = true}, b, &error),
                  error);
  const RtStats& rt = starved.renderer.stats().rt;
  MESSAGE("budget of " << rt.limit << " clusters against " << rt.wanted << " wanted: built "
                       << rt.built << ", " << rt.overflow_frames << " frames dropped "
                       << rt.dropped_instances << " instances' drawn clusters and "
                       << rt.dropped_caster_instances << " instances' casters");
  REQUIRE(rt.wanted > rt.limit);  // the case is about a frame past its budget
  CHECK(rt.built <= rt.limit);
  CHECK(rt.capacity == rt.limit);
  CHECK(rt.overflow_frames > 0);
  CHECK(rt.dropped_instances + rt.dropped_caster_instances > 0);
  // G133: the drop sums take each frame once. The starved renderer drew seven frames, each waited
  // for (six `render_offscreen` and the capture's), and each wants the same cut past the same
  // budget; a waited-for frame was folded when it finished and again when its slot came round, so
  // the sums said up to twice as many frames as were drawn.
  CHECK(rt.overflow_frames == 7);
  // The surfaces are the rasterizer's and did not change; the shadows lost casters, so no pixel
  // is in shadow that the full chain left lit.
  REQUIRE(a.ids.size() == b.ids.size());
  u32 id_differences = 0;
  for (u32 i = 0; i < a.ids.size(); ++i)
    id_differences += a.ids[i] != b.ids[i] ? 1u : 0u;
  CHECK(id_differences == 0);
  u32 shadowed_full = 0;
  u32 shadowed_starved = 0;
  u32 gained = 0;
  for (u32 p = 0; p < k_width * k_height; ++p) {
    const bool sa = a.color[u64{p} * 4] == 0;
    const bool sb = b.color[u64{p} * 4] == 0;
    shadowed_full += sa ? 1u : 0u;
    shadowed_starved += sb ? 1u : 0u;
    gained += sb && !sa ? 1u : 0u;
  }
  MESSAGE("shadowed pixels: " << shadowed_full << " with the whole chain, " << shadowed_starved
                              << " past the budget");
  CHECK(gained == 0);
  CHECK(shadowed_starved <= shadowed_full);
}

}  // namespace

// **Past the budget the kept set is a function of the placements** (R174; renderer.md, "Past the
// capacity, by size on screen"): the grid's nine instances listed in two orders — the loader's
// and its reverse, every instance's pairs moved with it — and drawn past the starved case's budget
// trace the same picture, on the ray path (where a dropped instance is a hole) and under traced
// shadows. What it compares is waited-for frames, and only once both runs stand at one capacity
// and one limit: the guarantee is stated at one capacity. The ids name an instance by its place in
// the list, so they are compared through the reversal. A pixel the two orders already part on at a
// chain that holds everything (a tie at equal depth goes to the larger pair, and the pairs moved)
// is left out and counted; past the budget no other pixel may differ. This holds what the walk's
// "two runs drop the same instances" case held, with the order changed between the runs.
TEST_CASE("rt chain: past the budget the traced picture follows the placement, not the order") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  ScopedTunable per_frame("renderer.rt.cache", "false");  // the frame's own builds past the budget
  for (const RasterMode raster : {RasterMode::RayTrace, RasterMode::Hardware}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    settings.lod_px = 0.25f;  // the starved case's cut: several times what 1 MiB holds
    const f32 distance = 0.8f;
    // One order's waited-for frame at a budget (0: the device's, which holds the scene).
    const auto shoot = [&](u32 mib, bool reversed, CapturedFrame& out, RtStats& rt) {
      settings.rt_budget_mib = mib;
      Rig rig;
      REQUIRE_MESSAGE(rig.build(device, settings, error, terrain_grid(), reversed), error);
      for (u32 f = 0; f < 6; ++f) {
        REQUIRE_MESSAGE(rig.renderer.render_offscreen(frame_at(rig.data, distance, f), &error),
                        error);
      }
      REQUIRE_MESSAGE(rig.renderer.capture(frame_at(rig.data, distance, 6),
                                           {.color = true, .ids = true}, out, &error),
                      error);
      REQUIRE(out.color.size() == u64{k_width} * k_height * 4);
      REQUIRE(out.ids.size() == u64{k_width} * k_height * k_id_words);
      rt = rig.renderer.stats().rt;
    };
    // Pixel by pixel through the reversal: colour, and the ids with the instance word mapped.
    constexpr u32 k_grid_instances = 9;
    const auto parts = [&](const CapturedFrame& a, const CapturedFrame& b, u32 p) {
      for (u32 c = 0; c < 4; ++c)
        if (a.color[u64{p} * 4 + c] != b.color[u64{p} * 4 + c]) return true;
      const u32* ia = a.ids.data() + u64{p} * k_id_words;
      const u32* ib = b.ids.data() + u64{p} * k_id_words;
      const u32 mapped = ib[0] < k_grid_instances ? k_grid_instances - 1 - ib[0] : ib[0];
      return ia[0] != mapped || ia[1] != ib[1] || ia[2] != ib[2];
    };
    CapturedFrame whole[2];
    RtStats whole_rt[2];
    for (u32 order = 0; order < 2; ++order)
      shoot(0, order != 0, whole[order], whole_rt[order]);
    // Past one, two and three mebibytes: at one the first instance in key order wants more than
    // the whole capacity and the frame keeps nothing (renderer.md, "A cut can keep nothing at a
    // small named budget"; the device's first run of this case), so the comparison is made at each
    // and at least one of them must keep something.
    u32 past = 0;
    u32 kept = 0;
    for (const u32 mib : {1u, 2u, 3u}) {
      CapturedFrame shots[2];
      RtStats rt[2];
      for (u32 order = 0; order < 2; ++order)
        shoot(mib, order != 0, shots[order], rt[order]);
      REQUIRE(rt[0].capacity == rt[1].capacity);
      REQUIRE(rt[0].limit == rt[1].limit);
      if (rt[0].wanted <= rt[0].limit) {
        MESSAGE(std::string(raster_name(raster))
                << " at " << mib << " MiB: " << rt[0].wanted << " wanted fit " << rt[0].limit);
        continue;
      }
      ++past;
      kept += rt[0].built > 0 ? 1u : 0u;
      for (const RtStats& r : rt) {
        CHECK(r.overflow_frames > 0);
        CHECK(r.built <= r.capacity);
      }
      CHECK(rt[0].wanted == rt[1].wanted);
      CHECK(rt[0].built == rt[1].built);
      CHECK(rt[0].dropped_instances == rt[1].dropped_instances);
      CHECK(rt[0].dropped_caster_instances == rt[1].dropped_caster_instances);
      u32 tied = 0;
      u32 parted = 0;
      for (u32 p = 0; p < k_width * k_height; ++p) {
        if (parts(whole[0], whole[1], p)) {
          ++tied;
          continue;
        }
        parted += parts(shots[0], shots[1], p) ? 1u : 0u;
      }
      MESSAGE(std::string(raster_name(raster))
              << " at " << mib << " MiB: capacity " << rt[0].capacity << " of " << rt[0].wanted
              << " wanted, built " << rt[0].built << " in both orders ("
              << (rt[0].capacity > 0 ? 100 * rt[0].built / rt[0].capacity : 0)
              << "% of the capacity); " << rt[0].dropped_instances << " drawn and "
              << rt[0].dropped_caster_instances << " casters' instances dropped over the run; "
              << parted << " pixels part past the budget, " << tied
              << " already parted at a whole chain");
      CHECK(parted == 0);
      CHECK(tied * 100 <= k_width * k_height);  // ties at equal depth are a seam, not the picture
    }
    CHECK(past > 0);  // the case is about frames past the budget
    CHECK(kept > 0);  // and about a kept set that is not empty
  }
  device.destroy();
}

// ---- the resident cluster structure cache (renderer.md, "The resident cluster structure cache";
// R101) ----------------------------------------------------------------------------------------

namespace {

struct Pictures {
  u32 colour = 0;
  u32 ids = 0;
};

Pictures compare(const CapturedFrame& a, const CapturedFrame& b) {
  Pictures out;
  REQUIRE(a.color.size() == b.color.size());
  REQUIRE(a.ids.size() == b.ids.size());
  for (u32 i = 0; i < a.color.size(); ++i)
    out.colour += a.color[i] != b.color[i] ? 1u : 0u;
  for (u32 i = 0; i < a.ids.size(); ++i)
    out.ids += a.ids[i] != b.ids[i] ? 1u : 0u;
  return out;
}

}  // namespace

// The grid is nine instances of one rigid heightfield, so with the cache every structure a frame
// traces is a cached one: the frame builds no CLAS of its own, a cluster is built the first frame
// any instance draws it, and a second flight over the same cuts builds nothing at all. Against
// the per-frame build of the same cuts (`renderer.rt.cache=false`) the traced shadows of the mesh
// path and the ray path's picture are the same bytes, colour and ids, at every stop.
TEST_CASE("rt cache: rigid structures built once trace the per-frame build's bytes") {
  ScopedTunable on("renderer.rt.cache", "true");  // whatever the default (true since R106)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  for (const RasterMode raster : {RasterMode::Hardware, RasterMode::RayTrace}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    Rig per_frame;
    {
      ScopedTunable off("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(per_frame.build(device, settings, error), error);
    }
    Rig cached;
    REQUIRE_MESSAGE(cached.build(device, settings, error), error);
    REQUIRE(cached.scene.rt_cache());
    REQUIRE_FALSE(per_frame.scene.rt_cache());
    const f32 distances[] = {9.0f, 1.4f, 0.8f, 5.0f};
    u64 frame_index = 0;
    u64 built_first = 0;
    // **The same thing frame by frame, as the record says it** (R444): of the five frames a stop
    // draws, the first after the camera's cut builds the cut's misses into the cache and no other
    // builds any, and no frame overflows. Read off each frame's own record when its slot comes
    // round, two frames later, by the frame's number. Fails where a held cut builds past its first
    // frame, and where a word of another frame, or the run's sum, is put in the record.
    constexpr u64 k_stop_frames = 5;
    u64 built_at_cuts = 0;
    u32 held_records = 0;
    const auto read_record = [&] {
      const FrameStats& last = cached.renderer.stats().last;
      if (cached.renderer.stats().folded == 0) return;
      const scene::FrameRecord record = frame_record(last, 0, 0, 0.0);
      CHECK(record.rt_cache_overflow == 0);
      CHECK(record.rt_cache_unbuilt == 0);
      if (last.frame % k_stop_frames == 0) {
        built_at_cuts += record.rt_cache_built;
      } else {
        ++held_records;
        CHECK(record.rt_cache_built == 0);
      }
    };
    for (u32 flight = 0; flight < 2; ++flight) {
      const u64 before = cached.renderer.stats().rt.cache_built_total;
      Pictures differ;
      for (const f32 distance : distances) {
        for (u32 k = 0; k < 3; ++k, ++frame_index) {
          REQUIRE_MESSAGE(per_frame.renderer.render_offscreen(
                              frame_at(per_frame.data, distance, frame_index), &error),
                          error);
          REQUIRE_MESSAGE(cached.renderer.render_offscreen(
                              frame_at(cached.data, distance, frame_index), &error),
                          error);
          // No rigid cluster is built per frame: everything this grid traces is the cache's.
          CHECK(cached.renderer.stats().rt.built == 0);
          CHECK(cached.renderer.stats().rt.references > 0);
          read_record();
        }
        for (const u32 view : {~u32{0}, static_cast<u32>(gfx::ResolveMode::Shadow)}) {
          CapturedFrame a;
          CapturedFrame b;
          REQUIRE_MESSAGE(
              per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index, view),
                                         {.color = true, .ids = true}, a, &error),
              error);
          REQUIRE_MESSAGE(
              cached.renderer.capture(frame_at(cached.data, distance, frame_index, view),
                                      {.color = true, .ids = true}, b, &error),
              error);
          read_record();
          ++frame_index;
          const Pictures d = compare(a, b);
          differ.colour += d.colour;
          differ.ids += d.ids;
        }
      }
      const RtStats& rt = cached.renderer.stats().rt;
      const u64 built = rt.cache_built_total - before;
      if (flight == 0) built_first = built;
      MESSAGE(std::string(raster_name(raster))
              << " flight " << flight << ": " << built << " structures built into the cache ("
              << rt.cache_occupied << " of " << rt.cache_slots << " slots, " << rt.cache_clusters
              << " clusters of " << rt.cache_meshes << " meshes), " << rt.references
              << " references the last frame, " << rt.cache_evictions << " evictions; "
              << differ.colour << " colour bytes and " << differ.ids
              << " id words differ from the per-frame build, which built "
              << per_frame.renderer.stats().rt.built << " the last frame");
      CHECK(differ.colour == 0);
      CHECK(differ.ids == 0);
      CHECK(rt.cache_overflow == 0);
      CHECK(rt.cache_evictions == 0);
      if (flight == 0) {
        CHECK(built > 0);
      } else {
        CHECK(built == 0);  // nothing new entered the cut: the second flight builds nothing
      }
    }
    CHECK(built_first <= cached.scene.rt_cache_slots());
    CHECK(built_at_cuts > 0);  // R444: the records' share of the first flight's builds
    CHECK(held_records > 0);
  }
  device.destroy();
}

// **Thousands of small rigid instances** (R143; renderer.md, "The bottom-level build is over what
// the frame drew"): 10,000 instances of one 512-triangle mesh, the shape of a wall's stones. Every
// one the picture shows is traced — the ray path's ids are the cached chain's and the per-frame
// build's, word for word — none is dropped, the chain's memory is stated, and **the bottom-level
// build is over the instances the frame draws, not over the scene's**: from a camera that sees a
// corner of the field it builds a structure for each instance in view and no more, where until
// R143 the build was handed a record for every instance slot every frame (about 10 ns each on the
// RTX 5090: 2.17 ms a frame on the forest proof of concept's 219,166 slots). On main this fails to
// compile for `blas_built`, which is the point: the count did not exist, it was the slots.
TEST_CASE("rt chain: thousands of small rigid instances build what the frame draws, all traced") {
  ScopedTunable on("renderer.rt.cache", "true");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  SceneDesc stones;
  stones.meshes.push_back("");
  stones.heightfield_grid = 17;  // 512 triangles: a handful of clusters and the levels above them
  stones.grid_instances = 100;   // 10,000 instances
  stones.cache = false;
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::Off;  // primary rays alone: what is built is what is drawn
  settings.lights = false;
  {  // the rigs are gone before the device they were made on
    Rig per_frame;
    {
      ScopedTunable off("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(per_frame.build(device, settings, error, stones), error);
    }
    Rig cached;
    REQUIRE_MESSAGE(cached.build(device, settings, error, stones), error);
    REQUIRE(cached.scene.rt_cache());
    const u32 instances = cached.scene.instance_count();
    REQUIRE(instances == 10000u);
    u64 frame_index = 0;
    // Far: the whole field in view. Near: a corner of it.
    for (const f32 distance : {2.5f, 0.12f}) {
      for (u32 k = 0; k < 3; ++k, ++frame_index) {
        REQUIRE_MESSAGE(per_frame.renderer.render_offscreen(
                            frame_at(per_frame.data, distance, frame_index), &error),
                        error);
        REQUIRE_MESSAGE(
            cached.renderer.render_offscreen(frame_at(cached.data, distance, frame_index), &error),
            error);
      }
      CapturedFrame a;
      CapturedFrame b;
      REQUIRE_MESSAGE(per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index),
                                                 {.color = true, .ids = true}, a, &error),
                      error);
      REQUIRE_MESSAGE(
          cached.renderer.capture(frame_at(cached.data, distance, frame_index),
                                  {.color = true, .ids = true, .depth = true}, b, &error),
          error);
      ++frame_index;
      const Pictures differ = compare(a, b);
      // The instances the picture shows: the first id word of every covered pixel.
      Vector<u8> shown(instances, u8{0});
      u32 shown_count = 0;
      REQUIRE(b.ids.size() == u64{b.depth.size()} * k_id_words);
      for (u32 p = 0; p < b.depth.size(); ++p) {
        if (b.depth[p] == 0.0f) continue;
        const u32 instance = b.ids[u64{p} * k_id_words];
        if (instance < instances && shown[instance] == 0) {
          shown[instance] = 1;
          ++shown_count;
        }
      }
      for (const Rig* rig : {&per_frame, &cached}) {
        const RtStats& rt = rig->renderer.stats().rt;
        MESSAGE(std::string(rig == &cached ? "cached" : "per frame")
                << " at " << distance << " radii: " << shown_count << " of " << instances
                << " instances in the picture, " << rt.blas_built
                << " bottom-level structures built over " << rt.instance_slots << " slots, "
                << rt.built << " cluster structures built, " << rt.references << " referenced, "
                << rt.bytes / 1024 << " KiB of chain; " << differ.colour << " colour bytes and "
                << differ.ids << " id words differ between the two");
        CHECK(rt.overflow_frames == 0);
        CHECK(rt.dropped_instances == 0);
        CHECK(rt.instance_slots == instances);
        // Every instance the picture shows has a structure, and nothing is built past the scene's.
        CHECK(rt.blas_built >= shown_count);
        CHECK(rt.blas_built <= instances);
        if (distance < 1.0f) CHECK(rt.blas_built * 2 < instances);  // a corner, not the field
      }
      CHECK(shown_count > 0);
      CHECK(differ.colour == 0);
      CHECK(differ.ids == 0);
    }
    // The cached chain builds no cluster structure of its own for them, and holds a stated memory.
    CHECK(cached.renderer.stats().rt.built == 0);
    CHECK(cached.renderer.stats().rt.bytes < u64{512} * 1024 * 1024);
  }
  device.destroy();
}

// A cache too small for the flight but not for any one frame of it: the near cut's clusters and
// the far cut's do not fit together, so each move evicts the slots the other drew least recently
// — counted — and builds its own again, and the picture is the per-frame build's throughout. The
// cache's size comes from the cuts themselves: what each one occupies alone, and together.
TEST_CASE("rt cache: a full cache evicts the least recently drawn and the picture holds") {
  ScopedTunable on("renderer.rt.cache", "true");  // whatever the default (true since R106)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  {  // the scenes and renderers go before the device they were made on
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    const f32 near_at = 0.8f;
    const f32 far_at = 9.0f;
    // What a cut occupies: the slots a fresh cache holds after drawing it (and then the other).
    const auto occupied = [&](std::initializer_list<f32> stops) {
      Rig rig;
      REQUIRE_MESSAGE(rig.build(device, settings, error), error);
      u64 index = 0;
      for (const f32 distance : stops) {
        for (u32 k = 0; k < 2; ++k, ++index)
          REQUIRE_MESSAGE(
              rig.renderer.render_offscreen(frame_at(rig.data, distance, index), &error), error);
      }
      return rig.renderer.stats().rt.cache_occupied;
    };
    const u32 near_alone = occupied({near_at});
    const u32 far_alone = occupied({far_at});
    const u32 together = occupied({near_at, far_at});
    MESSAGE("the near cut occupies " << near_alone << " slots, the far one " << far_alone
                                     << ", the two together " << together);
    REQUIRE(together > std::max(near_alone, far_alone));
    Rig per_frame;
    {
      ScopedTunable off("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(per_frame.build(device, settings, error), error);
    }
    // Room for either cut and the inactive slot 0, not for both.
    Rig small;
    {
      const std::string slots = std::to_string(std::max(near_alone, far_alone) + 1);
      ScopedTunable tight("renderer.rt.cache_slots", slots.c_str());
      REQUIRE_MESSAGE(small.build(device, settings, error), error);
    }
    REQUIRE(small.scene.rt_cache());
    REQUIRE(small.scene.rt_cache_slots() < together + 1);
    const f32 distances[] = {near_at, far_at, near_at, far_at, near_at};
    u64 frame_index = 0;
    Pictures differ;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 2; ++k, ++frame_index) {
        REQUIRE_MESSAGE(per_frame.renderer.render_offscreen(
                            frame_at(per_frame.data, distance, frame_index), &error),
                        error);
        REQUIRE_MESSAGE(
            small.renderer.render_offscreen(frame_at(small.data, distance, frame_index), &error),
            error);
      }
      CapturedFrame a;
      CapturedFrame b;
      const u32 shadow_view = static_cast<u32>(gfx::ResolveMode::Shadow);
      REQUIRE_MESSAGE(
          per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index, shadow_view),
                                     {.color = true, .ids = true}, a, &error),
          error);
      REQUIRE_MESSAGE(
          small.renderer.capture(frame_at(small.data, distance, frame_index, shadow_view),
                                 {.color = true, .ids = true}, b, &error),
          error);
      ++frame_index;
      const Pictures d = compare(a, b);
      differ.colour += d.colour;
      differ.ids += d.ids;
      const RtStats& rt = small.renderer.stats().rt;
      MESSAGE("at " << distance << " radii: " << rt.references << " references, "
                    << rt.cache_occupied << " of " << rt.cache_slots << " slots occupied, "
                    << rt.cache_evictions << " evictions and " << rt.cache_overflow
                    << " misses without room so far; " << d.colour << " colour bytes differ");
    }
    const RtStats& rt = small.renderer.stats().rt;
    CHECK(rt.cache_evictions > 0);  // the flight did not fit: the cache evicted, and counted it
    CHECK(rt.cache_overflow == 0);  // every frame on its own did
    CHECK(differ.colour == 0);
    CHECK(differ.ids == 0);
    // **The first record after a reset carries its own frame's evictions** (R444): none, at the
    // pose the cache already holds. A reset that keeps what the last fold saw of the sum records
    // that much below zero, wrapped, and is red here because the flight above evicted.
    small.renderer.reset_stats();
    for (u32 k = 0; k < 3; ++k, ++frame_index)  // the first is folded when its slot comes round
      REQUIRE_MESSAGE(
          small.renderer.render_offscreen(frame_at(small.data, near_at, frame_index), &error),
          error);
    REQUIRE(small.renderer.stats().folded == 1);
    REQUIRE(small.renderer.stats().last.submission == 0);
    CHECK(small.renderer.stats().rt.cache_evictions == 0);
    CHECK(frame_record(small.renderer.stats().last, 0, 0, 0.0).rt_cache_evicted == 0);
  }
  device.destroy();
}

// **The cache's two slot classes** (R268; renderer.md, "The cache's slots by size"): with
// `renderer.rt.cache_small_triangles` between the scene's smallest and largest cluster, both
// classes hold slots, the flight evicts and overflows, and every picture is the one-size cache's
// and the per-frame build's, colour and ids, word for word. On a classed cache with room, a frame
// that misses nothing after one that missed builds nothing (`cache_misses`, `cache_built` 0). Which
// class a miss went to is not read back: no counter is kept per class. Off (0) is the one-size
// cache, which the other cases here hold to today's bytes.
TEST_CASE("rt cache: two slot classes trace the one-size cache's picture") {
  ScopedTunable on("renderer.rt.cache", "true");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  {  // the scenes and renderers go before the device they were made on
    RenderSettings settings;
    settings.raster = RasterMode::Hardware;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    const f32 near_at = 0.8f;
    const f32 far_at = 9.0f;
    Rig per_frame;
    {
      ScopedTunable off("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(per_frame.build(device, settings, error), error);
    }
    // The bound: halfway between the scene's smallest and largest cluster, so each class has some.
    u32 fewest = ~0u;
    u32 most = 0;
    for (const geometry::ClusterDesc& cluster : per_frame.data.lod.mesh.clusters) {
      fewest = std::min<u32>(fewest, cluster.triangle_count);
      most = std::max<u32>(most, cluster.triangle_count);
    }
    MESSAGE("the scene's clusters hold " << fewest << " to " << most << " triangles");
    REQUIRE(fewest < most);
    const std::string bound = std::to_string((fewest + most) / 2);
    // Room for under half the near cut: both classes evict, and the first frame overflows.
    u32 near_alone = 0;
    {
      Rig probe;
      REQUIRE_MESSAGE(probe.build(device, settings, error), error);
      for (u64 index = 0; index < 2; ++index)
        REQUIRE_MESSAGE(
            probe.renderer.render_offscreen(frame_at(probe.data, near_at, index), &error), error);
      near_alone = probe.renderer.stats().rt.cache_occupied;
    }
    REQUIRE(near_alone > 8);
    const std::string slots = std::to_string(near_alone / 2);
    Rig one_size;
    Rig classed;
    {
      ScopedTunable tight("renderer.rt.cache_slots", slots.c_str());
      REQUIRE_MESSAGE(one_size.build(device, settings, error), error);
      ScopedTunable two("renderer.rt.cache_small_triangles", bound.c_str());
      REQUIRE_MESSAGE(classed.build(device, settings, error), error);
    }
    REQUIRE(classed.scene.rt_cache());
    REQUIRE(classed.scene.rt_cache_small_slots() >= 2);  // both classes hold slots
    CHECK(one_size.scene.rt_cache_small_slots() == 0);
    const f32 distances[] = {near_at, far_at, near_at, far_at, near_at, near_at};
    u64 frame_index = 0;
    Pictures against_one;
    Pictures against_frame;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 2; ++k, ++frame_index) {
        for (Rig* rig : {&per_frame, &one_size, &classed})
          REQUIRE_MESSAGE(
              rig->renderer.render_offscreen(frame_at(rig->data, distance, frame_index), &error),
              error);
      }
      const u32 shadow_view = static_cast<u32>(gfx::ResolveMode::Shadow);
      CapturedFrame a;
      CapturedFrame b;
      CapturedFrame c;
      REQUIRE_MESSAGE(
          per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index, shadow_view),
                                     {.color = true, .ids = true}, a, &error),
          error);
      REQUIRE_MESSAGE(
          one_size.renderer.capture(frame_at(one_size.data, distance, frame_index, shadow_view),
                                    {.color = true, .ids = true}, b, &error),
          error);
      REQUIRE_MESSAGE(
          classed.renderer.capture(frame_at(classed.data, distance, frame_index, shadow_view),
                                   {.color = true, .ids = true}, c, &error),
          error);
      ++frame_index;
      const Pictures one = compare(b, c);
      const Pictures frame = compare(a, c);
      against_one.colour += one.colour;
      against_one.ids += one.ids;
      against_frame.colour += frame.colour;
      against_frame.ids += frame.ids;
      const RtStats& rt = classed.renderer.stats().rt;
      MESSAGE("at " << distance << " radii: " << rt.cache_misses << " misses, " << rt.cache_built
                    << " built, " << rt.cache_occupied << " slots occupied, " << rt.cache_evictions
                    << " evictions and " << rt.cache_overflow << " overflowed so far");
    }
    const RtStats& rt = classed.renderer.stats().rt;
    CHECK(rt.cache_evictions > 0);
    CHECK(rt.cache_overflow > 0);
    CHECK(against_one.colour == 0);
    CHECK(against_one.ids == 0);
    CHECK(against_frame.colour == 0);
    CHECK(against_frame.ids == 0);
    // **An idle frame after a frame that missed** builds nothing, on a classed cache with room for
    // the whole cut (the tight one above misses on every near frame): the first near frame misses
    // into the cache, the second hits every key, so it neither misses nor builds.
    Rig roomy;
    {
      ScopedTunable two("renderer.rt.cache_small_triangles", bound.c_str());
      ScopedTunable zones("renderer.frame.zones", "true");  // read when the renderer is made
      REQUIRE_MESSAGE(roomy.build(device, settings, error), error);
    }
    REQUIRE(roomy.scene.rt_cache_small_slots() >= 2);
    REQUIRE_MESSAGE(roomy.renderer.render_offscreen(frame_at(roomy.data, near_at, 0), &error),
                    error);
    const u32 first_misses = roomy.renderer.stats().rt.cache_misses;
    REQUIRE_MESSAGE(roomy.renderer.render_offscreen(frame_at(roomy.data, near_at, 1), &error),
                    error);
    const RtStats& idle = roomy.renderer.stats().rt;
    MESSAGE("the roomy cache: " << first_misses << " misses on the first frame, "
                                << idle.cache_misses << " and " << idle.cache_built
                                << " built on the second");
    CHECK(first_misses > 0);
    CHECK(idle.cache_misses == 0);
    CHECK(idle.cache_built == 0);
    CHECK(idle.cache_overflow == 0);
    // **Both classes' builds are the frame's `clas_cache`** (R444). The small class's build is a
    // timer zone of its own, "clas cache small", and until R444 no bucket read it: `clas_cache` and
    // `rt` were short by it and it stood in `unbucketed`. The first frame, which built both, is
    // folded when its slot comes round, at the third. Against the zones the timer itself lists:
    // fails without the mend at the first CHECK of the sum, by the small zone's milliseconds, and
    // at the chain's sum when only one of the two readers counts both. That the bucket is above
    // zero alone would hold nothing: the large class's zone is begun on every cached frame.
    REQUIRE_MESSAGE(roomy.renderer.render_offscreen(frame_at(roomy.data, near_at, 2), &error),
                    error);
    const FrameStats& cold = roomy.renderer.stats().last;
    REQUIRE(roomy.renderer.stats().folded == 1);
    REQUIRE(cold.submission == 0);
    // Required, never skipped: a renderer is not made without its timer, and this one lists its
    // zones, so a frame without them is a fault and not a device that cannot say.
    REQUIRE(cold.timed);
    REQUIRE(!cold.gpu.zones.empty());
    f64 large_ms = 0.0;
    f64 small_ms = 0.0;
    for (const gfx::GpuTimer::Zone& zone : cold.gpu.zones) {
      if (std::strcmp(zone.name, "clas cache") == 0) large_ms += zone.ms;
      if (std::strcmp(zone.name, "clas cache small") == 0) small_ms += zone.ms;
    }
    MESSAGE("the first frame's misses built in " << large_ms << " ms of the large class and "
                                                 << small_ms << " ms of the small, clas_cache "
                                                 << cold.gpu_clas_cache << " ms");
    CHECK(small_ms > 0.0);  // the case: the zone ran, or the sum below holds nothing
    CHECK(cold.gpu_clas_cache == doctest::Approx(large_ms + small_ms).epsilon(1e-9));
    CHECK(cold.gpu_rt == doctest::Approx(cold.gpu_rt_records + cold.gpu_rt_ranges +
                                         cold.gpu_rt_drop + cold.gpu_rt_emit + cold.gpu_clas +
                                         cold.gpu_blas + cold.gpu_tlas + cold.gpu_rt_cache +
                                         large_ms + small_ms)
                             .epsilon(1e-9));
  }
  device.destroy();
}

// The body of the case below, in a function of its own so that its scenes and renderers are gone
// before the device. `small_triangles` 0 is one slot size, a bound two classes.
static void run_cache_grown(const gfx::Device& device, u32 small_triangles) {
  std::string error;
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;
  settings.lod_px = 0.25f;  // several hundred distinct clusters up close, as the overflow case has
  const f32 distance = 0.8f;
  constexpr u32 k_cap_mib = 16;
  const std::string bound = std::to_string(small_triangles);
  ScopedTunable classes("renderer.rt.cache_small_triangles", bound.c_str());
  ScopedTunable step("renderer.rt.cache_grow_step_mib", "1");
  ScopedTunable frames("renderer.rt.cache_grow_frames", "4");
  Rig fixed;  // the one-size comparison: the cap's MiB from the load, and no growth
  Rig held;   // the small cache at the default cap
  Rig grows;  // and the same small cache let grow
  {
    ScopedTunable mib("renderer.rt.cache_mib", "16");
    REQUIRE_MESSAGE(fixed.build(device, settings, error), error);
  }
  {
    ScopedTunable mib("renderer.rt.cache_mib", "1");
    REQUIRE_MESSAGE(held.build(device, settings, error), error);
    ScopedTunable cap("renderer.rt.cache_grow_mib", "16");
    REQUIRE_MESSAGE(grows.build(device, settings, error), error);
  }
  REQUIRE(fixed.scene.rt_cache());
  REQUIRE(grows.scene.rt_cache());
  REQUIRE(grows.scene.rt_cache_ceiling_mib() == 1);
  const auto slots_of = [](const Rig& rig) {
    return rig.scene.rt_cache_slots() + rig.scene.rt_cache_small_slots();
  };
  REQUIRE((small_triangles != 0) == (grows.scene.rt_cache_small_slots() != 0));
  const u32 slots_before = slots_of(grows);
  const u64 bytes_before = grows.scene.rt_bytes();
  const u64 cache_before = grows.scene.rt_cache_bytes();

  // Frame after frame at one pose, each held to the fixed cache's: before the growth, the frame
  // that takes it with an empty cache, and the ones after, until three running overflow nothing.
  Pictures differ;
  u64 overflow_before = 0;
  u64 first_overflow = 0;
  u32 settled = 0;
  u32 drawn = 0;
  for (; drawn < 600 && settled < 3; ++drawn) {
    CapturedFrame a;
    CapturedFrame b;
    REQUIRE_MESSAGE(fixed.renderer.capture(frame_at(fixed.data, distance, drawn),
                                           {.color = true, .ids = true}, a, &error),
                    error);
    REQUIRE_MESSAGE(grows.renderer.capture(frame_at(grows.data, distance, drawn),
                                           {.color = true, .ids = true}, b, &error),
                    error);
    const Pictures d = compare(a, b);
    differ.colour += d.colour;
    differ.ids += d.ids;
    const RtStats& rt = grows.renderer.stats().rt;
    const u64 overflow = rt.cache_overflow - overflow_before;
    overflow_before = rt.cache_overflow;
    if (drawn == 0) first_overflow = overflow;
    settled = rt.cache_grows > 0 && overflow == 0 ? settled + 1 : 0;
  }
  const RtStats& rt = grows.renderer.stats().rt;
  MESSAGE("small_triangles " << small_triangles << ": " << slots_before << " slots under 1 MiB, "
                             << first_overflow << " misses past them on the first frame; "
                             << rt.cache_grows << " growths to " << rt.cache_ceiling_mib << " MiB, "
                             << slots_of(grows) << " slots, after " << drawn << " frames; "
                             << differ.colour << " colour bytes and " << differ.ids
                             << " id words differ from the fixed cache's");
  CHECK(fixed.renderer.stats().rt.cache_overflow == 0);  // the cap is room for this pose
  CHECK(fixed.renderer.stats().rt.cache_grows == 0);
  CHECK(first_overflow > 0);  // the case: the small cache overflows
  CHECK(rt.cache_grows > 0);
  CHECK(rt.cache_grows_refused == 0);
  CHECK(settled == 3);  // it reached a cache that overflows nothing
  CHECK(rt.cache_ceiling_mib > 1);
  CHECK(rt.cache_ceiling_mib <= k_cap_mib);
  CHECK(slots_of(grows) > slots_before);
  CHECK(rt.built == 0);        // nothing is left for the frame's own set
  CHECK(rt.cache_built == 0);  // nor for the cache, at a pose that stands
  CHECK(differ.colour == 0);
  CHECK(differ.ids == 0);
  // The scene's own count of its bytes moved with the cache.
  CHECK(grows.scene.rt_cache_bytes() > cache_before);
  CHECK(grows.scene.rt_bytes() > grows.scene.rt_cache_bytes());
  MESSAGE("the cache " << cache_before << " -> " << grows.scene.rt_cache_bytes()
                       << " bytes, the chain with it " << bytes_before << " -> "
                       << grows.scene.rt_bytes());

  // **The default cap**: the same overflow for ten times the frames a growth would take, and the
  // cache is the one the load made.
  for (u32 f = 0; f < 40; ++f)
    REQUIRE_MESSAGE(held.renderer.render_offscreen(frame_at(held.data, distance, f), &error),
                    error);
  const RtStats& still = held.renderer.stats().rt;
  CHECK(still.cache_overflow > 0);
  CHECK(still.cache_grows == 0);
  CHECK(still.cache_grows_refused == 0);
  CHECK(still.cache_ceiling_mib == 1);
  CHECK(slots_of(held) == slots_before);
  CHECK(held.scene.rt_cache_bytes() == cache_before);
}

// **The cache grown from use** (R268; renderer.md, "The cache grown from use"): a cache of 1 MiB
// that a pose overflows on every frame, let grow to 16, grows until the pose overflows nothing and
// builds nothing, and on every frame of it — before, the one that swaps in an empty cache, and
// after — the ray path's colour and ids are word for word those of a cache made at 16 MiB. The same
// small cache at the default cap overflows on and stays the size the load made. With one slot size
// and with two classes.
TEST_CASE("rt cache: a cache that overflows grows, and traces the fixed cache's picture") {
  ScopedTunable on("renderer.rt.cache", "true");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  // The classes' bound: halfway between the scene's smallest and largest cluster, as above.
  SceneData data;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  u32 fewest = ~0u;
  u32 most = 0;
  for (const geometry::ClusterDesc& cluster : data.lod.mesh.clusters) {
    fewest = std::min<u32>(fewest, cluster.triangle_count);
    most = std::max<u32>(most, cluster.triangle_count);
  }
  REQUIRE(fewest < most);
  run_cache_grown(device, 0);
  run_cache_grown(device, (fewest + most) / 2);
  device.destroy();
}

// **A frame that wants more than the cache holds** (R114): the case the eviction test does not
// cover. One frame's cut has more distinct cached clusters than the cache has slots, so no eviction
// makes room — the forest proof of concept's v24 walk, whose 53,000 to 55,000 cached clusters a
// frame met 43,690 slots and flickered as the overflow pointed a different set at the inactive slot
// every frame. The clusters the cache cannot place are built in the frame's own set and referenced
// from there: the picture is the per-frame build's, colour and ids, frame after frame, on the ray
// path (where a missing structure is a hole in the ids) and under traced shadows, and
// `cache_overflow` counts what the cache kept out.
TEST_CASE("rt cache: a frame wanting more than the cache holds builds the rest itself") {
  ScopedTunable on("renderer.rt.cache", "true");  // whatever the default (true since R106)
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  for (const RasterMode raster : {RasterMode::RayTrace, RasterMode::Hardware}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    settings.lights = false;
    // A quarter-pixel threshold up close: a cut of several hundred distinct clusters (the starved
    // budget case's), against a cache of a few hundred slots.
    settings.lod_px = 0.25f;
    constexpr u32 k_slots = 200;
    Rig per_frame;
    {
      ScopedTunable off("renderer.rt.cache", "false");
      REQUIRE_MESSAGE(per_frame.build(device, settings, error), error);
    }
    Rig small;
    {
      ScopedTunable tight("renderer.rt.cache_slots", std::to_string(k_slots).c_str());
      REQUIRE_MESSAGE(small.build(device, settings, error), error);
    }
    REQUIRE(small.scene.rt_cache());
    REQUIRE(small.scene.rt_cache_slots() == k_slots);
    const f32 distance = 0.8f;
    const u32 shadow_view = static_cast<u32>(gfx::ResolveMode::Shadow);
    const u32 view = raster == RasterMode::RayTrace ? ~u32{0} : shadow_view;
    u64 frame_index = 0;
    REQUIRE_MESSAGE(per_frame.renderer.render_offscreen(
                        frame_at(per_frame.data, distance, frame_index), &error),
                    error);
    REQUIRE_MESSAGE(
        small.renderer.render_offscreen(frame_at(small.data, distance, frame_index), &error),
        error);
    ++frame_index;
    // Two frames running, each against the per-frame build of the same cut: an overflow that drew
    // a different set as nothing each frame differs in both.
    Pictures differ;
    for (u32 f = 0; f < 2; ++f, ++frame_index) {
      CapturedFrame a;
      CapturedFrame b;
      REQUIRE_MESSAGE(
          per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index, view),
                                     {.color = true, .ids = true}, a, &error),
          error);
      REQUIRE_MESSAGE(small.renderer.capture(frame_at(small.data, distance, frame_index, view),
                                             {.color = true, .ids = true}, b, &error),
                      error);
      const Pictures d = compare(a, b);
      differ.colour += d.colour;
      differ.ids += d.ids;
      const RtStats& rt = small.renderer.stats().rt;
      MESSAGE(std::string(raster_name(raster))
              << " frame " << f << ": " << rt.references << " references, " << rt.cache_misses
              << " misses, " << rt.cache_occupied << " of " << rt.cache_slots
              << " slots occupied, the frame built " << rt.built << " of " << rt.wanted
              << " itself; " << rt.cache_overflow << " misses without a slot so far; " << d.colour
              << " colour bytes and " << d.ids << " id words differ");
    }
    const RtStats& rt = small.renderer.stats().rt;
    CHECK(rt.cache_overflow > 0);  // the case: more new clusters than the cache has slots
    CHECK(rt.built > 0);           // ... which the frame built itself
    CHECK(rt.built == rt.wanted);  // ... all of them: the frame's own set had the room
    CHECK(differ.colour == 0);
    CHECK(differ.ids == 0);
    // **Each frame's record says its own overflow, and the run's is their sum** (R444). A slot the
    // frame drew is never evicted, so a held pose overflows by the same count every frame: the
    // distinct structures it asks for, which a cache with room for all of them holds, less the
    // slots past the inactive slot 0. The records are read two frames after their submission, and
    // their sum is compared with the run's as it stood when that frame was waited for. Fails where
    // the record carries the run's sum, a word of another frame's or the misses; the sum fails too
    // where a frame is summed and not recorded, or after a reset recorded and not summed.
    u32 distinct = 0;
    {
      Rig roomy;
      REQUIRE_MESSAGE(roomy.build(device, settings, error), error);
      for (u64 index = 0; index < 2; ++index)
        REQUIRE_MESSAGE(
            roomy.renderer.render_offscreen(frame_at(roomy.data, distance, index), &error), error);
      REQUIRE(roomy.renderer.stats().rt.cache_overflow == 0);
      distinct = roomy.renderer.stats().rt.cache_occupied;
    }
    REQUIRE(distinct > k_slots - 1);
    Rig held;
    {
      ScopedTunable tight("renderer.rt.cache_slots", std::to_string(k_slots).c_str());
      REQUIRE_MESSAGE(held.build(device, settings, error), error);
    }
    constexpr u32 k_held = 8;
    u64 index = 0;
    for (; index < 2; ++index)  // cold: the slots fill, and the frame's own set has its room
      REQUIRE_MESSAGE(held.renderer.render_offscreen(frame_at(held.data, distance, index), &error),
                      error);
    held.renderer.reset_stats();
    // And again after two settled frames, one a slot, numbered 0 and 1: the slots have then last
    // summed the very numbers the next two frames carry, however often a cold frame was drawn. A
    // reset that keeps a slot's last number leaves both of those frames out of the run's sum.
    for (; index < 4; ++index)
      REQUIRE_MESSAGE(held.renderer.render_offscreen(frame_at(held.data, distance, index), &error),
                      error);
    held.renderer.reset_stats();
    u64 summed = 0;
    u64 run_after[k_held] = {};
    for (u32 f = 0; f < k_held; ++f, ++index) {
      REQUIRE_MESSAGE(held.renderer.render_offscreen(frame_at(held.data, distance, index), &error),
                      error);
      run_after[f] = held.renderer.stats().rt.cache_overflow;
      if (held.renderer.stats().folded == 0) continue;
      const FrameStats& last = held.renderer.stats().last;
      REQUIRE(last.submission == u64{f} - 2);  // one submission a frame: nothing was drawn twice
      const scene::FrameRecord record = frame_record(last, 0, 0, 0.0);
      CHECK(record.rt_cache_overflow == distinct - (k_slots - 1));
      CHECK(record.rt_cache_unbuilt == 0);  // the frame's own set held them
      CHECK(record.rt_cache_built == 0);    // and the slots kept what the first frame put there
      summed += record.rt_cache_overflow;
      CHECK(summed == run_after[last.submission]);
    }
    MESSAGE(std::string(raster_name(raster))
            << " held: " << distinct << " distinct structures over " << k_slots - 1
            << " usable slots, " << summed << " overflowed over the frames recorded");
    CHECK(summed > 0);
  }
  device.destroy();
}

// Among a frame's cache misses the drawn ones are offered a slot and the frame's room before any
// caster's (R264; renderer.md, "What a frame does with a miss the cache cannot place"): with the
// slots a third of the frame's room short of the drawn cut and the chain's budget at 1 MiB, the
// drawn misses past the slots take the room first and the casters' misses find too little of it
// and draw nothing, while the traced picture's ids are still the per-frame build's. The city's
// starved walk (reflect_city_tests.cpp) holds the same along a walk; this holds it in seconds. In a
// function of its own so that its scenes and renderers are gone before the device.
static void run_drawn_first(const gfx::Device& device) {
  std::string error;
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  settings.lights = false;
  settings.lod_px = 0.25f;
  const f32 distance = 0.8f;
  Rig per_frame;
  {
    ScopedTunable off("renderer.rt.cache", "false");
    REQUIRE_MESSAGE(per_frame.build(device, settings, error), error);
  }
  u64 frame_index = 0;
  REQUIRE_MESSAGE(
      per_frame.renderer.render_offscreen(frame_at(per_frame.data, distance, frame_index), &error),
      error);
  const u32 drawn = per_frame.renderer.stats().visible_pairs();
  const u32 casters = per_frame.renderer.stats().shadow_casters;
  const u64 bytes = per_frame.renderer.stats().rt.bytes_per_cluster;
  REQUIRE(drawn > 0);
  REQUIRE(bytes > 0);
  // The frame's room at 1 MiB, and the slots a third of it short of the drawn cut.
  const u32 room = static_cast<u32>((u64{1} << 20) / bytes);
  const u32 slots = drawn > room / 3 + 1 ? drawn - room / 3 : 1u;
  RenderSettings short_settings = settings;
  short_settings.rt_budget_mib = 1;
  Rig starved;
  {
    ScopedTunable tight("renderer.rt.cache_slots", std::to_string(slots).c_str());
    REQUIRE_MESSAGE(starved.build(device, short_settings, error), error);
  }
  if (!starved.scene.rt_cache()) {
    MESSAGE("this device has no resident cluster cache");
    return;
  }
  REQUIRE_MESSAGE(
      starved.renderer.render_offscreen(frame_at(starved.data, distance, frame_index), &error),
      error);
  ++frame_index;
  u64 ids = 0;
  for (u32 f = 0; f < 2; ++f, ++frame_index) {
    CapturedFrame a;
    CapturedFrame b;
    REQUIRE_MESSAGE(per_frame.renderer.capture(frame_at(per_frame.data, distance, frame_index),
                                               {.color = true, .ids = true}, a, &error),
                    error);
    REQUIRE_MESSAGE(starved.renderer.capture(frame_at(starved.data, distance, frame_index),
                                             {.color = true, .ids = true}, b, &error),
                    error);
    ids += compare(a, b).ids;
  }
  const RtStats& rt = starved.renderer.stats().rt;
  MESSAGE("drawn " << drawn << ", casters " << casters << ", room at 1 MiB " << room
                   << "; the cache's " << rt.cache_slots << " slots, the frame's capacity "
                   << rt.capacity << " of " << rt.limit << "; misses without a slot "
                   << rt.cache_overflow << ", of them drew nothing " << rt.cache_unbuilt << "; "
                   << ids << " id words differ");
  CHECK(rt.cache_overflow > rt.cache_unbuilt);  // drawn misses past the slots took the room
  CHECK(rt.cache_unbuilt > 0);  // the casters' misses had neither a slot nor room left
  CHECK(ids == 0);              // ... and the picture kept every drawn cluster
  // The two counts of one frame, each its own (R444): the first frame's record, folded at the
  // third. Fails with the two words swapped, and with either left out of the record.
  REQUIRE(starved.renderer.stats().folded > 0);
  const scene::FrameRecord record = frame_record(starved.renderer.stats().last, 0, 0, 0.0);
  CHECK(record.rt_cache_overflow > record.rt_cache_unbuilt);
  CHECK(record.rt_cache_unbuilt > 0);
}

TEST_CASE("rt cache: a frame short of room draws its drawn misses before the casters'") {
  ScopedTunable on("renderer.rt.cache", "true");
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  run_drawn_first(device);
  device.destroy();
}
// ---- the resize swapped at a frame boundary (renderer.md, "The ray tracing chain's memory"; R116)

// A chain that resizes while frames are in flight — its new buffers made beside the old ones,
// swapped in at the frame boundary, the old ones freed once the frames that imported them have
// completed — draws exactly what a chain that never resizes draws, and never stops for the device
// to do it; the same chain resized by waiting (`renderer.rt.swap_resize=false`, every resize
// before R116) stops once a resize. Frames go in flight two at a time, as a window's do: the
// demand of a frame reaches the policy two frames later, so every resize here is made while the
// frames before it are still running.
TEST_CASE(
    "rt capacity: a resize swapped in while frames are in flight draws what a whole chain draws") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  // The per-frame chain: with the cache the rigid grid builds nothing per frame to resize.
  ScopedTunable per_frame("renderer.rt.cache", "false");
  for (const RasterMode raster : {RasterMode::RayTrace, RasterMode::Hardware}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    Rig whole;
    {
      ScopedTunable never("renderer.rt.shrink_seconds", "86400");
      REQUIRE_MESSAGE(whole.build(device, settings, error), error);
    }
    for (const bool swap : {true, false}) {
      CAPTURE(swap);
      // Resizing on every cut, as the frame-sized case above: no window, floor, memory of a peak
      // or headroom, and a step of 64 clusters.
      Rig moving;
      {
        ScopedTunable soon("renderer.rt.shrink_seconds", "0");
        ScopedTunable one("renderer.rt.shrink_frames", "1");
        ScopedTunable no_floor("renderer.rt.floor_pct", "0");
        ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
        ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
        ScopedTunable tight("renderer.rt.headroom_pct", "0");
        ScopedTunable fine("renderer.rt.step_clusters", "64");
        REQUIRE_MESSAGE(moving.build(device, settings, error), error);
      }
      ScopedTunable swapping("renderer.rt.swap_resize", swap ? "true" : "false");
      const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f};
      u64 frame_index = 0;
      u64 waits = 0;
      u32 resizes = 0;
      Pictures differ;
      for (const f32 distance : distances) {
        const u32 before = moving.renderer.stats().rt.grows + moving.renderer.stats().rt.shrinks;
        const u64 waited = gfx::device_waits_on_thread();
        for (u32 k = 0; k < 6; ++k, ++frame_index) {
          moving.renderer.begin_frame();
          REQUIRE_MESSAGE(moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index),
                                                       &error) != 0,
                          error);
        }
        waits += gfx::device_waits_on_thread() - waited;
        resizes += moving.renderer.stats().rt.grows + moving.renderer.stats().rt.shrinks - before;
        // The next frame with the last six still running, and the whole chain's of the same pose.
        CapturedFrame a;
        CapturedFrame b;
        REQUIRE_MESSAGE(whole.renderer.capture(frame_at(whole.data, distance, frame_index),
                                               {.color = true, .ids = true}, a, &error),
                        error);
        REQUIRE_MESSAGE(moving.renderer.capture(frame_at(moving.data, distance, frame_index),
                                                {.color = true, .ids = true}, b, &error),
                        error);
        ++frame_index;
        const Pictures d = compare(a, b);
        differ.colour += d.colour;
        differ.ids += d.ids;
      }
      MESSAGE(std::string(raster_name(raster))
              << std::string(swap ? " swapped" : " waited") << ": " << resizes
              << " resizes in flight, " << waits << " stops for the device, " << differ.colour
              << " colour bytes and " << differ.ids << " id words differ from the whole chain");
      CHECK(resizes > 0);  // the case: the chain did resize between frames in flight
      CHECK(differ.colour == 0);
      CHECK(differ.ids == 0);
      if (swap) {
        CHECK(waits == 0);  // and never waited for the device to do it
      } else {
        CHECK(waits >= resizes);  // the comparison: every waited resize stops once
      }
    }
  }
  device.destroy();
}

// **The frame's set stands in chunks** (R152; renderer.md, "The frame's set stands in chunks"): the
// layout is arithmetic. The owner's v41 walk moved between the budget's 338,072 and half of it, and
// every step made the whole set again; cut into chunks of 65,536, the way back makes four chunks
// beside the two both capacities hold, and the way down makes one.
TEST_CASE("rt capacity: a capacity is cut into chunks, and a step keeps the chunks both hold") {
  CHECK(rt_chunk_clusters(338072, 65536, 64) == 65536);
  CHECK(rt_chunk_count(338072, 65536) == 6);
  CHECK(rt_chunk_size(338072, 65536, 0) == 65536);
  CHECK(rt_chunk_size(338072, 65536, 5) == 338072 - 5 * 65536);
  CHECK(rt_chunk_size(338072, 65536, 6) == 0);
  CHECK(rt_chunk_count(172032, 65536) == 3);
  CHECK(rt_chunk_size(172032, 65536, 2) == 40960);
  CHECK(rt_chunks_kept(172032, 65536, 338072, 65536) == 2);
  CHECK(rt_chunks_kept(338072, 65536, 172032, 65536) == 2);
  // The same capacity keeps every chunk, and one that ends on a chunk's edge every whole one.
  CHECK(rt_chunks_kept(338072, 65536, 338072, 65536) == 6);
  CHECK(rt_chunks_kept(131072, 65536, 338072, 65536) == 2);
  // A capacity inside one chunk is one chunk of exactly it, the chain as it was before chunks, and
  // a step of it is made whole: a small scene's set is small, and so is its step.
  CHECK(rt_chunk_clusters(40960, 65536, 64) == 40960);
  CHECK(rt_chunk_count(40960, 40960) == 1);
  CHECK(rt_chunks_kept(40960, 40960, 12288, 12288) == 0);
  // 0 is one chunk whatever the capacity: the comparison.
  CHECK(rt_chunk_clusters(338072, 0, 64) == 338072);
  CHECK(rt_chunk_count(338072, 338072) == 1);
  // Never more chunks than the most: a capacity past it is cut into larger ones.
  const u32 union_chunk = rt_chunk_clusters(16777216, 65536, 64);
  CHECK(union_chunk == 262144);
  CHECK(rt_chunk_count(16777216, union_chunk) == 64);
  const u32 fine = rt_chunk_clusters(5000, 64, 64);
  CHECK(fine == 4096);
  CHECK(rt_chunk_count(5000, fine) == 2);
  // What the chunks hold together is the capacity.
  for (const u32 capacity : {1u, 4096u, 65536u, 65537u, 172032u, 338072u, 16777216u}) {
    const u32 chunk = rt_chunk_clusters(capacity, 65536, 64);
    u64 held = 0;
    for (u32 k = 0; k < rt_chunk_count(capacity, chunk); ++k)
      held += rt_chunk_size(capacity, chunk, k);
    CHECK(held == capacity);
    CHECK(rt_chunk_count(capacity, chunk) <= 64);
  }
}

// **A shrink the walk does not pay for** (R152): the owner's v41 walk looked at the forest, away
// and back every half minute or so, and a ten-second window halved the chain at every look away
// and grew it back at every return, 18 and 17 times. A two-minute window (`renderer.rt.
// shrink_seconds`' default since) holds the chain through looks away shorter than itself.
TEST_CASE("rt capacity: a two-minute window holds the chain between a walk's views of the forest") {
  for (const f64 seconds : {10.0, 120.0}) {
    CAPTURE(seconds);
    RtCapacityConfig config = v25_config();
    config.shrink_seconds = seconds;
    Driven drive;
    drive.policy.reset(config, 65536, 0.0);
    drive.run(200000, 10 * 60);  // the forest: one growth
    REQUIRE(drive.grows == 1);
    for (u32 look = 0; look < 8; ++look) {
      drive.run(20000, 30 * 60);  // thirty seconds at a tenth of it
      drive.run(200000, 5 * 60);  // and five back
    }
    if (seconds < 60.0) {
      CHECK(drive.shrinks == 8);  // the rule before: every look away is a shrink and a growth
      CHECK(drive.grows == 9);
    } else {
      CHECK(drive.shrinks == 0);
      CHECK(drive.grows == 1);
    }
    // And a quiet that outlasts the window still gives the memory back.
    drive.run(20000, 300 * 60);
    CHECK(drive.shrinks >= 1);
    CHECK(drive.policy.capacity() < 253952);
  }
}

// **In chunks, and stepped on the worker** (R152; renderer.md, "The frame's set stands in chunks",
// "A step is made on the worker"): the chain of the case above cut into chunks of 128 clusters, so
// its capacities span several buffers and builds, and resized on every cut — by the worker, the
// frame's thread only taking what it made, and for comparison on the frame's thread — draws what a
// chain in one buffer that never resizes draws, and never stops for the device.
TEST_CASE("rt capacity: a chain in chunks stepped on the worker draws what a whole chain draws") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  ScopedTunable per_frame("renderer.rt.cache", "false");
  for (const RasterMode raster : {RasterMode::RayTrace, RasterMode::Hardware}) {
    RenderSettings settings;
    settings.raster = raster;
    settings.shadows = ShadowMode::RayTraced;
    Rig whole;
    {
      ScopedTunable never("renderer.rt.shrink_seconds", "86400");
      ScopedTunable one_buffer("renderer.rt.chunk_clusters", "0");
      REQUIRE_MESSAGE(whole.build(device, settings, error), error);
    }
    REQUIRE(whole.scene.rt_chunk_count() == 1);
    for (const bool worker : {true, false}) {
      CAPTURE(worker);
      ScopedTunable chunked("renderer.rt.chunk_clusters", "128");
      ScopedTunable stepping("renderer.rt.step_on_worker", worker ? "true" : "false");
      Rig moving;
      {
        ScopedTunable soon("renderer.rt.shrink_seconds", "0");
        ScopedTunable one("renderer.rt.shrink_frames", "1");
        ScopedTunable no_floor("renderer.rt.floor_pct", "0");
        ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
        ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
        ScopedTunable tight("renderer.rt.headroom_pct", "0");
        ScopedTunable fine("renderer.rt.step_clusters", "64");
        REQUIRE_MESSAGE(moving.build(device, settings, error), error);
      }
      const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f};
      u64 frame_index = 0;
      u64 waits = 0;
      u32 resizes = 0;
      u32 most_chunks = 0;
      Pictures differ;
      for (const f32 distance : distances) {
        const u32 before = moving.renderer.stats().rt.grows + moving.renderer.stats().rt.shrinks;
        const u64 waited = gfx::device_waits_on_thread();
        for (u32 k = 0; k < 6; ++k, ++frame_index) {
          moving.renderer.begin_frame();
          REQUIRE_MESSAGE(moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index),
                                                       &error) != 0,
                          error);
          most_chunks = std::max(most_chunks, moving.scene.rt_chunk_count());
        }
        waits += gfx::device_waits_on_thread() - waited;
        resizes += moving.renderer.stats().rt.grows + moving.renderer.stats().rt.shrinks - before;
        CapturedFrame a;
        CapturedFrame b;
        REQUIRE_MESSAGE(whole.renderer.capture(frame_at(whole.data, distance, frame_index),
                                               {.color = true, .ids = true}, a, &error),
                        error);
        REQUIRE_MESSAGE(moving.renderer.capture(frame_at(moving.data, distance, frame_index),
                                                {.color = true, .ids = true}, b, &error),
                        error);
        most_chunks = std::max(most_chunks, moving.scene.rt_chunk_count());
        ++frame_index;
        const Pictures d = compare(a, b);
        differ.colour += d.colour;
        differ.ids += d.ids;
      }
      const u32 worker_steps = moving.renderer.stats().rt.worker_steps;
      MESSAGE(std::string(raster_name(raster))
              << std::string(worker ? " on the worker" : " on the frame's thread") << ": "
              << resizes << " resizes in flight, " << worker_steps << " of them the worker's ("
              << moving.renderer.stats().rt.worker_steps_past_budget
              << " asked past the device's budget), " << most_chunks << " chunks at the most, "
              << waits << " stops for the device, " << differ.colour << " colour bytes and "
              << differ.ids << " id words differ from the whole chain");
      CHECK(resizes > 0);
      CHECK(most_chunks > 1);  // the case: the set did stand in several buffers
      CHECK(differ.colour == 0);
      CHECK(differ.ids == 0);
      CHECK(waits == 0);
      if (worker) {
        CHECK(worker_steps > 0);
      } else {
        CHECK(worker_steps == 0);
      }
    }
  }
  device.destroy();
}

// The cache's references swap the same way (R130): each frame slot reads its own copy of the
// cache's table, so a step of the references made while frames are in flight draws what a chain
// that never steps draws and never stops for the device. Until 2026-11-03 such a step waited, 180
// to 190 ms of `begin_frame` on the owner's v27 walk; `renderer.rt.swap_references=false` is that
// rule, and stops once a step.
TEST_CASE("rt capacity: a step of the cache's references swapped in flight draws the same") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  RenderSettings settings;
  settings.raster = RasterMode::RayTrace;
  settings.shadows = ShadowMode::RayTraced;
  // Every rig goes before the device does.
  for (const bool swap : {true, false}) {
    CAPTURE(swap);
    Rig whole;
    {
      ScopedTunable never("renderer.rt.shrink_seconds", "86400");
      REQUIRE_MESSAGE(whole.build(device, settings, error), error);
    }
    Rig moving;
    {
      ScopedTunable soon("renderer.rt.shrink_seconds", "0");
      ScopedTunable one("renderer.rt.shrink_frames", "1");
      ScopedTunable no_floor("renderer.rt.floor_pct", "0");
      ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
      ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
      ScopedTunable tight("renderer.rt.headroom_pct", "0");
      ScopedTunable fine("renderer.rt.step_clusters", "64");
      ScopedTunable first("renderer.rt.initial_clusters", "64");
      REQUIRE_MESSAGE(moving.build(device, settings, error), error);
    }
    if (!moving.renderer.scene().rt_cache()) {
      MESSAGE("no cluster structure cache on this device");
      break;
    }
    ScopedTunable swapping("renderer.rt.swap_references", swap ? "true" : "false");
    const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f};
    u64 frame_index = 0;
    u64 waits = 0;
    u32 steps = 0;
    Pictures differ;
    for (const f32 distance : distances) {
      const RtStats& rt = moving.renderer.stats().rt;
      const u32 before = rt.reference_grows + rt.reference_shrinks;
      const u64 waited = gfx::device_waits_on_thread();
      for (u32 k = 0; k < 6; ++k, ++frame_index) {
        moving.renderer.begin_frame();
        REQUIRE_MESSAGE(
            moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index), &error) != 0,
            error);
      }
      waits += gfx::device_waits_on_thread() - waited;
      steps += rt.reference_grows + rt.reference_shrinks - before;
      CapturedFrame a;
      CapturedFrame b;
      REQUIRE_MESSAGE(whole.renderer.capture(frame_at(whole.data, distance, frame_index),
                                             {.color = true, .ids = true}, a, &error),
                      error);
      REQUIRE_MESSAGE(moving.renderer.capture(frame_at(moving.data, distance, frame_index),
                                              {.color = true, .ids = true}, b, &error),
                      error);
      ++frame_index;
      const Pictures d = compare(a, b);
      differ.colour += d.colour;
      differ.ids += d.ids;
    }
    MESSAGE(std::string(swap ? "swapped" : "waited")
            << ": " << steps << " reference steps in flight, " << waits << " stops for the device, "
            << differ.colour << " colour bytes and " << differ.ids << " id words differ");
    CHECK(steps > 0);  // the case: the references did step between frames in flight
    CHECK(differ.colour == 0);
    CHECK(differ.ids == 0);
    if (swap) {
      CHECK(waits == 0);  // and never waited for the device to do it
    } else {
      CHECK(waits >= steps);  // the comparison: every waited step stops once
    }
  }
  device.destroy();
}

// ---- R128: the chain's remaining hitch causes (docs/experiments/frame-hitches-2026-11-04.md) ----

namespace {

// The renderer's latency, on the CPU: the frame recorded at `t` is built against the capacity the
// policy answered after observing the frame `lag` earlier (its read-back), as `begin_frame` does
// with two frames in flight. Counts the frames whose demand passed the capacity they were built
// against, and the growths.
struct Lagged {
  RtCapacity policy;
  u32 short_frames = 0;
  u32 grows = 0;
  void run(const Vector<u32>& wanted, u32 lag = 2) {
    f64 t = 0.0;
    for (u32 f = 0; f < wanted.size(); ++f) {
      t += 1.0 / 60.0;
      if (f >= lag) {
        const u32 before = policy.capacity();
        const u32 next = policy.observe(wanted[f - lag], t);
        if (next != before) {
          grows += next > before ? 1u : 0u;
          policy.resized(next, t);
        }
      }
      short_frames += wanted[f] > policy.capacity() ? 1u : 0u;
    }
  }
};

}  // namespace

// A turn into the woods (R128): on the owner's v27 walk the demand rose by up to 38% of the
// capacity between frames, and it reaches the policy two frames late, so a growth to the demand
// plus its headroom landed behind a demand already past it and the frames between dropped
// instances. While the demand rises a growth reaches ahead by the rise times `slope_frames`, so the
// frames after it build everything they want. Without the slope (0, the rule before) the same ramp
// leaves frames short.
TEST_CASE("rt capacity: a rising demand is met without a short frame") {
  Vector<u32> wanted;
  for (u32 f = 0; f < 60; ++f)
    wanted.push_back(45000);  // a clearing, inside the first capacity and its half headroom
  // The turn: 15% of the first capacity a frame, its first two frames still inside it — no rule
  // can see those coming, since the demand reaches the policy two frames late.
  for (u32 f = 1; f <= 10; ++f)
    wanted.push_back(45000 + f * 10000);
  for (u32 f = 0; f < 60; ++f)
    wanted.push_back(145000);  // the woods
  RtCapacityConfig config = v25_config();
  config.slope_frames = 0;
  Lagged before;
  before.policy.reset(config, 65536, 0.0);
  before.run(wanted);
  config.slope_frames = 4;
  Lagged after;
  after.policy.reset(config, 65536, 0.0);
  after.run(wanted);
  MESSAGE("the ramp at a fixed headroom: " << before.short_frames << " short frames, "
                                           << before.grows << " growths; following the slope: "
                                           << after.short_frames << " short, " << after.grows
                                           << " growths");
  CHECK(before.short_frames > 0);  // the case: the rule before drops on this ramp
  CHECK(after.short_frames == 0);
  CHECK(after.policy.capacity() <= config.limit);
  // A steady demand is judged as before: no rise, no reach.
  RtCapacity steady;
  steady.reset(config, 65536, 0.0);
  CHECK(steady.observe(40000, 1.0) == 65536);
  CHECK(steady.ahead(40000) == 40000);
  CHECK(steady.ahead(50000) == 90000);          // a rise of 10,000, four frames on
  CHECK(steady.ahead(300000) == config.limit);  // never past the limit on a projection
  CHECK(steady.observe(39000, 2.0) == 65536);   // a fall is no rise
}

// A camera cut read as a trend (R599; renderer.md, "A cut read as a trend"). Three steps recorded
// at cuts between held cameras in a large world at 3840x2160 on 2026-12-31, on a chain whose limit
// was 702,404 clusters. Recorded: what each cut wanted and the capacity it was answered with, and
// for the first the demand before it and the capacity held. Worked back from the arithmetic: the
// demand before the second (3,725 to 4,543 answer 552,960) and before the third (anything to
// 105,185 answers the limit). Chosen: the capacity those two held, small enough that each cut asks
// for a step with the trend on too (under 102,884 and 220,741). Assumed: one limit for all three.
namespace {

struct Cut {
  u32 before;  // what the held camera wanted
  u32 wanted;  // what the first frame after the cut wanted
  u32 held;    // the capacity it was judged against
  u32 off;     // the answer with `slope_trend` off: today's
  u32 on;      // the answer with it on
};

constexpr u32 k_cut_limit = 702404;
constexpr Cut k_cuts[] = {
    {36334, 83341, 131072, 339968, 131072},  // on: the headroom already held it, and no step
    {4000, 91453, 65536, 552960, 114688},
    {40000, 196215, 131072, 702404, 245760},
};

RtCapacityConfig cut_config(bool trend) {
  RtCapacityConfig config;  // 4,096 a step and 25% of headroom, as the renderer's defaults are
  config.limit = k_cut_limit;
  config.slope_frames = 4;
  config.slope_trend = trend;
  return config;
}

// A policy whose camera has been held on `wanted` for a second of frames, up to time 1.0.
RtCapacity held_camera(bool trend, u32 capacity, u32 wanted) {
  RtCapacity policy;
  policy.reset(cut_config(trend), capacity, 0.0);
  for (u32 f = 1; f <= 60; ++f)
    REQUIRE(policy.observe(wanted, f / 60.0) == capacity);  // the premise: nothing moves before
  REQUIRE(policy.ahead(wanted) == wanted);
  return policy;
}

}  // namespace

TEST_CASE("rt capacity: with the trend off a camera cut buys four frames of its own rise") {
  CHECK_FALSE(RtCapacityConfig{}.slope_trend);  // off, in a config built by hand
  CHECK_FALSE(rt_slope_trend_tunable());        // and in the renderer's setting
  for (const Cut& cut : k_cuts) {
    CAPTURE(cut.wanted);
    RtCapacity policy = held_camera(false, cut.held, cut.before);
    CHECK(policy.observe(cut.wanted, 1.1) == cut.off);
  }
}

TEST_CASE("rt capacity: with the trend on a camera cut buys the headroom alone") {
  {
    ScopedTunable on("renderer.rt.slope_trend", "true");
    REQUIRE(rt_slope_trend_tunable());
  }
  for (const Cut& cut : k_cuts) {
    CAPTURE(cut.wanted);
    RtCapacity policy = held_camera(true, cut.held, cut.before);
    const u32 answer = policy.observe(cut.wanted, 1.1);
    CHECK(answer == cut.on);
    CHECK(answer >= cut.wanted);  // and never less than the frame asked for
    CHECK(answer <= std::max(cut.held, policy.target(cut.wanted)));
  }
  // A camera that was creeping when it was cut from: the reach is by the creep, not by the cut.
  RtCapacity creeping = held_camera(true, 65536, 36000);
  REQUIRE(creeping.observe(36334, 1.1) == 65536);
  CHECK(creeping.ahead(83341) == 83341 + 4 * 334);
  CHECK(creeping.observe(83341, 1.2) == creeping.target(83341));
}

TEST_CASE("rt capacity: with the trend on a steady climb is still reached ahead of") {
  RtCapacity policy = held_camera(true, 65536, 40000);
  u32 wanted = 40000;
  u32 grown = 65536;
  u32 climbed = 0;
  while (grown == 65536 && climbed < 16) {
    wanted += 3000;
    ++climbed;
    grown = policy.observe(wanted, 1.0 + climbed / 60.0);
  }
  REQUIRE(climbed > 1);    // past the first rise, which grows nothing with the trend off either
  REQUIRE(climbed < 16);   // and the climb was answered
  CHECK(wanted == 49000);  // 49,000 and four rises, with half the headroom: the third frame
  CHECK(grown == policy.target(wanted + 4 * 3000));
  CHECK(grown > policy.target(wanted));

  // What it costs, on R128's ramp (10,000 a frame, seen two frames late): the climb is known one
  // rise later, so one frame is short where the last rise alone left none, and the headroom alone
  // leaves more. That one frame is what tells the setting on from off here: the climb above grows
  // at the same frame to the same capacity either way.
  Vector<u32> ramp;
  for (u32 f = 0; f < 60; ++f)
    ramp.push_back(45000);
  for (u32 f = 1; f <= 10; ++f)
    ramp.push_back(45000 + f * 10000);
  for (u32 f = 0; f < 60; ++f)
    ramp.push_back(145000);
  const auto short_frames = [&ramp](u32 slope_frames, bool trend) {
    RtCapacityConfig config = cut_config(trend);
    config.slope_frames = slope_frames;
    Lagged run;
    run.policy.reset(config, 65536, 0.0);
    run.run(ramp);
    return run.short_frames;
  };
  const u32 headroom_alone = short_frames(0, false);
  REQUIRE(short_frames(4, false) == 0);
  REQUIRE(headroom_alone > 1);
  CHECK(short_frames(4, true) == 1);
}

TEST_CASE("rt capacity: with the trend on the frames after a cut and a fall start no trend") {
  RtCapacity policy = held_camera(true, 65536, 36334);
  const u32 grown = policy.observe(83341, 1.1);
  REQUIRE(grown == policy.target(83341));
  policy.resized(grown, 1.1);
  // The camera held after the cut: no rise, no step.
  CHECK(policy.ahead(83341) == 83341);
  // A little more the frame after: the reach is by the little, not by the cut before it.
  CHECK(policy.ahead(83841) == 83841 + 4 * 500);
  CHECK(policy.observe(83841, 1.2) == grown);
  // A fall ends the trend, so the rise after it is a first one again.
  CHECK(policy.observe(60000, 1.3) == grown);
  CHECK(policy.ahead(90000) == 90000);
  CHECK(policy.observe(90000, 1.4) == grown);
  // The limit holds a trend as it holds a rise, and a cut that takes two frames is still a trend.
  CHECK(policy.ahead(120000) == 120000 + 4 * 30000);
  CHECK(policy.ahead(600000) == k_cut_limit);  // 600,000 and 4 of the 30,000 before pass it
  CHECK(policy.ahead(800000) == 800000);       // the frame's own demand may
}

// The device's memory at a step (R550; renderer.md, "What the card's memory does at a step"), with
// no device: the capacity policy steps, a stand-in answers for the driver and counts how often it
// was asked, and the frames go through their slots as the renderer's do.
namespace {

struct StandInMemory {
  u32 calls = 0;
  u64 used = 1000;  // moves by one a call, so a record says which call filled it
};

bool stand_in_memory(void* context, const gfx::Device&, gfx::MemoryBudget& out) {
  StandInMemory& memory = *static_cast<StandInMemory*>(context);
  ++memory.calls;
  out.valid = true;
  out.budget_bytes = 9000;
  out.used_bytes = memory.used + memory.calls;
  out.heap_budget_bytes = 8000;
  out.heap_used_bytes = 7000;
  out.heap_free_bytes = 600;
  out.host_budget_bytes = 5000;
  out.host_used_bytes = 40;
  return true;
}

// The policy's step for `wanted` clusters, as the scene's chain holds it once it is taken.
RtChainHeld stepped(RtCapacity& policy, u32 wanted, f64 now, const RtChainHeld& before) {
  RtChainHeld held = before;
  held.capacity = policy.observe(wanted, now);
  REQUIRE(held.capacity != before.capacity);
  held.made_bytes += u64{held.capacity} * 100;
  held.let_go_bytes += u64{before.capacity} * 60;
  policy.resized(held.capacity, now);
  return held;
}

// `held` as the scene has it once it destroyed the whole set at 60 bytes a cluster and made
// `capacity` in its place: a step that waited. At 0, one that could then make nothing.
RtChainHeld waited(const RtChainHeld& before, u32 capacity) {
  RtChainHeld held = before;
  held.capacity = capacity;
  held.let_go_bytes += u64{before.capacity} * 60;
  held.freed_bytes += u64{before.capacity} * 60;
  held.made_bytes += u64{capacity} * 100;
  return held;
}

RtCapacity policy_at(u32 capacity) {
  RtCapacityConfig config;
  config.limit = 1u << 20;
  RtCapacity policy;
  policy.reset(config, capacity, 0.0);
  return policy;
}

}  // namespace

TEST_CASE("rt capacity: a step's record carries the device's memory and what the step moved") {
  const gfx::Device device;  // never created: the stand-in answers in its place
  StandInMemory memory;
  RtCapacity policy = policy_at(65536);
  RtChainHeld held{65536, 0, 5'000'000, 1'000'000, 300'000};  // what was made before is no step's
  RtMemorySampler sampler;
  sampler.arm(RtMemorySampling::StepsAndSparse, 3, 2, held, {&stand_in_memory, &memory});
  REQUIRE(sampler.on());

  // Frame 0, slot 0: the sparse sample of a run's first frame, with no step in it.
  sampler.frame(device);
  sampler.submitted(0);
  CHECK(memory.calls == 1);
  // Frame 1, slot 1: the chain steps before it records.
  const RtChainHeld before = held;
  held = stepped(policy, 90000, 1.0, held);
  CHECK(held.capacity > before.capacity);
  sampler.before(777);  // what its maker read as it asked for room: no call of the sampler's
  sampler.step(device, held);
  sampler.frame(device);
  sampler.submitted(1);
  CHECK(memory.calls == 2);
  CHECK(sampler.last() == nullptr);  // nothing has come back yet

  // Frame 0 comes back in slot 0, then frame 2 records there with nothing to say.
  sampler.folded(0);
  REQUIRE(sampler.last() != nullptr);
  CHECK(sampler.last()->steps == 0);
  CHECK(sampler.last()->capacity_from == 65536);
  CHECK(sampler.last()->capacity_to == 65536);
  CHECK(sampler.last()->made_bytes == 0);
  CHECK(sampler.last()->memory.used_bytes == 1001);
  sampler.step(device, held);  // told again of the chain it knows: no step
  sampler.frame(device);
  sampler.submitted(0);
  CHECK(memory.calls == 2);

  // Frame 1's record: the step from the policy's capacity to its answer, the bytes it moved, and
  // the driver's figures as they stood after it.
  sampler.folded(1);
  REQUIRE(sampler.last() != nullptr);
  const scene::FrameRtMemory step = frame_rt_memory(*sampler.last());
  CHECK(step.steps == 1);
  CHECK(step.capacity_from == before.capacity);
  CHECK(step.capacity_to == held.capacity);
  CHECK(step.made_bytes == u64{held.capacity} * 100);
  CHECK(step.let_go_bytes == u64{before.capacity} * 60);
  CHECK(step.freed_bytes == 0);  // swapped: the old set still stands in `used_bytes`
  CHECK(step.used_before_bytes == 777);
  CHECK(!step.fell_back);
  CHECK(step.valid);
  CHECK(step.budget_bytes == 9000);
  CHECK(step.used_bytes == 1002);
  CHECK(step.heap_budget_bytes == 8000);
  CHECK(step.heap_used_bytes == 7000);
  CHECK(step.heap_free_bytes == 600);
  CHECK(step.host_budget_bytes == 5000);
  CHECK(step.host_used_bytes == 40);
  CHECK(step.query_ms >= 0.0);

  // Frame 3, slot 1: the sparse period comes round. Two steps before the frame after it are one
  // sample, from the first's capacity to the last's.
  sampler.frame(device);
  sampler.submitted(1);
  CHECK(memory.calls == 3);
  sampler.folded(0);
  CHECK(sampler.last() == nullptr);  // frame 2 took none
  const RtChainHeld grown = held;
  held = stepped(policy, 150000, 2.0, held);
  sampler.step(device, held);
  held = stepped(policy, 300000, 3.0, held);
  sampler.step(device, held);
  sampler.frame(device);
  sampler.submitted(0);
  CHECK(memory.calls == 5);
  sampler.folded(0);
  REQUIRE(sampler.last() != nullptr);
  CHECK(sampler.last()->steps == 2);
  CHECK(sampler.last()->capacity_from == grown.capacity);
  CHECK(sampler.last()->capacity_to == held.capacity);
  CHECK(sampler.last()->made_bytes == held.made_bytes - grown.made_bytes);
  CHECK(sampler.last()->let_go_bytes == held.let_go_bytes - grown.let_go_bytes);
  CHECK(sampler.last()->used_before_bytes == 0);  // nobody read it here, and frame 1's is not kept

  // The benchmark's line: the record's own and one key more, in the keys' order; that key taken out
  // of the text, the record's own is what is left.
  scene::FrameRecord record;
  record.frame = 7;
  std::string plain, sampled;
  append_record_line(record, nullptr, plain);
  append_record_line(record, &step, sampled);
  std::string key = "\"rt_memory\":";
  write_json(schema::to_json(step), key, JsonWriteOptions{.pretty = false});
  key.push_back(',');
  const usize at = sampled.find(key);
  REQUIRE(at != std::string::npos);
  sampled.erase(at, key.size());
  CHECK(sampled == plain);

  // `steps` alone never asks between them.
  StandInMemory only_steps;
  sampler.arm(RtMemorySampling::Steps, 1, 2, held, {&stand_in_memory, &only_steps});
  CHECK(sampler.last() == nullptr);
  sampler.frame(device);
  CHECK(only_steps.calls == 0);
  held = stepped(policy, 500000, 4.0, held);
  sampler.step(device, held);
  CHECK(only_steps.calls == 1);
}

// A step that had no room beside the old set, and the smallest step after one that could not be
// made (R550): the record says what was destroyed before the driver was asked, and that the chain
// fell back. The calls are those `SceneRenderer::apply_rt_capacity` and `begin_frame` make, with
// the scene's own arithmetic stood in for by `waited`: making a step fail takes a device, so that
// the renderer makes these calls is rt_memory_path_tests.cpp's to hold (R577).
TEST_CASE("rt capacity: a step's record tells what was freed first and a step that fell back") {
  const gfx::Device device;
  StandInMemory memory;
  RtChainHeld held{65536, 0, 0, 0, 0};
  RtMemorySampler sampler;
  sampler.arm(RtMemorySampling::Steps, 1, 1, held, {&stand_in_memory, &memory});
  const auto record_of = [&] {
    sampler.submitted(0);
    sampler.folded(0);
    REQUIRE(sampler.last() != nullptr);
    return frame_rt_memory(*sampler.last());
  };

  // Waited: all it let go was gone before the new set was made.
  sampler.before(500);
  held = waited(held, 131072);
  sampler.step(device, held);
  const scene::FrameRtMemory first = record_of();
  CHECK(first.steps == 1);
  CHECK(first.let_go_bytes == u64{65536} * 60);
  CHECK(first.freed_bytes == first.let_go_bytes);
  CHECK(first.used_before_bytes == 500);
  CHECK(!first.fell_back);

  // The next could not be made: its set went, and nothing told the sampler. The smallest step then
  // makes one, and the sample counts from before both: the capacity, the bytes and the use.
  sampler.before(600);
  held = waited(held, 0);
  sampler.before(40);
  held.capacity = 16384;
  held.made_bytes += u64{16384} * 100;
  sampler.step(device, held);
  sampler.fell_back();
  const scene::FrameRtMemory second = record_of();
  CHECK(second.fell_back);
  CHECK(second.steps == 1);
  CHECK(second.capacity_from == 131072);
  CHECK(second.capacity_to == 16384);
  CHECK(second.made_bytes == u64{16384} * 100);
  CHECK(second.let_go_bytes == u64{131072} * 60);
  CHECK(second.freed_bytes == second.let_go_bytes);
  CHECK(second.used_before_bytes == 600);

  // An ordinary shrink after it says neither, and a smallest step that failed too leaves no sample.
  RtChainHeld shrunk = held;
  shrunk.capacity = 8192;
  shrunk.let_go_bytes += 7;
  sampler.step(device, shrunk);
  const scene::FrameRtMemory third = record_of();
  CHECK(!third.fell_back);
  CHECK(third.let_go_bytes == 7);
  CHECK(third.freed_bytes == 0);
  CHECK(third.used_before_bytes == 0);
  sampler.before(900);
  sampler.submitted(0);
  sampler.folded(0);
  CHECK(sampler.last() == nullptr);
  CHECK(memory.calls == 3);  // one a sample, none for `before`
}

TEST_CASE("rt capacity: with the memory sample off nothing is asked and the record is the same") {
  CHECK(rt_memory_sample_tunable() == RtMemorySampling::Off);  // the default
  const gfx::Device device;
  StandInMemory memory;
  RtCapacity policy = policy_at(65536);
  RtChainHeld held{65536, 0, 0, 0, 0};
  RtMemorySampler sampler;
  sampler.arm(rt_memory_sample_tunable(), 1, 2, held, {&stand_in_memory, &memory});
  CHECK(!sampler.on());
  const u32 wanted[] = {90000, 150000, 300000};
  for (u32 f = 0; f < 3; ++f) {
    held = stepped(policy, wanted[f], 1.0 + f, held);
    sampler.before(1);
    sampler.step(device, held);
    sampler.fell_back();
    sampler.frame(device);
    sampler.submitted(f % 2);
    sampler.folded(f % 2);
    CHECK(sampler.last() == nullptr);
  }
  CHECK(memory.calls == 0);
  // And a frame with no sample writes the line it always wrote.
  scene::FrameRecord record;
  record.frame = 7;
  std::string line;
  append_record_line(record, nullptr, line);
  CHECK(line == write_json(schema::to_json(record), JsonWriteOptions{.pretty = false}));
  CHECK(line.find("rt_memory") == std::string::npos);
}

// The same on a device: every frame whose capacity is not the frame before's has a sample that says
// from which to which, and the bytes it made less those it let go are what the chain's bytes moved.
TEST_CASE("rt capacity: a frame that stepped samples the device and adds up to the chain's bytes") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  {
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    Rig moving;
    {
      ScopedTunable sampled("renderer.rt.memory_sample", "steps");
      ScopedTunable soon("renderer.rt.shrink_seconds", "0");
      ScopedTunable one("renderer.rt.shrink_frames", "1");
      ScopedTunable no_floor("renderer.rt.floor_pct", "0");
      ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
      ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
      ScopedTunable tight("renderer.rt.headroom_pct", "0");
      ScopedTunable fine("renderer.rt.step_clusters", "64");
      ScopedTunable first("renderer.rt.initial_clusters", "64");
      REQUIRE_MESSAGE(moving.build(device, settings, error), error);
    }
    const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f};
    u32 capacity_at[64] = {};
    u64 bytes_at[64] = {};
    u64 frame_index = 0;
    u32 steps = 0;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 6; ++k, ++frame_index) {
        moving.renderer.begin_frame();
        const FrameStats& last = moving.renderer.stats().last;
        if (moving.renderer.stats().folded > 0 && last.frame > 0 && last.frame < frame_index) {
          const u64 at = last.frame % 64;
          const u64 previous = (last.frame - 1) % 64;
          const RtMemorySample* sample = moving.renderer.rt_memory_sample();
          if (capacity_at[at] != capacity_at[previous]) REQUIRE(sample != nullptr);
          if (sample != nullptr) {
            ++steps;
            CHECK(sample->steps > 0);
            CHECK(sample->capacity_from == capacity_at[previous]);
            CHECK(sample->capacity_to == capacity_at[at]);
            CHECK(bytes_at[previous] + sample->made_bytes == bytes_at[at] + sample->let_go_bytes);
            CHECK(sample->memory.device_local_bytes > 0);
            CHECK(sample->freed_bytes <= sample->let_go_bytes);
            if (sample->memory.valid) CHECK(sample->used_before_bytes > 0);  // its maker asked
            CHECK(!sample->fell_back);
          }
        }
        capacity_at[frame_index % 64] = moving.renderer.scene().rt_capacity();
        bytes_at[frame_index % 64] = moving.renderer.scene().rt_bytes();
        REQUIRE_MESSAGE(
            moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index), &error) != 0,
            error);
      }
    }
    moving.renderer.wait_idle();
    MESSAGE(steps << " frames sampled a step");
    CHECK(steps > 0);
    gfx::MemoryBudget now;
    CHECK(moving.renderer.device_memory(now));
    CHECK(now.device_local_bytes > 0);
  }
  device.destroy();
}

// A frame's counts name the capacity they were built against (R128): `rt_capacity` in the record
// is the scene's when the frame is folded, two frames after it was recorded, and a growth between
// the two moved it — R127 saw a frame that built 172,032 against a wanted 178,141 while its record
// said 338,115. `rt_built_capacity` is the one the frame was recorded with.
TEST_CASE("rt capacity: a frame's record names the capacity it was built against") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  ScopedTunable per_frame("renderer.rt.cache", "false");
  {
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    Rig moving;
    {
      ScopedTunable soon("renderer.rt.shrink_seconds", "0");
      ScopedTunable one("renderer.rt.shrink_frames", "1");
      ScopedTunable no_floor("renderer.rt.floor_pct", "0");
      ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
      ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
      ScopedTunable tight("renderer.rt.headroom_pct", "0");
      ScopedTunable fine("renderer.rt.step_clusters", "64");
      ScopedTunable first("renderer.rt.initial_clusters", "64");
      REQUIRE_MESSAGE(moving.build(device, settings, error), error);
    }
    const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f};
    u32 recorded_at[64] = {};
    u64 frame_index = 0;
    u32 folded = 0;
    u32 moved = 0;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 6; ++k, ++frame_index) {
        moving.renderer.begin_frame();
        const FrameStats& last = moving.renderer.stats().last;
        if (moving.renderer.stats().folded > 0 && last.frame < frame_index) {
          ++folded;
          CHECK(last.rt_built_capacity == recorded_at[last.frame % 64]);
          moved += last.rt_built_capacity != last.rt_capacity ? 1u : 0u;
          const scene::FrameRecord record = frame_record(last, 0, 0, 0.0);
          CHECK(record.rt_built_capacity == last.rt_built_capacity);
          CHECK(record.rt_capacity == last.rt_capacity);
        }
        // What this frame is recorded against: begin_frame's step, if any, has already landed.
        recorded_at[frame_index % 64] = moving.renderer.scene().rt_capacity();
        REQUIRE_MESSAGE(
            moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index), &error) != 0,
            error);
      }
    }
    moving.renderer.wait_idle();
    MESSAGE(folded << " frames folded, " << moved
                   << " of them read back after the capacity had moved");
    CHECK(folded > 0);
    CHECK(moved > 0);  // the case: a growth or a shrink landed between a frame and its read-back
  }
  device.destroy();
}

// Class C of the owner's v27 hitches (R128): frame 7390 spent 103 ms in `blas`, the first
// bottom-level build after the capacity stepped. Neither replay of the walk reproduced it — 25
// steps on the owner's pace with a capacity that follows the demand, every first build within the
// builds at an unchanged capacity (docs/experiments/frame-hitches-2026-11-04.md) — so the build
// itself does not cost more at a new capacity: no build over the whole set, no first touch the
// frame pays. This holds that as a bound on the recorded `blas` milliseconds, where the device
// times the frames: a chain resizing at every cut, two frames in flight, and the first build at
// each new capacity no slower than four times the slowest build at an unchanged one (or 2 ms,
// whichever is more, for a timer's noise at this size).
TEST_CASE(
    "rt capacity: a first build at a new capacity costs what a build at an unchanged one does") {
  gfx::Device device;
  std::string error;
  if (!device.create(renderer_test::device_options(), &error) || !traces(device)) {
    MESSAGE("tracing unavailable: " << error);
    return;
  }
  ScopedTunable per_frame("renderer.rt.cache", "false");
  {
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    Rig moving;
    {
      ScopedTunable soon("renderer.rt.shrink_seconds", "0");
      ScopedTunable one("renderer.rt.shrink_frames", "1");
      ScopedTunable no_floor("renderer.rt.floor_pct", "0");
      ScopedTunable no_peak("renderer.rt.peak_seconds", "0");
      ScopedTunable no_peak_frames("renderer.rt.peak_frames", "0");
      ScopedTunable tight("renderer.rt.headroom_pct", "0");
      ScopedTunable fine("renderer.rt.step_clusters", "64");
      ScopedTunable first("renderer.rt.initial_clusters", "64");
      REQUIRE_MESSAGE(moving.build(device, settings, error), error);
    }
    const f32 distances[] = {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f, 9.0f, 0.8f};
    u64 frame_index = 0;
    u32 previous = 0;
    f64 first_most = 0.0;
    f64 unchanged_most = 0.0;
    u32 firsts = 0;
    u32 unchanged = 0;
    for (const f32 distance : distances) {
      for (u32 k = 0; k < 8; ++k, ++frame_index) {
        moving.renderer.begin_frame();
        const FrameStats& last = moving.renderer.stats().last;
        if (moving.renderer.stats().folded > 0 && last.timed && last.rt_built_capacity != 0) {
          if (previous != 0 && last.rt_built_capacity != previous) {
            ++firsts;
            first_most = std::max(first_most, last.gpu_blas);
          } else if (previous != 0) {
            ++unchanged;
            unchanged_most = std::max(unchanged_most, last.gpu_blas);
          }
          previous = last.rt_built_capacity;
        }
        REQUIRE_MESSAGE(
            moving.renderer.submit_frame(frame_at(moving.data, distance, frame_index), &error) != 0,
            error);
      }
    }
    moving.renderer.wait_idle();
    MESSAGE(firsts << " first builds at a new capacity, the slowest " << first_most << " ms; "
                   << unchanged << " at an unchanged one, the slowest " << unchanged_most << " ms");
    if (firsts == 0 || unchanged == 0) {
      MESSAGE("the frames were not timed: nothing to bound");
    } else {
      CHECK(first_most <= std::max(2.0, 4.0 * unchanged_most));
    }
  }
  device.destroy();
}
