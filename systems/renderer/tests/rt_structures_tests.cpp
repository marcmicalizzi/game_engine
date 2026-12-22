// The bottom-level set by what frames built (R439; docs/subsystems/renderer.md, the section of that
// name). What holds it:
//
// - on the CPU: the count a set is made for — the worst case whenever nothing asked for less, which
//   is the switch off — and the policy over a trace of demands with a jump in it: how long a frame
//   may be short, what the floor keeps whole, and what the drop's warning calls the bound;
// - on a device: with the switch on, a scene within the floor draws what it drew from a set of the
//   same size; a set its frames have shrunk draws what it drew while the frames fit it, and, met by
//   a camera's cut, drops whole instances and says so for the frames in flight and no longer; and a
//   frame somebody waits for never does.
//
// The cut itself is held to its rule word for word by `domain/gfx`'s records tests. The scene is
// ten thousand rigid heightfield tiles, so it needs no content. The device cases say so and stop on
// a device without cluster acceleration structures and ray queries.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_frames_in_flight = 2;
constexpr f32 k_near = 0.12f;  // radii from the centre: a corner of the field in view
constexpr f32 k_far = 2.5f;    // the whole field

// A tunable set for the length of a scope, and put back after it.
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

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;
  bool build(const gfx::Device& device, std::string& error) {
    SceneDesc stones;
    stones.meshes.push_back("");
    stones.heightfield_grid = 17;  // 512 triangles: a handful of clusters and the levels above them
    stones.grid_instances = 100;   // 10,000 instances
    stones.cache = false;
    if (!load_scene(stones, data, error)) return false;
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::Off;  // primary rays alone: a structure not built is a hole
    settings.lights = false;
    resolve_settings(settings, device.features(), &data, resolved);
    if (!resolved.rt_chain) {
      error = "the settings resolved to no ray tracing chain";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc desc;
    desc.width = 320;
    desc.height = 240;
    desc.frames_in_flight = k_frames_in_flight;
    return renderer.create(device, scene, resolved, desc, &error);
  }
  FrameDesc frame(f32 distance, u64 index) const {
    FrameDesc out;
    out.camera = orbit_camera(data.center, data.radius, distance, 0);
    out.frame_index = index;
    return out;
  }
  u32 held() const { return scene.blas_set.max_structures; }
  // The count the set would have had before R439, at the chain's present capacities.
  u32 worst() const {
    return rt_structure_count(u64{scene.rt_instance_slots()} * scene.rt_record_halves(),
                              scene.rt_capacity(), scene.rt_reference_capacity(), 0);
  }
  // `count` frames in flight, none waited for.
  void fly(f32 distance, u32 count, u64& index) {
    std::string error;
    for (u32 k = 0; k < count; ++k, ++index) {
      renderer.begin_frame();
      REQUIRE_MESSAGE(renderer.submit_frame(frame(distance, index), &error) != 0, error);
    }
  }
  ~Rig() {
    renderer.destroy();
    scene.destroy();
  }
};

// The policy's knobs so that a dozen frames shrink a set to what they build, with no headroom, and
// every step is made on the frame's thread: the frame a growth lands on is then the same every run.
struct Hasty {
  ScopedTunable soon{"renderer.rt.shrink_seconds", "0"};
  ScopedTunable few{"renderer.rt.shrink_frames", "4"};
  ScopedTunable no_guess{"renderer.rt.first_seconds", "0"};
  ScopedTunable no_floor{"renderer.rt.floor_pct", "0"};
  ScopedTunable no_peak{"renderer.rt.peak_seconds", "0"};
  ScopedTunable no_peak_frames{"renderer.rt.peak_frames", "0"};
  ScopedTunable tight{"renderer.rt.headroom_pct", "0"};
  ScopedTunable fine{"renderer.rt.step_clusters", "64"};
};

bool open_tracing(gfx::Device& device) {
  std::string error;
  if (!device.create(renderer_test::device_options(), &error)) {
    MESSAGE("device unavailable: " << error);
    return false;
  }
  if (!device.features().cluster_acceleration_structure || !device.features().ray_query) {
    MESSAGE("no cluster acceleration structures or ray queries: no bottom-level set to size");
    device.destroy();
    return false;
  }
  return true;
}

