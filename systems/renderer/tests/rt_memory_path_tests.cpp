// The routes by which the ray tracing chain is stepped beside the worker's, driven on a device with
// the memory sample on (R577; docs/subsystems/renderer.md, "What the card's memory does at a
// step"). `RtMemorySampler` is told of each by lines of the renderer's, some of them that route's
// alone, and rt_capacity_tests.cpp holds the worker's route on a device and the sampler alone
// without one, so a line that went missing on another route left every case green. Four routes, a
// case each:
//
// - a step that is **waited** for: the device idle, the old set destroyed, the new one made;
// - the **fallback**: the step asked for could not be made and the smallest was;
// - a **relayout that waits**, its swapped form having failed;
// - the **first capacity**, sized again by a tail that comes before any frame.
//
// **Each device case requires its route before it checks the sample**, by the renderer's own
// counters and capacities and never by the sample, so a run that took the ordinary route fails
// there and does not pass. What a case needs of the scene and of the policy is held first with no
// device, by the functions the device cases require by name.
//
// The scene is rt_capacity_tests.cpp's: the procedural heightfield as a grid of nine instances, no
// content. The device cases skip without cluster acceleration structures and ray queries.
#include "test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/rt_memory_sample.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

namespace {

// The policy's step in the two cases that step it, and so the smallest step the chain falls to.
constexpr u32 k_smallest = 64;
// The capacity limit of the smallest budget a device gets, at 16 KiB a cluster: about twice the
// dearest slot measured (8,832 bytes with micromaps, and the records and tables beside it).
constexpr u32 k_least_limit = k_rt_budget_floor_mib * 1024u * 1024u / (16u * 1024u);

// A tunable set for the length of a scope and put back after it.
struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE_MESSAGE(tunable->set_from_text(value), name);
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
  ScopedTunable(const ScopedTunable&) = delete;
  ScopedTunable& operator=(const ScopedTunable&) = delete;
};

// A chain that follows every frame's demand: no window, floor, memory of a peak or headroom, and a
// step of `k_smallest`. Read when the renderer is created.
struct TightPolicy {
  ScopedTunable soon{"renderer.rt.shrink_seconds", "0"};
  ScopedTunable one{"renderer.rt.shrink_frames", "1"};
  ScopedTunable no_floor{"renderer.rt.floor_pct", "0"};
  ScopedTunable no_peak{"renderer.rt.peak_seconds", "0"};
  ScopedTunable no_peak_frames{"renderer.rt.peak_frames", "0"};
  ScopedTunable no_headroom{"renderer.rt.headroom_pct", "0"};
  ScopedTunable fine{"renderer.rt.step_clusters", "64"};
};

SceneDesc terrain_grid() {
  SceneDesc desc;
  desc.meshes.push_back("");
  desc.heightfield_grid = 129;
  desc.grid_instances = 3;
  desc.cache = false;
  return desc;
}

// One more of the grid's mesh, above the grid.
SceneInstance tail_of(const SceneData& data) {
  SceneInstance tail;
  tail.mesh = 0;
  tail.transform.position = Vec3{0.0f, data.radius, 0.0f};
  return tail;
}

// ---- what the device cases need, held with no device --------------------------------------------

// The chain is loaded for every pair of the scene (`first_rt_capacity`), many times the smallest
// step, so there is a capacity for the frames' own demand to bring down: a frame builds one cut of
// each mesh and never every level of it.
bool load_is_many_smallest_steps(const SceneData& data) {
  const u32 load =
      first_rt_capacity(std::min(k_least_limit, data.pair_count), data.pair_count, data.pair_count,
                        k_initial_rt_clusters);
  return data.instances.size() == 9 && load == data.pair_count && load >= 16 * k_smallest;
}

// `TightPolicy`'s arithmetic from a capacity of `load`: a small demand brings it down in one step,
// to a capacity still above the smallest, and a larger one takes it up again.
bool tight_policy_steps_both_ways(u32 load) {
  RtCapacityConfig config;
  config.limit = load;
  config.step = k_smallest;
  config.headroom_pct = 0;
  config.shrink_seconds = 0.0;
  config.peak_seconds = 0.0;
  config.floor_pct = 0;
  config.shrink_frames = 1;
  config.peak_frames = 0;
  config.slope_frames = rt_slope_frames_tunable();
  config.first_seconds = rt_first_seconds_tunable();
  RtCapacity policy;
  policy.reset(config, load, 0.0);
  policy.first_is_guess(false);
  const u32 down = policy.observe(200, 1.0);
  if (down < 200 || down >= load || down <= k_smallest) return false;
  policy.resized(down, 1.0);
  const u32 up = policy.observe(900, 2.0);
  return up >= 900 && up > down;
}

