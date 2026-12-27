// What a river's worth of tiles costs to step (roadmap W435;
// docs/experiments/water-step-on-the-card.md, "A river's worth of tiles"): a generated
// winding channel and the tributary that joins it (tests/winding_reach.h) over 8 to 64 tiles of 64
// cells a side at 0.25 m, a tenth, a quarter, a half and all of the cells under water. Two things
// are stepped, and they are not the same thing:
//
// - water_live.reach.whole_* and .wet_* are the card's step, every cell or the wet workgroups alone
//   (StepOptions::wet_groups), over the one rectangle a live area is today. The card has no tiles
//   that wake and retire until W253's next form, so a tile's milliseconds and bytes here are the
//   rectangle's over the tiles it covers. They need a card, and a bench does not take the machine's
//   GPU lock by itself: pass --gpu-lock to this executable, or -GpuLock to tools/dev.ps1 bench.
// - water_live.reach.tiles_* is the reference's TiledArea in double on one CPU thread, every tile
//   awake (each holds some of the water at every share). It needs none.
//
// The state is put back every 256 steps or fewer, untimed: about 5 s at the step this water allows,
// in which it moves some 4 m along a reach of 64 m or more. The least share of the cells seen under
// water before each putting back is printed beside the share asked for.
#include "../tests/winding_reach.h"

#include <core/time/time.h>
#include <foundation/bench/bench.h>
#include <systems/water_live/tiles.h>
#include <systems/water_live/water_live.h>

#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace engine;
using water_live_test::winding_reach;
using water_live_test::WindingReach;

namespace {

constexpr u32 k_batch = 16;          // steps a batch
constexpr u32 k_reset_batches = 16;  // 256 steps
constexpr u32 k_reset_ticks = 240;   // the reference's, 4 s
constexpr f64 k_tick_s = 1.0 / 60.0;

f64 percentile(std::vector<f64> v, f64 p) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  const usize k = static_cast<usize>(std::ceil(p * static_cast<f64>(v.size()))) - 1;
  return v[std::min(k, v.size() - 1)];
}

void idle(bench::State& state) {
  while (state.keep_running()) {
  }
}

f64 percent_wet(const std::vector<f64>& depth) {
  usize wet = 0;
  for (const f64 h : depth)
    wet += h > 0.0 ? 1u : 0u;
  return 100.0 * static_cast<f64>(wet) / static_cast<f64>(depth.size());
}

// What the card gave the step, by the allocator's own count: its buffers and their rounding.
struct StepBytes {
  u64 device = 0;
  u64 host = 0;
};