// The colour bytes and id words in which two renderers' captures of one view differ.
u32 differing(Rig& a, Rig& b, f32 distance, u64 index) {
  std::string error;
  CapturedFrame of_a;
  CapturedFrame of_b;
  REQUIRE_MESSAGE(
      a.renderer.capture(a.frame(distance, index), {.color = true, .ids = true}, of_a, &error),
      error);
  REQUIRE_MESSAGE(
      b.renderer.capture(b.frame(distance, index), {.color = true, .ids = true}, of_b, &error),
      error);
  REQUIRE(of_a.color.size() == of_b.color.size());
  REQUIRE(of_a.ids.size() == of_b.ids.size());
  REQUIRE(!of_a.ids.empty());
  u32 out = 0;
  for (u32 i = 0; i < of_a.color.size(); ++i)
    out += of_a.color[i] != of_b.color[i] ? 1u : 0u;
  for (u32 i = 0; i < of_a.ids.size(); ++i)
    out += of_a.ids[i] != of_b.ids[i] ? 1u : 0u;
  return out;
}

}  // namespace

TEST_CASE("rt structures: a set nothing asked less of is made for the worst case") {
  // **The switch off is `asked` 0**, and that is the expression the chain's step held until R439: a
  // structure a record, or a reference where those are fewer, and never none.
  for (const u64 records : {u64{1}, u64{90}, u64{353792}, u64{707584}, u64{6000000000}}) {
    for (const u32 capacity : {1u, 4096u, 330125u, 1u << 24}) {
      for (const u32 references : {0u, 86016u, 605949u}) {
        const u32 before = static_cast<u32>(
            std::max<u64>(1, std::min<u64>(records, u64{capacity} + references)));
        CHECK(rt_structure_count(records, capacity, references, 0) == before);
        // Asked for as many or more is the same count; asked for fewer is what was asked.
        CHECK(rt_structure_count(records, capacity, references, 0xffffffffu) == before);
        CHECK(rt_structure_count(records, capacity, references, before) == before);
        const u32 fewer = before > 1 ? before - 1 : 1u;
        CHECK(rt_structure_count(records, capacity, references, fewer) == fewer);
      }
    }
  }
  CHECK(rt_structure_count(0, 0, 0, 0) == 1u);
  CHECK_FALSE(rt_blas_by_use_tunable());  // the default: off
}

TEST_CASE("rt structures: over a camera's cut the set is short for the read-back and no longer") {
  // The renderer's loop (`step_rt_structures`) without a device: a frame's demand is read back two
  // frames on, the step it asks for lands on the frame recorded next, and the set is the lesser of
  // what was asked, over the floor, and the worst case.
  struct Trace {
    RtCapacity policy;
    u64 records = 0;
    u32 capacity = 65536;  // the chain's own, which bounds the worst case
    u32 references = 180224;
    u32 floor = 16384;
    u32 held = 0;
    u64 index = 0;
    std::vector<u32> wants;
    u32 short_frames = 0;

    void start(u64 of_records, f64 first_seconds) {
      records = of_records;
      held = rt_structure_count(records, capacity, references, 0);
      RtCapacityConfig config;
      config.limit = static_cast<u32>(records);
      config.first_seconds = first_seconds;
      config.slope_frames = 4;
      policy.reset(config, held, 0.0);
      policy.first_is_guess(true);
    }
    void frame(u32 want) {
      const f64 now = static_cast<f64>(index) / 60.0;
      if (index >= k_frames_in_flight) {
        const u32 seen = wants[static_cast<usize>(index - k_frames_in_flight)];
        const u32 next = policy.observe(seen, now);
        const u32 asked = policy.provisional() ? 0u : std::max(next, floor);
        const u32 count = rt_structure_count(records, capacity, references, asked);
        if (count != held) {
          held = count;
          policy.resized(held, now);
        }
      }
      wants.push_back(want);
      if (want > held) ++short_frames;
      ++index;
    }
  };

  SUBCASE("a large scene gives the guess back, and a jump is short two frames") {
    Trace t;
    t.start(353792, 10.0);
    CHECK(t.held == 65536u + 180224u);  // the references bound the worst case here
    const u32 guess = t.held;
    for (u32 k = 0; k < 300; ++k)
      t.frame(9000);
    CHECK(t.held == guess);  // the frames have not had their ten seconds
    for (u32 k = 0; k < 600; ++k)
      t.frame(9000);
    CHECK(t.held == t.floor);  // 9,000 and its headroom are within the floor
    CHECK(t.short_frames == 0);
    // The cut: 90,000 structures from one frame to the next. The frames recorded before the first
    // of them was read back are short, and the one that reads it is not.
    for (u32 k = 0; k < 120; ++k)
      t.frame(90000);
    CHECK(t.short_frames == k_frames_in_flight);
    CHECK(t.held >= 90000u);
    CHECK(t.held <= guess);
    // Back and forth again inside a minute: the second cut finds the set it left.
    for (u32 k = 0; k < 240; ++k)
      t.frame(9000);
    const u32 kept = t.held;
    CHECK(kept >= 90000u);
    for (u32 k = 0; k < 120; ++k)
      t.frame(90000);
    CHECK(t.short_frames == k_frames_in_flight);
  }

  SUBCASE("a scene whose worst case is within the floor is held whole and never short") {
    Trace t;
    t.start(10000, 10.0);
    CHECK(t.held == 10000u);
    for (u32 k = 0; k < 1200; ++k)
      t.frame(k % 300 < 150 ? 40u : 10000u);
    CHECK(t.held == 10000u);
    CHECK(t.short_frames == 0);
  }

  SUBCASE("a demand that rises within the headroom's reach is never short") {
    Trace t;
    t.start(353792, 10.0);
    for (u32 k = 0; k < 900; ++k)
      t.frame(16000);
    const u32 before = t.short_frames;
    for (u32 k = 0; k < 300; ++k)
      t.frame(16000 + 200 * k);
    CHECK(t.short_frames == before);
    CHECK(t.held >= 16000u + 200u * 299u);
  }
}