// The tail outgrows a stride of the load's pairs, which is what makes the chain's layout pending,
// and the stride it grows to (`GpuScene::fit_tables`: half as much again, to the next 4,096) has a
// first capacity above the load's under the smallest budget a device gets.
bool tail_outgrows_the_load(const SceneData& data, const SceneInstance& tail) {
  u32 end = 0;
  if (!pairs_after(data, data.pair_count, std::span<const SceneInstance>(&tail, 1), k_max_pairs,
                   end)) {
    return false;
  }
  const u32 stride = (end + end / 2 + 4095) / 4096 * 4096;
  const u32 grown = first_rt_capacity(std::min(k_least_limit, stride), stride, end,
                                      k_initial_rt_clusters);
  return end > data.pair_count && grown > data.pair_count;
}

// ---- the device cases' rig ----------------------------------------------------------------------

bool traces(const gfx::Device& device) {
  return device.features().cluster_acceleration_structure && device.features().ray_query;
}

struct Rig {
  SceneData data;
  ResolvedSettings resolved;
  GpuScene scene;
  SceneRenderer renderer;

  Rig() = default;
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  ~Rig() {
    renderer.destroy();
    scene.destroy();
  }

  // The memory sample on, the primary rays and the shadows traced. `dynamic`: it takes a tail.
  bool build(const gfx::Device& device, bool dynamic, std::string& error) {
    ScopedTunable sampled("renderer.rt.memory_sample", "steps");
    if (!load_scene(terrain_grid(), data, error)) return false;
    data.dynamic = dynamic;
    RenderSettings settings;
    settings.raster = RasterMode::RayTrace;
    settings.shadows = ShadowMode::RayTraced;
    resolve_settings(settings, device.features(), &data, resolved);
    if (!resolved.rt_chain) {
      error = "the settings resolved to no ray tracing chain";
      return false;
    }
    if (!scene.create(device, data, resolved, &error)) return false;
    SceneRenderer::Desc desc;
    desc.width = 320;
    desc.height = 240;
    return renderer.create(device, scene, resolved, desc, &error);
  }
};

// What the renderer did as one frame began, read from outside the sampler, and the sample that
// frame turned out to have once it was folded, two frames later.
struct FrameFacts {
  u32 capacity_before = 0;
  u32 capacity = 0;
  u64 bytes_before = 0;
  u64 bytes = 0;
  u32 grows = 0;    // of this `begin_frame`
  u32 shrinks = 0;  // likewise
  u64 waits = 0;    // for the device, on this thread, likewise
  bool folded = false;
  bool sampled = false;
  RtMemorySample sample;
  bool stepped() const noexcept { return capacity != capacity_before; }
};

// The next frame from `distance`, its index the facts' own.
void fly(Rig& rig, f32 distance, std::vector<FrameFacts>& facts) {
  const RtStats& chain = rig.renderer.stats().rt;
  FrameFacts now;
  now.capacity_before = rig.scene.rt_capacity();
  now.bytes_before = rig.scene.rt_bytes();
  const u32 grows = chain.grows;
  const u32 shrinks = chain.shrinks;
  const u64 waits = gfx::device_waits_on_thread();
  rig.renderer.begin_frame();
  now.waits = gfx::device_waits_on_thread() - waits;
  now.grows = chain.grows - grows;
  now.shrinks = chain.shrinks - shrinks;
  now.capacity = rig.scene.rt_capacity();
  now.bytes = rig.scene.rt_bytes();
  const u64 last = rig.renderer.stats().last.frame;
  if (rig.renderer.stats().folded > 0 && last < facts.size()) {
    const RtMemorySample* sample = rig.renderer.rt_memory_sample();
    facts[last].folded = true;
    facts[last].sampled = sample != nullptr;
    if (sample != nullptr) facts[last].sample = *sample;
  }
  FrameDesc frame;
  frame.camera = orbit_camera(rig.data.center, rig.data.radius, distance, 0);
  frame.frame_index = facts.size();
  facts.push_back(now);
  std::string error;
  REQUIRE_MESSAGE(rig.renderer.submit_frame(frame, &error) != 0, error);
}

