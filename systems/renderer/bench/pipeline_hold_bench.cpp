// **What a live pipeline holds, by entry** (roadmap R404, its first stage; ADR-0087 decision 8;
// docs/experiments/pipelines-before-the-first-frame.md, "What a live pipeline holds", which has the
// commands, the table and what the figures cannot say). A streamed world may destroy the pipelines
// no loaded region needs; whether that is worth a rule depends on what one holds, which no source
// states. This bench makes a scene's list from its descriptions (`describe_scene_pipelines`, what
// `SceneRenderer::create_pipelines` creates) on a device of its own, with no scene, no frame and no
// renderer, and reads the process and the device round each creation and destruction.
//
//   engine_renderer_bench --filter=*pipeline_hold/1 --require-quiet
//
// under `tools/gpu-lock.ps1 run`, one process a case: the harness's own `--gpu-lock` refreshes its
// lease between benchmarks only, and one cold list may outlast it. Inside that hold a bench refuses
// to wait for quiet (T525), so it looks once and exits 4 on a busy machine: run the case again. The
// `*` anchors the filter: one without it is a substring, and `renderer.pipeline_hold/1` runs 1, 10,
// 11, 12 and 19 in turn.
//
// The cases: the tens are the tier (0 the traced one, 1 the vertex pipeline and the cascaded maps,
// on a device that reports the minimum card's absences), the units the list (0 no fact, 1 a
// streamed land with plants, 2 the same with water, 9 the facts ENGINE_PIPELINE_HOLD_FACTS names,
// comma separated, by their names in `ScenePipelineFacts`).
//
// **"Holds" is three counters, never one sum**, because they overlap (on Windows a byte of the
// card may be a byte of the commit too, gfx.md, "What the device holds"):
//   - commit: the process's private commit, the operating system's count, the driver's allocations
//     in this process included (`profiling::sample_process`; on Linux the data pages of statm);
//   - card and host: the driver's own count for this process of the device-local heaps and of the
//     others (`device_memory_report`, VK_EXT_memory_budget). The specification calls it an
//     estimate and does not say that a pipeline's code is in it, so a zero there is "not seen" and
//     never "free"; the control line shows the counter does move for a buffer;
//   - heap: of the commit, what the C runtime's heaps have handed out (`platform::heap_totals`).
// What the driver keeps outside the process and outside those heaps is not read here.
//
// **What is read when.** Every module is loaded first, so its SPIR-V is in no figure. Then: the
// floor (two readings with nothing between), the list made one by one (`first`: the compile's
// leavings and the cache's growth are in it, so it is an upper bound), destroyed (`kept` is what
// did not come back), made again from the cache (`held`, the list's figure), and with the whole
// list live each entry destroyed and made again k_repeats times (`freed` and `again`, the entry's
// figure: what a release would return and its return would take). Medians, and the widest reading.
// A pipeline sharing its code with another live one frees only its own part, as in a release.
//
// **The floor is not the resolution.** An allocator that takes blocks shows nothing of a pipeline
// that fits a block it already has, however still the counter is, so the run also prints the
// smallest change each counter showed (`step=resolution`) and the entries' freed figures summed
// beside the list's: a zero is "under one step", and the gap between the two sums is what the
// entries share or the steps hide. The heap's count is in bytes, the finest of them. `first`,
// `held` and `again` also hold the device's own record of each creation (a few hundred bytes,
// pipeline_batch.h); `freed` holds nothing but the destruction.
//
// The smoke run (`bench.renderer.gpu`, under the GPU lock by the device's creation) is the plain
// list of each tier cut to three light entries (two compute, one graphics), one repeat and no
// settling: fifteen creations a tier, the first three of them compiles, and never a resolve. It
// fails where a device opened and a pipeline would not build, and asks nothing of a byte or of a
// time, which are the driver's. In `bench.renderer`, which may open no device, every case here
// says so and returns. A run that names no cache directory measures the plain lists alone, so a
// bare `tools/dev.ps1 bench` never compiles a heavy resolve cold.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/platform/address_space.h>
#include <core/platform/thread.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/shader_library.h>
#include <domain/gfx/test_profile.h>
#include <foundation/bench/bench.h>
#include <foundation/gpu_lock/device_hold.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/settings.h>