TEST_CASE("rt structures: a drop names the set's count beside the bounds it met") {
  CHECK(std::string(rt_bound_name(k_rt_bound_structures)) == "structures");
  CHECK(std::string(rt_bound_name(k_rt_bound_capacity | k_rt_bound_structures)) ==
        "capacity+structures");
  CHECK(std::string(rt_bound_name(k_rt_bound_budget | k_rt_bound_reference_ceiling |
                                  k_rt_bound_structures)) ==
        "budget+reference-ceiling+structures");
  // A growth that had not landed: nothing to raise. Beside the budget, the budget's.
  CHECK(std::string(rt_bound_remedy(k_rt_bound_structures)).rfind("none", 0) == 0);
  CHECK(std::string(rt_bound_remedy(k_rt_bound_budget | k_rt_bound_structures)) ==
        std::string(rt_bound_remedy(k_rt_bound_budget)));
  // Every set of bounds has a bit of its own in the once-a-bound warning's mask.
  CHECK((k_rt_bound_structures | k_rt_bound_references | k_rt_bound_reference_ceiling |
         k_rt_bound_capacity | k_rt_bound_budget) == 31u);
}

TEST_CASE(
    "rt structures: a scene within the floor draws what it drew, from a set of the same size") {
  gfx::Device device;
  if (!open_tracing(device)) return;
  std::string error;
  {  // the rigs are gone before the device they were made on
    Rig before;
    REQUIRE_MESSAGE(before.build(device, error), error);
    CHECK(before.held() == before.worst());
    ScopedTunable by_use("renderer.rt.blas_by_use", "true");
    Rig sized;
    REQUIRE_MESSAGE(sized.build(device, error), error);
    CHECK(sized.held() == before.held());
    u64 index = 0;
    for (const f32 distance : {k_far, k_near, k_far}) {
      u64 same = index;
      before.fly(distance, 4, same);
      sized.fly(distance, 4, index);
      CHECK(differing(before, sized, distance, index) == 0);
      ++index;
      const RtStats& was = before.renderer.stats().rt;
      const RtStats& now = sized.renderer.stats().rt;
      CHECK(now.blas_built == was.blas_built);
      CHECK(now.blas_wanted == now.blas_built);  // counted before the cut, which cut nothing
      CHECK(was.blas_wanted == was.blas_built);
      CHECK(now.blas_capacity == sized.held());
      CHECK(now.overflow_frames == 0);
    }
    CHECK(sized.held() == sized.worst());
    MESSAGE(sized.held() << " structures held either way, "
                         << sized.renderer.stats().rt.blas_bytes / 1024 << " KiB");
  }
  device.destroy();
}