// `unstated`: the device reports no memory budget, for the two cases whose tail relays the chain.
// Under a budget the renderer swaps a relayout in or waits for it by what else holds the card's
// memory that minute (`GpuScene::rt_relayout_fits`); with none it always tries the swap. The way is
// the device's own overrides, which take the `VK_EXT_memory_budget` row away.
//
// **What else differs on such a device** is what `gfx::Device::memory_budget` answers, and nothing
// that is made: `valid` is false and the budget and the use are zero, the heaps' size stands, so
// the chain's budget and the cluster cache's are the card's as ever, and the allocator never asked
// for the extension. The others that ask it for room (a step of the chain, a growth of the cluster
// cache, the accumulation) go ahead without an answer, and a worker's step is not counted past a
// budget: none of them is what these two cases hold. **One thing cannot be held there**: that a
// sample's `used_before_bytes` is zero because nobody read the use, since a use read would be zero
// too. Those cases check instead that the driver was asked at the step, by the heaps' size.
bool open_device(gfx::Device& device, bool unstated = false) {
  std::string error;
  gfx::DeviceOptions options = renderer_test::device_options();
  if (unstated) options.overrides.absent.push_back("VK_EXT_memory_budget");
  if (device.create(options, &error) && traces(device)) return true;
  MESSAGE("skipped: tracing unavailable: " << error);
  return false;
}

}  // namespace

// ---- no device ----------------------------------------------------------------------------------

TEST_CASE("rt memory path: the grid gives the chain a capacity to come down from") {
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  MESSAGE(data.instances.size() << " instances and " << data.pair_count << " pairs");
  CHECK(load_is_many_smallest_steps(data));
  CHECK(tight_policy_steps_both_ways(data.pair_count));
}

TEST_CASE("rt memory path: one more instance outgrows the grid's stride and its first capacity") {
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(terrain_grid(), data, error), error);
  CHECK(tail_outgrows_the_load(data, tail_of(data)));
}

// The first capacity's case below reads one sample for two steps: the relayout, swapped, and then
// the capacity, waited for. The sampler joins them, from the first's capacity to the second's, and
// only the second's old bytes count as freed.
TEST_CASE("rt memory path: a relayout and a first capacity before one frame are one sample") {
  const gfx::Device device;
  DeviceMemorySource source;
  source.ask = [](void*, const gfx::Device&, gfx::MemoryBudget&) { return false; };
  RtChainHeld held{4000, 0, 1000, 0, 0};
  RtMemorySampler sampler;
  sampler.arm(RtMemorySampling::Steps, 1, 1, held, source);
  held.made_bytes += 30;  // the relayout's bottom-level set, the old one retired
  held.let_go_bytes += 20;
  sampler.step(device, held);
  held.capacity = 8192;  // the first capacity, all it held destroyed first
  held.made_bytes += 2000;
  held.let_go_bytes += 1010;
  held.freed_bytes += 1010;
  sampler.step(device, held);
  sampler.submitted(0);
  sampler.folded(0);
  REQUIRE(sampler.last() != nullptr);
  const RtMemorySample& sample = *sampler.last();
  CHECK(sample.steps == 2);
  CHECK(sample.capacity_from == 4000);
  CHECK(sample.capacity_to == 8192);
  CHECK(sample.made_bytes == 2030);
  CHECK(sample.let_go_bytes == 1030);
  CHECK(sample.freed_bytes == 1010);
  CHECK(sample.used_before_bytes == 0);
  CHECK_FALSE(sample.fell_back);
}

// ---- on a device --------------------------------------------------------------------------------