// The rectangle stepped on `device`; false with `error` said.
bool step_rectangle(bench::State& state, const gfx::Device& device, const WindingReach& reach,
                    u32 percent, bool wet_groups, std::string& error) {
  gfx::DeviceMemoryReport before, after;
  water_live::StepOptions options;
  options.wet_groups = wet_groups;
  water_live::DeviceStep step;
  if (!gfx::device_memory_report(device, before)) {
    error = "no memory report";
    return false;
  }
  if (!step.create(device, reach.config, options, &error)) return false;
  if (!gfx::device_memory_report(device, after)) {
    error = "no memory report";
    return false;
  }
  if (step.runs_wet_groups() != wet_groups) {
    error = "the step did not take the form asked for";
    return false;
  }
  const StepBytes bytes{after.device_local_allocation_bytes - before.device_local_allocation_bytes,
                        after.host_allocation_bytes - before.host_allocation_bytes};
  gfx::GpuTimer timer;
  if (!step.set_bed(reach.bed, 0.0, &error) || !step.set_manning(reach.manning, &error) ||
      !step.write_state(reach.h, reach.hu, reach.hv, &error) ||
      !timer.create(device, 1, 4 * k_batch, &error))
    return false;

  std::vector<f64> step_ms, dt_ms, mark_ms, update_ms;
  std::vector<f64> h(reach.h.size()), hu(reach.h.size()), hv(reach.h.size());
  f64 least_wet = 100.0;
  f64 time_s = 0.0;
  u64 steps = 0;
  u32 batches = 0;
  bool measuring = false;
  // The zones of the batch before: a step begins at each "water.dt".
  const auto collect = [&]() {
    if (!measuring) return;
    f64 current = -1.0;
    for (const gfx::GpuTimer::Zone& z : timer.results()) {
      if (std::strcmp(z.name, "water.dt") == 0) {
        if (current >= 0.0) step_ms.push_back(current);
        current = z.ms;
        dt_ms.push_back(z.ms);
        continue;
      }
      current += z.ms;
      (std::strcmp(z.name, "water.mark") == 0 ? mark_ms : update_ms).push_back(z.ms);
    }
    if (current >= 0.0) step_ms.push_back(current);
  };
  // What the state came to since it was last put back.
  const auto look = [&]() {
    water_live::Ledger ledger;
    if (!step.read_ledger(ledger, &error) || !step.read_state(h, hu, hv, &error)) return false;
    time_s += ledger.time_s;
    steps += ledger.steps;
    least_wet = std::min(least_wet, percent_wet(h));
    return true;
  };
  const auto batch = [&]() {
    gfx::RenderGraph graph(device);
    step.record(graph, k_batch, std::numeric_limits<f32>::infinity(), &timer);
    if (!graph.compile(&error)) return false;
    if (!gfx::submit_immediate(
            device,
            [&](gfx::CommandList commands) {
              timer.begin_frame(commands, 0);
              collect();
              graph.execute(commands);
              timer.end_frame(commands);
            },
            &error))
      return false;
    if (++batches % k_reset_batches != 0) return true;
    state.pause_timing();
    const bool back = look() && step.write_state(reach.h, reach.hu, reach.hv, &error);
    state.resume_timing();
    return back;
  };

  bool ok = true;
  for (u32 i = 0; ok && i < 4; ++i)  // a warm-up the zones do not count
    ok = batch();
  // The first measured frame reads the last warm-up batch, whose zones are steps like any other.
  measuring = true;
  while (state.keep_running()) {
    if (ok) ok = batch();
  }
  if (!ok) return false;
  // One more frame to read the last batch's zones.
  if (!gfx::submit_immediate(
          device,
          [&](gfx::CommandList commands) {
            timer.begin_frame(commands, 0);
            collect();
            timer.end_frame(commands);
          },
          &error) ||
      !look())
    return false;
  if (step_ms.empty()) return true;

  const char* form = wet_groups ? "wet" : "whole";
  const f64 tiles = static_cast<f64>(reach.tiles);
  const f64 median = percentile(step_ms, 0.5);
  std::printf(
      "water_live.reach.%s/%u tiles, %u %% wet: gpu sub-step median %.4f ms p95 %.4f ms (dt %.4f, "
      "mark %.4f, update %.4f), %.6f ms a tile of the rectangle, mean dt %.5f s, "
      "least wet %.2f %%, n=%zu\n",
      form, reach.tiles, percent, median, percentile(step_ms, 0.95), percentile(dt_ms, 0.5),
      percentile(mark_ms, 0.5), percentile(update_ms, 0.5), median / tiles,
      steps > 0 ? time_s / static_cast<f64>(steps) : 0.0, least_wet, step_ms.size());
  std::printf(
      "water_live.reach.%s/%u tiles, %u %% wet: %.0f bytes a tile on the device and %.0f of the "
      "host's\n",
      form, reach.tiles, percent, static_cast<f64>(bytes.device) / tiles,
      static_cast<f64>(bytes.host) / tiles);
  if (wet_groups) {
    u32 ran = 0;
    std::vector<u32> words(usize{step.group_count()} * water_live::k_wet_words_a_group);
    if (!step.read_wet_groups(words, ran, &error)) return false;
    std::printf("water_live.reach.%s/%u tiles, %u %% wet: %u of %u workgroups ran\n", form,
                reach.tiles, percent, ran, step.group_count());
  }
  return true;
}

void run_card(bench::State& state, u32 percent, bool wet_groups) {
  // CTest's smoke run may open no device; the step's own cases are water_live.gpu's.
  if (bench::smoke_mode()) return idle(state);
  gfx::Device device;
  std::string error;
  if (!device.create(gfx::DeviceOptions{}, &error)) {
    std::printf("water_live.reach: no device (%s)\n", error.c_str());
    return idle(state);
  }
  const WindingReach reach = winding_reach(static_cast<u32>(state.arg()), percent);
  if (!step_rectangle(state, device, reach, percent, wet_groups, error)) {
    std::printf("water_live.reach: %s\n", error.c_str());
    idle(state);
  }
  state.set_items(u64{k_batch} * reach.h.size());
  device.destroy();
}