TEST_CASE("rt structures: a camera's cut drops for the frames in flight, counts it, and recovers") {
  gfx::Device device;
  if (!open_tracing(device)) return;
  std::string error;
  ScopedTunable frames_thread("renderer.rt.step_on_worker", "false");
  {  // the rigs are gone before the device they were made on
    Rig whole;
    REQUIRE_MESSAGE(whole.build(device, error), error);
    Rig sized;
    {
      Hasty hasty;
      ScopedTunable by_use("renderer.rt.blas_by_use", "true");
      ScopedTunable no_floor("renderer.rt.blas_floor", "1");
      REQUIRE_MESSAGE(sized.build(device, error), error);
    }
    const u32 instances = sized.scene.instance_count();
    REQUIRE(instances == 10000u);
    const u32 first = sized.held();
    const u64 first_bytes = sized.scene.blas_set.data.size;
    CHECK(first == sized.worst());
    u64 index = 0;

    // Near: the set goes to what a corner of the field builds, and no frame is short on the way.
    sized.fly(k_near, 16, index);
    const RtStats& rt = sized.renderer.stats().rt;
    const u32 shrunk = sized.held();
    MESSAGE(first << " structures held at first, " << first_bytes / 1024 << " KiB; " << shrunk
                  << " after sixteen frames that built " << rt.blas_built << ", "
                  << sized.scene.blas_set.data.size / 1024 << " KiB");
    REQUIRE(shrunk * 2 <= first);
    CHECK(shrunk >= rt.blas_wanted);
    CHECK(sized.scene.blas_set.data.size <= first_bytes);
    CHECK(rt.overflow_frames == 0);
    CHECK(rt.dropped_instances == 0);

    // **A frame that fits the smaller set draws what it drew**: the picture of a renderer that
    // holds the worst case, with the set still shrunk after it and nothing dropped or grown for.
    CHECK(differing(whole, sized, k_near, index) == 0);
    ++index;
    CHECK(whole.held() == whole.worst());
    CHECK(sized.held() * 2 <= first);
    CHECK(rt.blas_built == rt.blas_wanted);
    CHECK(rt.overflow_frames == 0);

    // **The cut**, with frames in flight: the ones recorded before the first of them was read back
    // drop, each counted, and none after. (The chain's other capacities shrank by the same knobs,
    // so the bound may name one of them too.)
    sized.fly(k_far, 10, index);
    MESSAGE("the cut to " << rt.blas_wanted << " structures: " << rt.overflow_frames
                          << " frames dropped " << rt.dropped_instances << " instances, bound by "
                          << rt_bound_name(rt.last_drop_bound) << "; " << sized.held() << " held, "
                          << sized.scene.blas_set.data.size / 1024 << " KiB");
    CHECK(rt.overflow_frames > 0);
    CHECK(rt.overflow_frames <= k_frames_in_flight);
    CHECK(rt.dropped_instances > 0);
    CHECK((rt.last_drop_bound & k_rt_bound_structures) != 0);
    CHECK(rt.blas_wanted > shrunk);
    CHECK(rt.blas_built == rt.blas_wanted);  // the last frame read back is whole again
    CHECK(sized.held() >= rt.blas_wanted);
    CHECK(differing(whole, sized, k_far, index) == 0);
    ++index;

    // **A frame somebody waits for** meets the same cut and is drawn again until it is whole.
    sized.fly(k_near, 16, index);
    REQUIRE(sized.held() * 2 <= first);
    CHECK(differing(whole, sized, k_far, index) == 0);
    ++index;
    CHECK(rt.blas_built == rt.blas_wanted);
    CHECK(differing(whole, sized, k_near, index) == 0);
    ++index;
  }
  device.destroy();
}

TEST_CASE("rt structures: a renderer with the switch off takes back the worst case") {
  // One scene, two renderers in turn: the second must never record into the set the first shrank.
  gfx::Device device;
  if (!open_tracing(device)) return;
  std::string error;
  ScopedTunable frames_thread("renderer.rt.step_on_worker", "false");
  {
    Rig rig;
    {
      Hasty hasty;
      ScopedTunable by_use("renderer.rt.blas_by_use", "true");
      ScopedTunable no_floor("renderer.rt.blas_floor", "1");
      REQUIRE_MESSAGE(rig.build(device, error), error);
    }
    u64 index = 0;
    rig.fly(k_near, 16, index);
    REQUIRE(rig.held() < rig.worst());
    rig.renderer.destroy();
    SceneRenderer::Desc desc;
    desc.width = 320;
    desc.height = 240;
    desc.frames_in_flight = k_frames_in_flight;
    REQUIRE_MESSAGE(rig.renderer.create(device, rig.scene, rig.resolved, desc, &error), error);
    CHECK(rig.held() == rig.worst());
    rig.fly(k_near, 4, index);
    CHECK(rig.held() == rig.worst());
  }
  device.destroy();
}