// **A step that is waited for** (`SceneRenderer::apply_rt_capacity` with `renderer.rt.swap_resize`
// false, which also keeps the step off the worker): the sample says that everything the step let go
// was destroyed before the driver was asked, so its use is the new set alone.
//
// The route is known by the capacity, which moved, by a wait for the device inside the same
// `begin_frame`, which a swapped step never makes, and by the worker's count, still zero. The
// cluster cache is off so that the frames build what they draw and the capacity is what moves.
TEST_CASE("rt memory path: a waited step's sample has all it let go freed first") {
  gfx::Device device;
  if (!open_device(device)) return;
  {
    std::string error;
    ScopedTunable waited("renderer.rt.swap_resize", "false");
    ScopedTunable per_frame("renderer.rt.cache", "false");
    Rig rig;
    {
      TightPolicy tight;
      REQUIRE_MESSAGE(rig.build(device, false, error), error);
    }
    REQUIRE(load_is_many_smallest_steps(rig.data));
    REQUIRE(tight_policy_steps_both_ways(rig.data.pair_count));
    std::vector<FrameFacts> facts;
    for (const f32 distance : {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f}) {
      for (u32 k = 0; k < 6; ++k)
        fly(rig, distance, facts);
    }
    rig.renderer.wait_idle();

    // The route, before any sample is read.
    u32 steps = 0;
    for (const FrameFacts& frame : facts) {
      if (!frame.stepped()) continue;
      REQUIRE(frame.waits > 0);
      REQUIRE(frame.grows + frame.shrinks == 1);
      steps += frame.folded ? 1u : 0u;
    }
    REQUIRE(steps > 0);
    REQUIRE(rig.renderer.stats().rt.worker_steps == 0);
    MESSAGE(steps << " waited steps in " << facts.size() << " frames");

    u64 made_before = 0;  // by the step before, once there was one
    for (usize f = 0; f < facts.size(); ++f) {
      const FrameFacts& frame = facts[f];
      if (!frame.folded) continue;
      CAPTURE(f);
      REQUIRE(frame.sampled == frame.stepped());
      if (!frame.sampled) continue;
      const RtMemorySample& sample = frame.sample;
      CHECK(sample.steps == 1);
      CHECK(sample.capacity_from == frame.capacity_before);
      CHECK(sample.capacity_to == frame.capacity);
      CHECK_FALSE(sample.fell_back);
      CHECK(sample.made_bytes > 0);
      CHECK(sample.let_go_bytes > 0);
      CHECK(sample.freed_bytes == sample.let_go_bytes);
      CHECK(frame.bytes_before + sample.made_bytes == frame.bytes + sample.let_go_bytes);
      // A waited step makes the whole set, so the next lets go exactly that.
      if (made_before != 0) CHECK(sample.let_go_bytes == made_before);
      made_before = sample.made_bytes;
      CHECK(sample.memory.device_local_bytes > 0);
      if (sample.memory.valid) CHECK(sample.used_before_bytes > 0);  // read as it asked for room
    }
  }
  device.destroy();
}

// **The fallback** (`SceneRenderer::begin_frame`): the step asked for could not be made, its old
// set is gone, and the chain takes the smallest step. One sample tells both, from the capacity
// before the failure, and says that it fell back.
//
// The failure is the test's (`GpuScene::fail_next`), and the steps are waited for because only
// those can fall back: a swapped one that fails is made again by waiting, and one the worker could
// not make leaves the old set standing. The route is known by the capacity and the counts
// together: in one `begin_frame` the capacity fell, to the smallest step, and the chain counted a
// **growth** and no shrink, since the smallest step was taken from the nothing the failure left.
// An ordinary step down counts a shrink.
TEST_CASE("rt memory path: a step that could not be made leaves a sample that fell back") {
  gfx::Device device;
  if (!open_device(device)) return;
  {
    std::string error;
    ScopedTunable waited("renderer.rt.swap_resize", "false");
    ScopedTunable per_frame("renderer.rt.cache", "false");
    Rig rig;
    {
      TightPolicy tight;
      REQUIRE_MESSAGE(rig.build(device, false, error), error);
    }
    REQUIRE(load_is_many_smallest_steps(rig.data));
    REQUIRE(tight_policy_steps_both_ways(rig.data.pair_count));
    std::vector<FrameFacts> facts;
    // The first step fails, the one down from every pair of the scene to what the frames build. The
    // rest of the path asks for more than the smallest step, so ordinary steps follow it.
    rig.scene.fail_next(GpuScene::Fault::rt_step);
    for (const f32 distance : {9.0f, 1.4f, 9.0f, 0.8f, 5.0f, 1.4f}) {
      for (u32 k = 0; k < 6; ++k)
        fly(rig, distance, facts);
    }
    rig.renderer.wait_idle();
    usize fell = 0;
    while (fell < facts.size() && !facts[fell].stepped())
      ++fell;
    // The route, before the sample is read.
    REQUIRE(fell < facts.size());
    REQUIRE(facts[fell].capacity == k_smallest);
    REQUIRE(facts[fell].capacity_before > k_smallest);
    REQUIRE(facts[fell].grows == 1);
    REQUIRE(facts[fell].shrinks == 0);

    REQUIRE(facts[fell].folded);
    REQUIRE(facts[fell].sampled);
    const RtMemorySample& sample = facts[fell].sample;
    MESSAGE("from " << sample.capacity_from << " clusters to " << sample.capacity_to << ", made "
                    << sample.made_bytes << " bytes and let go " << sample.let_go_bytes);
    CHECK(sample.fell_back);
    CHECK(sample.steps == 1);
    CHECK(sample.capacity_from == facts[fell].capacity_before);
    CHECK(sample.capacity_to == k_smallest);
    CHECK(sample.made_bytes > 0);
    CHECK(sample.let_go_bytes > 0);
    CHECK(sample.freed_bytes == sample.let_go_bytes);
    CHECK(facts[fell].bytes_before + sample.made_bytes == facts[fell].bytes + sample.let_go_bytes);
    if (sample.memory.valid) CHECK(sample.used_before_bytes > 0);

    // The next step is an ordinary one from there, and says nothing of the fallback.
    usize next = fell + 1;
    while (next < facts.size() && !facts[next].stepped())
      ++next;
    REQUIRE(next < facts.size());
    REQUIRE(facts[next].folded);
    REQUIRE(facts[next].sampled);
    CHECK(facts[next].sample.capacity_from == k_smallest);
    CHECK_FALSE(facts[next].sample.fell_back);
  }
  device.destroy();
}