void run_tiles(bench::State& state, u32 percent) {
  const u32 tiles = static_cast<u32>(state.arg());
  // The smoke run shows that the variant runs; the smallest reach shows it.
  if (bench::smoke_mode() && tiles != 8) return idle(state);
  const WindingReach reach = winding_reach(tiles, percent);
  const water_live::DomainDesc domain = water_live_test::winding_domain(reach);
  water_live::TiledArea area;
  std::string error;
  const auto put_back = [&]() {
    if (!area.create(domain, {}, &error)) return false;
    for (u32 t = 0; t < area.tile_count(); ++t)
      area.wake(t, water_live::TileWake::event);
    return true;
  };
  if (!put_back()) {
    std::printf("water_live.reach.tiles: %s\n", error.c_str());
    return idle(state);
  }
  std::vector<f64> depth(reach.h.size());
  f64 least_wet = 100.0;
  const auto look = [&]() {
    for (u32 y = 0; y < reach.config.ny; ++y)
      for (u32 x = 0; x < reach.config.nx; ++x)
        depth[usize{y} * reach.config.nx + x] = area.depth(x, y);
    least_wet = std::min(least_wet, percent_wet(depth));
  };
  area.advance(k_tick_s);  // a warm-up: each tile's scratch is made at its first step
  std::vector<f64> step_ms;
  u32 ticks = 1;
  bool ok = true;
  while (state.keep_running()) {
    if (!ok) continue;
    const i64 from = time::monotonic_ns();
    const u64 taken = area.advance(k_tick_s);
    const i64 to = time::monotonic_ns();
    if (taken > 0) step_ms.push_back(static_cast<f64>(to - from) * 1e-6 / static_cast<f64>(taken));
    if (++ticks % k_reset_ticks != 0) continue;
    state.pause_timing();
    look();
    ok = put_back();
    if (ok) area.advance(k_tick_s);
    ++ticks;
    state.resume_timing();
  }
  look();
  state.set_items(reach.h.size());
  if (!ok) {
    std::printf("water_live.reach.tiles: %s\n", error.c_str());
    return;
  }
  if (bench::smoke_mode() || step_ms.empty()) return;
  const f64 median = percentile(step_ms, 0.5);
  std::printf(
      "water_live.reach.tiles/%u, %u %% wet: cpu sub-step median %.4f ms p95 %.4f ms, %.6f ms a "
      "tile, %u of %u tiles awake, %llu bytes of pages a tile (the bed and the step's scratch not "
      "counted), least wet %.2f %%, n=%zu\n",
      tiles, percent, median, percentile(step_ms, 0.95), median / static_cast<f64>(tiles),
      area.awake_count(), area.tile_count(), static_cast<unsigned long long>(area.page_bytes()),
      least_wet, step_ms.size());
}

}  // namespace

// The card's step over the rectangle: every cell, then the wet workgroups alone, share by share.
ENGINE_BENCH_ARGS(water_live_reach_whole_tenth, "water_live.reach.whole_tenth", 8, 16, 32, 64) {
  run_card(state, 10, false);
}
ENGINE_BENCH_ARGS(water_live_reach_wet_tenth, "water_live.reach.wet_tenth", 8, 16, 32, 64) {
  run_card(state, 10, true);
}
ENGINE_BENCH_ARGS(water_live_reach_whole_quarter, "water_live.reach.whole_quarter", 8, 16, 32, 64) {
  run_card(state, 25, false);
}
ENGINE_BENCH_ARGS(water_live_reach_wet_quarter, "water_live.reach.wet_quarter", 8, 16, 32, 64) {
  run_card(state, 25, true);
}
ENGINE_BENCH_ARGS(water_live_reach_whole_half, "water_live.reach.whole_half", 8, 16, 32, 64) {
  run_card(state, 50, false);
}
ENGINE_BENCH_ARGS(water_live_reach_wet_half, "water_live.reach.wet_half", 8, 16, 32, 64) {
  run_card(state, 50, true);
}
ENGINE_BENCH_ARGS(water_live_reach_whole_all, "water_live.reach.whole_all", 8, 16, 32, 64) {
  run_card(state, 100, false);
}
ENGINE_BENCH_ARGS(water_live_reach_wet_all, "water_live.reach.wet_all", 8, 16, 32, 64) {
  run_card(state, 100, true);
}
// The reference's tiles, every one awake, at the two ends of the share.
ENGINE_BENCH_ARGS(water_live_reach_tiles_tenth, "water_live.reach.tiles_tenth", 8, 16, 32, 64) {
  run_tiles(state, 10);
}
ENGINE_BENCH_ARGS(water_live_reach_tiles_all, "water_live.reach.tiles_all", 8, 16, 32, 64) {
  run_tiles(state, 100);
}