#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>

using namespace engine;
using namespace engine::renderer;

namespace {

constexpr u32 k_repeats = 5;
// A driver may give memory back on a thread of its own after the destroy returns.
constexpr u32 k_settle_ms = 50;
constexpr u64 k_control_bytes = u64{64} << 20;

constexpr const char* k_env_facts = "ENGINE_PIPELINE_HOLD_FACTS";
constexpr const char* k_env_cache = "ENGINE_PIPELINE_HOLD_CACHE";

struct FactName {
  const char* name;
  bool ScenePipelineFacts::* member;
};
// Every fact that keys a described pipeline. The sky's are left out: its tables, the overlay and
// the frame passes are made outside `create_pipelines` and have no description.
constexpr FactName k_facts[] = {
    {"water", &ScenePipelineFacts::water},
    {"terrain", &ScenePipelineFacts::terrain},
    {"stochastic", &ScenePipelineFacts::stochastic},
    {"foliage", &ScenePipelineFacts::foliage},
    {"light_cap", &ScenePipelineFacts::light_cap},
    {"specular", &ScenePipelineFacts::specular},
    {"reflect", &ScenePipelineFacts::reflect},
    {"transmit", &ScenePipelineFacts::transmit},
    {"projection", &ScenePipelineFacts::projection},
    {"masked", &ScenePipelineFacts::masked},
    {"morphed", &ScenePipelineFacts::morphed},
    {"dynamic", &ScenePipelineFacts::dynamic},
    {"trail", &ScenePipelineFacts::trail},
    {"rt_cache", &ScenePipelineFacts::rt_cache},
    {"wet_reach", &ScenePipelineFacts::wet_reach},
    {"water_reflect_pass", &ScenePipelineFacts::water_reflect_pass},
    {"pane_share", &ScenePipelineFacts::pane_share},
    {"vertex_color", &ScenePipelineFacts::vertex_color},
    {"tint", &ScenePipelineFacts::tint},
    {"whitecaps", &ScenePipelineFacts::whitecaps},
    {"live_fit", &ScenePipelineFacts::live_fit},
    {"coat", &ScenePipelineFacts::coat},
    {"unshadowed_lamps", &ScenePipelineFacts::unshadowed_lamps},
};

constexpr const char* k_land = "terrain,stochastic,foliage,masked,dynamic,rt_cache";
constexpr const char* k_land_water = "water,terrain,stochastic,foliage,masked,dynamic,rt_cache";

// A bench that cannot measure what it was asked for stops the run, as a failed setup does.
[[noreturn]] void refuse(const std::string& why) {
  std::fflush(stdout);
  std::fprintf(stderr, "pipeline-hold: %s\n", why.c_str());
  std::fflush(stderr);
  std::abort();
}

ScenePipelineFacts facts_named(std::string_view names) {
  ScenePipelineFacts facts;
  while (!names.empty()) {
    const usize comma = names.find(',');
    const std::string_view one = names.substr(0, comma);
    names = comma == std::string_view::npos ? std::string_view() : names.substr(comma + 1);
    if (one.empty()) continue;
    bool known = false;
    for (const FactName& fact : k_facts) {
      if (one != fact.name) continue;
      facts.*fact.member = true;
      known = true;
    }
    if (!known) refuse("no fact that keys a described pipeline is named " + std::string(one));
  }
  return facts;
}

struct Reading {
  u64 commit = 0;  // 0: the platform does not say
  u64 heap = 0;
  u64 card = 0;
  u64 host = 0;
  u64 card_blocks = 0;  // the engine's own allocator's, for the control
  bool driver = false;  // the driver counts (VK_EXT_memory_budget)
};

Reading read_now(gfx::Device& device) {
  device.wait_idle();
  if (!bench::smoke_mode()) platform::sleep_ms(k_settle_ms);
  Reading out;
  out.commit = profiling::sample_process().private_bytes;
  platform::HeapTotals heap;
  if (platform::heap_totals(heap)) out.heap = heap.allocated;
  gfx::DeviceMemoryReport report;
  if (gfx::device_memory_report(device, report)) {
    out.card = report.device_local_usage_bytes;
    out.host = report.host_usage_bytes;
    out.card_blocks = report.device_local_block_bytes;
    out.driver = device.features().memory_budget;
  }
  return out;
}

f64 kib(u64 after, u64 before) {
  return (static_cast<f64>(after) - static_cast<f64>(before)) / 1024.0;
}

f64 median_of(Vector<f64> values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const u32 half = values.size() / 2;
  return values.size() % 2 != 0 ? values[half] : 0.5 * (values[half - 1] + values[half]);
}

f64 spread_of(const Vector<f64>& values) {
  if (values.empty()) return 0.0;
  const auto [low, high] = std::minmax_element(values.begin(), values.end());
  return *high - *low;
}

// The smallest change a counter has shown, in KiB; zero while it has shown none.
void note_step(f64& least, f64 change) {
  const f64 size = std::abs(change);
  if (size > 0.0 && (least <= 0.0 || size < least)) least = size;
}

// One entry of the list, made or not. A compute pipeline comes with a layout of its own, which
// goes with it.
struct Entry {
  ScenePipelineDesc desc;
  std::string name;
  u64 spirv_bytes = 0;
  gfx::ComputePipeline compute;
  gfx::PipelineHandle pipeline;
  // What the readings say of it.
  f64 first_commit = 0.0;
  f64 first_card = 0.0;
  f64 first_ms = 0.0;
  bool first_cached = false;
  Vector<f64> freed_commit, freed_heap, freed_card, again_commit, again_card, again_ms;
  u32 again_cached = 0;
};

struct Rig {
  gfx::Device device;
  gfx::ShaderLibrary shaders;
  gfx::BindlessSet bindless;
};

// The description made real, as `SceneRenderer::create_described` makes it. Milliseconds of the
// call; `cached` is the driver's word that the device's cache held it.
f64 make(Rig& rig, Entry& entry, bool& cached) {
  const ScenePipelineDesc& d = entry.desc;
  std::string why;
  const gfx::Shader* stage = rig.shaders.get(d.module, &why);
  const gfx::Shader* fragment =
      d.fragment_module != nullptr ? rig.shaders.get(d.fragment_module, &why) : nullptr;
  if (stage == nullptr || (d.fragment_module != nullptr && fragment == nullptr))
    refuse(entry.name + ": " + why);
  bool ok = false;
  const gfx::PipelineJobScope scope(false);  // for its tally, which says what came from the cache
  const i64 begin = time::monotonic_ns();
  switch (d.kind) {
    case ScenePipelineKind::compute: {
      const gfx::DescriptorSetLayoutHandle set = rig.bindless.layout();
      const std::span<const gfx::DescriptorSetLayoutHandle> sets(&set, d.bindless_set ? 1u : 0u);
      ok = gfx::create_compute_pipeline(rig.device, stage->module, d.entry, sets, d.push_bytes,
                                        d.specialization, entry.compute, &why);
      break;
    }
    case ScenePipelineKind::graphics: {
      gfx::GraphicsPipelineDesc g;
      g.vertex = stage->module;
      g.vertex_entry = d.entry;
      if (fragment != nullptr) g.fragment = fragment->module;
      if (d.fragment_entry != nullptr) g.fragment_entry = d.fragment_entry;
      g.layout = rig.bindless.pipeline_layout();
      g.color_format = d.color_format;
      g.depth_format = d.depth_format;
      g.depth_test = d.depth_test;
      g.depth_write = d.depth_write;
      g.specialization = d.specialization;
      ok = gfx::create_graphics_pipeline(rig.device, g, entry.pipeline, &why);
      break;
    }
    case ScenePipelineKind::mesh: {
      gfx::MeshPipelineDesc m;
      m.mesh = stage->module;
      m.mesh_entry = d.entry;
      if (fragment != nullptr) {
        m.fragment = fragment->module;
        m.fragment_entry = d.fragment_entry;
      }
      m.layout = rig.bindless.pipeline_layout();
      m.color_format = d.color_format;
      m.depth_format = d.depth_format;
      m.depth_test = d.depth_test;
      m.depth_write = d.depth_write;
      ok = gfx::create_mesh_pipeline(rig.device, m, entry.pipeline, &why);
      break;
    }
  }
  const f64 ms = static_cast<f64>(time::monotonic_ns() - begin) * 1.0e-6;
  if (!ok) refuse(entry.name + " would not build: " + why);
  cached = scope.tally().from_cache > 0;
  return ms;
}

void unmake(Rig& rig, Entry& entry) {
  if (entry.desc.kind == ScenePipelineKind::compute) {
    gfx::destroy_compute_pipeline(rig.device, entry.compute);
    entry.compute = {};
  } else {
    gfx::destroy_pipeline(rig.device, entry.pipeline);
    entry.pipeline = {};
  }
}

void unmake_all(Rig& rig, Vector<Entry>& list) {
  for (Entry& entry : list)
    unmake(rig, entry);
}

// Whether the counters are there at all, for a reader of a zero.
const char* counted(const Reading& r) {
  if (r.commit == 0) return r.driver ? "driver" : "none";
  return r.driver ? "commit+driver" : "commit";
}

void print_step(i64 which, const char* step, const Reading& after, const Reading& before) {
  std::printf(
      "pipeline-hold case=%lld step=%s commit_kib=%.1f heap_kib=%.1f card_kib=%.1f "
      "host_kib=%.1f card_blocks_kib=%.1f counters=%s\n",
      static_cast<long long>(which), step, kib(after.commit, before.commit),
      kib(after.heap, before.heap), kib(after.card, before.card), kib(after.host, before.host),
      kib(after.card_blocks, before.card_blocks), counted(after));
}

void measure(i64 which, Rig& rig, Vector<Entry>& list) {
  const u32 repeats = bench::smoke_mode() ? 1 : k_repeats;
  // The bench's own room, taken before the first reading so that none of it is in a figure.
  for (Entry& entry : list) {
    for (Vector<f64>* values : {&entry.freed_commit, &entry.freed_heap, &entry.freed_card,
                                &entry.again_commit, &entry.again_card, &entry.again_ms})
      values->reserve(repeats);
  }

  // The floor: what the counters move by when nothing is made.
  Vector<f64> floor_commit;
  Vector<f64> floor_card;
  floor_commit.reserve(repeats);
  floor_card.reserve(repeats);
  Reading last = read_now(rig.device);
  for (u32 r = 0; r < repeats; ++r) {
    const Reading next = read_now(rig.device);
    floor_commit.push_back(kib(next.commit, last.commit));
    floor_card.push_back(kib(next.card, last.card));
    last = next;
  }
  std::printf(
      "pipeline-hold case=%lld step=floor commit_kib=%.1f commit_spread_kib=%.1f card_kib=%.1f "
      "card_spread_kib=%.1f\n",
      static_cast<long long>(which), median_of(floor_commit), spread_of(floor_commit),
      median_of(floor_card), spread_of(floor_card));

  const Reading start = last;
  u32 first_cached = 0;
  for (Entry& entry : list) {
    entry.first_ms = make(rig, entry, entry.first_cached);
    const Reading next = read_now(rig.device);
    entry.first_commit = kib(next.commit, last.commit);
    entry.first_card = kib(next.card, last.card);
    first_cached += entry.first_cached ? 1u : 0u;
    last = next;
  }
  print_step(which, "first", last, start);
  unmake_all(rig, list);
  const Reading emptied = read_now(rig.device);
  print_step(which, "kept", emptied, start);

  u32 again_cached = 0;
  f64 again_ms = 0.0;
  for (Entry& entry : list) {
    bool cached = false;
    again_ms += make(rig, entry, cached);
    again_cached += cached ? 1u : 0u;
  }
  const Reading full = read_now(rig.device);
  print_step(which, "held", full, emptied);

  f64 step_commit = 0.0;
  f64 step_heap = 0.0;
  f64 step_card = 0.0;
  for (Entry& entry : list) {
    for (u32 r = 0; r < repeats; ++r) {
      const Reading live = read_now(rig.device);
      unmake(rig, entry);
      const Reading gone = read_now(rig.device);
      bool cached = false;
      entry.again_ms.push_back(make(rig, entry, cached));
      const Reading back = read_now(rig.device);
      entry.freed_commit.push_back(kib(live.commit, gone.commit));
      entry.freed_heap.push_back(kib(live.heap, gone.heap));
      entry.freed_card.push_back(kib(live.card, gone.card));
      note_step(step_commit, entry.freed_commit.back());
      note_step(step_heap, entry.freed_heap.back());
      note_step(step_card, entry.freed_card.back());
      entry.again_commit.push_back(kib(back.commit, gone.commit));
      entry.again_card.push_back(kib(back.card, gone.card));
      entry.again_cached += cached ? 1u : 0u;
    }
  }
  const Reading before_end = read_now(rig.device);
  unmake_all(rig, list);
  print_step(which, "returned", before_end, read_now(rig.device));

  // The control: a buffer of a known size, so a card column of zeros can be told from a counter
  // that does not move. The allocator may take a larger block for it: card_blocks says how much.
  const Reading without = read_now(rig.device);
  gfx::BufferResource control;
  std::string why;
  if (!gfx::create_buffer(rig.device, k_control_bytes, gfx::BufferUsage::Storage, false, control,
                          &why)) {
    refuse("the control buffer: " + why);
  }
  print_step(which, "control", read_now(rig.device), without);
  gfx::destroy_buffer(rig.device, control);

  // What a zero above means: the counter's smallest step in this run (0.0: it never moved), and
  // the entries' freed figures summed, to be read against the list's `held`.
  f64 sum_commit = 0.0;
  f64 sum_heap = 0.0;
  f64 sum_card = 0.0;
  for (const Entry& e : list) {
    sum_commit += median_of(e.freed_commit);
    sum_heap += median_of(e.freed_heap);
    sum_card += median_of(e.freed_card);
  }
  std::printf(
      "pipeline-hold case=%lld step=resolution commit_kib=%.3f heap_kib=%.3f card_kib=%.3f\n",
      static_cast<long long>(which), step_commit, step_heap, step_card);
  std::printf(
      "pipeline-hold case=%lld entries=%u first_from_cache=%u again_from_cache=%u "
      "again_ms_sum=%.2f freed_sum_commit_kib=%.1f freed_sum_heap_kib=%.1f "
      "freed_sum_card_kib=%.1f\n",
      static_cast<long long>(which), static_cast<u32>(list.size()), first_cached, again_cached,
      again_ms, sum_commit, sum_heap, sum_card);
  for (const Entry& e : list) {
    std::printf(
        "pipeline-hold case=%lld entry=\"%s\" spirv_kib=%.1f first_commit_kib=%.1f "
        "first_card_kib=%.1f first_ms=%.2f first_cached=%d freed_commit_kib=%.1f "
        "freed_commit_spread_kib=%.1f freed_heap_kib=%.1f freed_card_kib=%.1f "
        "again_commit_kib=%.1f again_card_kib=%.1f again_ms=%.3f again_ms_spread=%.3f "
        "again_cached=%u/%u\n",
        static_cast<long long>(which), e.name.c_str(), static_cast<f64>(e.spirv_bytes) / 1024.0,
        e.first_commit, e.first_card, e.first_ms, e.first_cached ? 1 : 0, median_of(e.freed_commit),
        spread_of(e.freed_commit), median_of(e.freed_heap), median_of(e.freed_card),
        median_of(e.again_commit), median_of(e.again_card), median_of(e.again_ms),
        spread_of(e.again_ms), e.again_cached, repeats);
  }
  std::fflush(stdout);
}

// The directory the device's pipeline cache is read from and written to: one the run names, so a
// first process may compile the list and a second measure it with nothing compiled, or the bench's
// own scratch, which goes with the process.
std::string cache_directory() {
  const std::string named = test::detail::environment(k_env_cache);
  if (!named.empty()) {
    if (!std::filesystem::path(named).is_absolute())
      refuse(std::string(k_env_cache) + " is not an absolute path");
    return named;
  }
  static const test::TempDir scratch("pipeline_hold");
  if (!scratch.ok()) refuse("no scratch directory");
  return scratch.file("cache");
}

void run_hold(bench::State& state) {
  const i64 which = state.arg();
  const bool vertex = which >= 10;
  const i64 list_id = which % 10;
  if (bench::smoke_mode() && list_id != 0) {
    std::printf("pipeline-hold case=%lld left out of the smoke run\n",
                static_cast<long long>(which));
    return;
  }
  // The module's smoke run without the `gpu` label may open no device (device_hold.h,
  // `k_env_test_devices`); the test beside it with the label runs these cases.
  if (test::detail::environment(gpu_lock::k_env_test_devices) == "forbidden") {
    std::printf("pipeline-hold case=%lld left to bench.renderer.gpu\n",
                static_cast<long long>(which));
    return;
  }
  const std::string named = test::detail::environment(k_env_facts);
  if (list_id == 9 && named.empty()) {
    std::printf("pipeline-hold case=%lld skipped: %s names no facts\n",
                static_cast<long long>(which), k_env_facts);
    return;
  }
  if (list_id != 0 && test::detail::environment(k_env_cache).empty()) {
    std::printf(
        "pipeline-hold case=%lld skipped: %s names no directory, and this list compiles a "
        "heavy resolve cold without one\n",
        static_cast<long long>(which), k_env_cache);
    return;
  }
  const std::string names = list_id == 9   ? named
                            : list_id == 2 ? std::string(k_land_water)
                            : list_id == 1 ? std::string(k_land)
                                           : std::string();
  const ScenePipelineFacts facts = facts_named(names);

  const std::string manifest = test::data_path(ENGINE_SHADER_MANIFEST, "shaders/manifest.json");
  if (!test::path_exists(manifest)) {
    std::printf("pipeline-hold case=%lld skipped: no shader manifest at %s\n",
                static_cast<long long>(which), manifest.c_str());
    return;
  }

  // The bench main turns every cache off; here the cache is the subject, in a directory of the
  // bench's own (or the run's), so "1" gives the word back to the options.
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  gfx::DeviceOptions options;
  options.pipeline_cache_dir = cache_directory();
  const std::string profile = test::detail::environment(gfx::k_test_device_env);
  if (vertex) {
    options.overrides = gfx::test_profile_overrides("titanxp");
  } else if (bench::smoke_mode() && !profile.empty()) {  // never a measured run's
    options.overrides = gfx::test_profile_overrides(profile);
  }
  // The two tiers open a device each, and the bench main sets no deadline as the test main does:
  // one for both, so that two waits for the lock cannot outlast the test's timeout.
  if (bench::smoke_mode() && test::detail::environment(gpu_lock::k_env_wait_until).empty()) {
    static const test::ScopedEnv until(
        gpu_lock::k_env_wait_until,
        std::to_string(time::wall_unix_ms() / 1000 + gpu_lock::k_default_wait_s));
  }
  Rig rig;
  std::string why;
  if (!rig.device.create(options, &why)) {
    std::printf("pipeline-hold case=%lld skipped, no device: %s\n", static_cast<long long>(which),
                why.c_str());
    return;
  }

  RenderSettings settings;
  settings.raster = vertex ? RasterMode::Vertex : RasterMode::RayTrace;
  settings.shadows = vertex ? ShadowMode::Cascaded : ShadowMode::RayTraced;
  // With no scene to say that something moves, the pool's passes are asked for by the facts whose
  // content moves: plants that sway, a trail that bends them, morph targets.
  settings.deform = facts.foliage || facts.trail || facts.morphed;
  ResolvedSettings resolved;
  resolve_settings(settings, rig.device.features(), nullptr, resolved);
  if (!vertex && !(resolved.ray_path && resolved.shadows)) {
    std::printf("pipeline-hold case=%lld skipped: the device does not trace\n",
                static_cast<long long>(which));
    return;
  }
  // The bounce is a tunable, which a bench has no flag for: the lists with content have its two
  // passes, as a traced scene at the measured settings does; the plain list keeps the default.
  if (!vertex && list_id != 0) resolved.gi_mode = GiMode::Bounce;

  if (!rig.shaders.create(&rig.device, &why) || !rig.shaders.load_manifest(manifest, &why) ||
      !rig.bindless.create(rig.device, GpuScene::bindless_config(), &why)) {
    refuse("setup: " + why);
  }
  ScenePipelineOptions list_options;
  list_options.diagnose = resolve_diagnose_of(resolved);
  list_options.classes = resolve_classes_tunable();
  Vector<Entry> list;
  for (const ScenePipelineDesc& desc :
       describe_scene_pipelines(facts, resolved, list_options, gfx::Format::R8G8B8A8Unorm)) {
    // The smoke run's three: small modules, both kinds every tier makes.
    if (bench::smoke_mode() && desc.slot != ScenePipelineSlot::fold &&
        desc.slot != ScenePipelineSlot::hiz && desc.slot != ScenePipelineSlot::vertex)
      continue;
    Entry entry;
    entry.desc = desc;
    const ScenePipeline name = scene_pipeline_of(desc);
    entry.name = name.shader + ":" + name.entry;
    const gfx::Shader* stage = rig.shaders.get(desc.module, &why);
    if (stage == nullptr) refuse(entry.name + ": " + why);
    entry.spirv_bytes = u64{stage->spirv.size()} * sizeof(u32);
    if (desc.fragment_module != nullptr &&
        std::string_view(desc.fragment_module) != std::string_view(desc.module)) {
      const gfx::Shader* fragment = rig.shaders.get(desc.fragment_module, &why);
      if (fragment == nullptr) refuse(entry.name + ": " + why);
      entry.spirv_bytes += u64{fragment->spirv.size()} * sizeof(u32);
    }
    list.push_back(std::move(entry));
  }
  if (list.empty()) refuse("the list is empty");

  // Once a process and case: the harness calls the body again for each of its repeats.
  static u64 measured = 0;
  const u64 bit = u64{1} << static_cast<u32>(which);
  if ((measured & bit) == 0) {
    measured |= bit;
    const gfx::PipelineCacheReport& cache = rig.device.pipeline_cache();
    std::printf(
        "pipeline-hold case=%lld tier=%s facts=\"%s\" gi=%d deform=%d device=\"%s\" "
        "cache_loaded_kib=%.1f\n",
        static_cast<long long>(which), vertex ? "vertex" : "traced", names.c_str(),
        static_cast<int>(resolved.gi_mode), resolved.deform_pass ? 1 : 0,
        rig.device.adapter().name.c_str(), static_cast<f64>(cache.loaded_bytes) / 1024.0);
    measure(which, rig, list);
  }

  // The harness's row: the whole list made one after another from the device's cache, which holds
  // it after this untimed pass.
  bool cached = false;
  for (Entry& entry : list)
    (void)make(rig, entry, cached);
  unmake_all(rig, list);
  while (state.keep_running()) {
    for (Entry& entry : list)
      bench::keep(make(rig, entry, cached));
    state.pause_timing();
    unmake_all(rig, list);
    state.resume_timing();
  }
  state.set_items(list.size());
}

}  // namespace

ENGINE_BENCH_ARGS(pipeline_hold, "renderer.pipeline_hold", 0, 1, 2, 9, 10, 11, 12, 19) {
  run_hold(state);
}