// **A relayout that waits** (`SceneRenderer::set_dynamic_instances`): a tail outgrows the stride,
// the chain's step fails in the swapped relayout, and the renderer waits and lays the chain out
// whole. The capacity is kept and the buffers are not, so the sample is a step from a capacity to
// the same, with all it let go destroyed first.
//
// The device reports no memory budget (`open_device`): on a card too full for the swap to be tried,
// the planted failure would meet the waited lay-out instead, which has nothing to fall back to.
// The route is known by `TileStats::relayout_waits`, with the one relayout and the grown stride: a
// relayout that was swapped in raises no wait.
//
// **Three frames begin before the tail comes**: until one has been folded the same call goes on to
// size the first capacity again (the case after this one), and the sample would hold both.
TEST_CASE("rt memory path: a relayout that waited is a step from a capacity to the same") {
  gfx::Device device;
  if (!open_device(device, true)) return;
  REQUIRE_FALSE(device.features().memory_budget);
  {
    std::string error;
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, true, error), error);
    const SceneInstance tail = tail_of(rig.data);
    REQUIRE(tail_outgrows_the_load(rig.data, tail));
    std::vector<FrameFacts> facts;
    for (u32 k = 0; k < 3; ++k)
      fly(rig, 1.4f, facts);
    REQUIRE(rig.renderer.stats().folded > 0);

    const TileStats& tiles = rig.renderer.stats().tiles;
    const RtStats& chain = rig.renderer.stats().rt;
    const u64 relayouts = tiles.relayouts;
    const u64 relayout_waits = tiles.relayout_waits;
    const u32 steps = chain.grows + chain.shrinks;
    const u32 stride = rig.scene.pair_stride();
    const RtChainHeld before = rig.scene.rt_held();
    rig.scene.fail_next(GpuScene::Fault::rt_step);
    REQUIRE_MESSAGE(
        rig.renderer.set_dynamic_instances(std::span<const SceneInstance>(&tail, 1), &error),
        error);
    const RtChainHeld after = rig.scene.rt_held();
    // The route, before the sample is read.
    REQUIRE(rig.scene.pair_stride() > stride);
    REQUIRE(tiles.relayouts == relayouts + 1);
    REQUIRE(tiles.relayout_waits == relayout_waits + 1);
    REQUIRE_FALSE(rig.scene.relayout_pending());
    REQUIRE(chain.grows + chain.shrinks == steps);

    const usize told = facts.size();  // the first frame recorded after it
    for (u32 k = 0; k < 3; ++k)
      fly(rig, 1.4f, facts);
    rig.renderer.wait_idle();
    REQUIRE_FALSE(facts[told].stepped());
    REQUIRE(facts[told].folded);
    REQUIRE(facts[told].sampled);
    const RtMemorySample& sample = facts[told].sample;
    MESSAGE(std::string(rig.scene.rt_cache() ? "with" : "without")
            << " a cluster cache: " << sample.capacity_to << " clusters kept, made "
            << sample.made_bytes << " bytes and let go " << sample.let_go_bytes);
    CHECK(sample.steps == 1);
    CHECK(sample.capacity_from == before.capacity);
    CHECK(sample.capacity_to == before.capacity);
    CHECK(sample.references_from == before.references);
    CHECK(sample.references_to == before.references);
    CHECK(sample.made_bytes == after.made_bytes - before.made_bytes);
    CHECK(sample.let_go_bytes == after.let_go_bytes - before.let_go_bytes);
    CHECK(sample.made_bytes > 0);
    CHECK(sample.let_go_bytes > 0);
    CHECK(sample.freed_bytes == sample.let_go_bytes);
    CHECK(sample.memory.device_local_bytes > 0);  // the driver was asked at the step
    CHECK_FALSE(sample.fell_back);
    CHECK_FALSE(facts[told - 1].sampled);  // the frame before it had no step
  }
  device.destroy();
}

// **The first capacity, before any frame** (`SceneRenderer::set_dynamic_instances`): a tail that
// comes before the first frame grows the chain's layout and then its capacity, with nothing in
// flight. The first frame's sample is both, from the load's capacity to the one it is built
// against: the layout swapped in, its old buffers retired, and then the capacity, which destroyed
// what it replaced.
//
// The route is known by the capacity, which rose in the call with no frame begun, by a wait for
// the device in it, and by the chain's counts, still zero: a step at any other time is counted.
// The device reports no memory budget (`open_device`), so the relayout is one route, the swapped,
// whatever else the card holds, and its count of waits, still zero, says so.
TEST_CASE("rt memory path: the first capacity before any frame is in the first frame's sample") {
  gfx::Device device;
  if (!open_device(device, true)) return;
  REQUIRE_FALSE(device.features().memory_budget);
  {
    std::string error;
    ScopedTunable per_frame("renderer.rt.cache", "false");
    Rig rig;
    REQUIRE_MESSAGE(rig.build(device, true, error), error);
    const SceneInstance tail = tail_of(rig.data);
    REQUIRE(tail_outgrows_the_load(rig.data, tail));
    const TileStats& tiles = rig.renderer.stats().tiles;
    const RtStats& chain = rig.renderer.stats().rt;
    const RtChainHeld before = rig.scene.rt_held();
    const u64 waits = gfx::device_waits_on_thread();
    REQUIRE_MESSAGE(
        rig.renderer.set_dynamic_instances(std::span<const SceneInstance>(&tail, 1), &error),
        error);
    const RtChainHeld after = rig.scene.rt_held();
    // The route, before the sample is read.
    REQUIRE(after.capacity > before.capacity);
    REQUIRE(gfx::device_waits_on_thread() > waits);
    REQUIRE(tiles.relayouts == 1);
    REQUIRE(tiles.relayout_waits == 0);
    REQUIRE(chain.grows == 0);
    REQUIRE(chain.shrinks == 0);

    std::vector<FrameFacts> facts;
    for (u32 k = 0; k < 3; ++k)
      fly(rig, 1.4f, facts);
    rig.renderer.wait_idle();
    REQUIRE_FALSE(facts[0].stepped());
    REQUIRE(facts[0].folded);
    REQUIRE(facts[0].sampled);
    const RtMemorySample& sample = facts[0].sample;
    MESSAGE("from " << sample.capacity_from << " clusters to " << sample.capacity_to << " in "
                    << sample.steps << " steps, freed " << sample.freed_bytes << " of "
                    << sample.let_go_bytes << " bytes");
    CHECK(sample.steps == 2);
    CHECK(sample.capacity_from == before.capacity);
    CHECK(sample.capacity_to == after.capacity);
    CHECK(sample.made_bytes == after.made_bytes - before.made_bytes);
    CHECK(sample.let_go_bytes == after.let_go_bytes - before.let_go_bytes);
    CHECK(sample.freed_bytes == after.freed_bytes - before.freed_bytes);
    CHECK(sample.made_bytes > 0);
    CHECK(sample.freed_bytes > 0);
    CHECK(sample.freed_bytes < sample.let_go_bytes);  // the relayout's old buffers are retired
    CHECK(sample.memory.device_local_bytes > 0);      // the driver was asked at the step
    CHECK_FALSE(sample.fell_back);
  }
  device.destroy();
}
