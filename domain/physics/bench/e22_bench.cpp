// Experiment E22 (docs/plan/10-roadmap-risks.md §10.5, roadmap S80,
// docs/experiments/e22-sustained-load.md): does a volume under a sustained rigid load creep,
// oscillate or penetrate, and may a resting one sleep? A cushion with no core and nothing held,
// under a plate of 1x and of 5x its own mass, for sixty seconds.
//
// One benchmark, `physics.e22.cushion`, in a file of its own beside E19's so that E19's rows print
// what they printed (its `physics.e19.sustained` is the same question asked of a cube with a core
// through it, for twenty seconds). The fixture is bench/e22_cushion.h, which the unit case in
// tests/e22_cushion_tests.cpp runs too.
//
// The argument is the run: `sub_steps * 1000000 + free * 100000 + load * 1000 + seconds`, so 1060
// is a plate of one cushion's mass for sixty seconds and 5060 one of five, both at the default
// sub-steps (a leading 0) and on the guide; 105060 leaves the plate off its guide, and 1005060 is
// the guided run at one sub-step, where the default is two. A load of 0 (60) is the control: no
// plate, the cushion left alone. A smoke run (`--smoke`, which CTest gives every bench) cuts every
// row to one second after half a second of settling. To take the page's figures:
//
//   engine_physics_bench --filter=physics.e22.cushion --repeats=1 --warmup=0 --quiet
//
// which prints, a row, one `#` line for the fixture, one `{"case":"second"}` line a simulated
// second and one `{"case":"sustained"}` line for the run: a JSON-lines file once the `#` lines
// are dropped. The harness's own time for the row is the whole run with its measuring in it; the
// cost a tick is `us_first` and `us_last` in the summary, which clock `World::step` alone.

#include "e22_cushion.h"

#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/containers/vector.h>
#include <core/jobs/job_system.h>
#include <core/math/math.h>
#include <domain/physics/physics.h>
#include <foundation/bench/bench.h>

#include <algorithm>
#include <cstdio>

using namespace engine;
using namespace engine::physics;

namespace {

constexpr u32 k_smoke_seconds = 1;
// The rows step on the calling thread, with no pool. The cushion is one solve group, which the
// backend solves serially whatever the worker count (soft_body.h, `soft_body_solve_width`), the
// heights are the same bits with workers (the unit case holds that), and the cost here is read as
// a flatness, which a pool's waiting workers on a shared machine would only blur.
constexpr u32 k_workers = 0;

constexpr i64 e22_key(i64 load_ratio, i64 seconds, i64 free_plate = 0, i64 sub_steps = 0) {
  return sub_steps * 1000000 + free_plate * 100000 + load_ratio * 1000 + seconds;
}

struct Run {
  e22::Config config;
  u32 seconds = 0;
};

Run decode(i64 key) {
  Run run;
  const u32 sub_steps = static_cast<u32>(key / 1000000);
  if (sub_steps != 0) run.config.sub_steps = sub_steps;
  run.config.guided = (key / 100000) % 10 == 0;
  run.config.load_ratio = static_cast<u32>((key / 1000) % 100);
  run.config.workers = k_workers;
  run.seconds = static_cast<u32>(key % 1000);
  if (bench::smoke_mode() && run.seconds > k_smoke_seconds) run.seconds = k_smoke_seconds;
  return run;
}

// One simulated second, as the page's per-second table reads it.
struct Second {
  f64 plate_y = 0.0;    // at the second's end
  f64 plate_low = 0.0;  // the plate's lowest and highest in the second
  f64 plate_high = 0.0;
  f32 lowest_m = 0.0f;      // the lowest particle centre in the second
  f32 into_plate_m = 0.0f;  // the farthest a centre under the plate was above its underside
  f64 volume = 0.0;         // at the second's end
  f32 sideways_m = 0.0f;    // the cushion's centroid from where it was built, at the second's end
  f32 yaw = 0.0f;           // its turn about the vertical, at the second's end
  f32 plate_sideways_m = 0.0f;
  u32 under_plate = 0;      // particles under the plate's footprint at the second's end
  f32 observed_end = 0.0f;  // m/s at the second's end, and the largest in it
  f32 observed_max = 0.0f;
  f32 backend_max = 0.0f;
  u32 inverted = 0;
  f64 us = 0.0;  // mean wall clock in `World::step`
  f64 budget_ms = 0.0;
};

struct Result {
  Vector<Second> seconds;
  f64 plate_at_set_down = 0.0;
  f64 plate_settled = 0.0;  // at `settled_s`
  f64 plate_end = 0.0;
  f32 settled_s = 0.0f;
  f64 slope_mm_s = 0.0;          // least squares over the last half of the run
  f64 swing_after_mm = 0.0;      // E19's oscillation: the plate's range from `settled_s` on
  f64 swing_last_half_mm = 0.0;  // the range about the fitted line, over the last half
  f64 swing_last_mm = 0.0;       // the range over the last cost window
  f32 lowest_m = 1.0e30f;
  u32 under_ground_ticks = 0;
  f32 into_plate_m = -1.0e30f;
  u32 inside_plate_ticks = 0;  // ticks with any particle's centre inside the plate's box
  u32 under_plate_min = 0;     // the fewest particles under the plate's footprint at any tick
  f32 sideways_end_m = 0.0f;   // the cushion's centroid from where it was built
  f32 centroid_x_end = 0.0f;
  f32 centroid_z_end = 0.0f;
  f32 yaw_end = 0.0f;
  f64 walk_mm_s = 0.0;    // least squares over the last half: the centroid's sideways distance
  f64 turn_mrad_s = 0.0;  // and the turn about the vertical
  f64 volume_end = 0.0;
  f64 volume_min = 1.0e30;
  u32 inverted_max = 0;
  f32 observed_end = 0.0f;
  f32 backend_end = 0.0f;
  f32 guide_sideways_max_m = 0.0f;
  f32 guide_tilt_max = 0.0f;
  f32 plate_sideways_end_m = 0.0f;  // a free plate's distance from the axis at the end
  f32 window_s = 0.0f;              // the cost windows' length
  f64 us_first = 0.0;               // median wall clock a tick over the first and the last window
  f64 us_last = 0.0;
  f64 us_first_mean = 0.0;
  f64 us_last_mean = 0.0;
  f64 budget_first_ms = 0.0;  // the world's own deformable figure, means over the same windows
  f64 budget_last_ms = 0.0;
  f32 settle_lowest_m = 0.0f;
};

f64 median_us(std::span<const i64> ns) {
  Vector<i64> sorted;
  sorted.append(ns);
  std::sort(sorted.begin(), sorted.end());
  return static_cast<f64>(sorted[sorted.size() / 2]) / 1000.0;
}

f64 mean_us(std::span<const i64> ns) {
  f64 sum = 0.0;
  for (const i64 v : ns)
    sum += static_cast<f64>(v);
  return sum / 1000.0 / static_cast<f64>(ns.size());
}

// A least-squares line through a series from `first` to its end, a sample every `dt`, with time
// measured from the stretch's middle so the sums stay small; and the series' range about the line.
struct Fit {
  f64 slope = 0.0;  // per second
  f64 swing = 0.0;
};

Fit fit_last(std::span<const f64> series, u32 first, f64 dt) {
  Fit fit;
  const u32 end = static_cast<u32>(series.size());
  const u32 count = end - first;
  if (count < 2) return fit;
  const f64 centre = 0.5 * static_cast<f64>(count - 1);
  f64 mean = 0.0;
  for (u32 i = first; i < end; ++i)
    mean += series[i];
  mean /= static_cast<f64>(count);
  f64 sxy = 0.0;
  f64 sxx = 0.0;
  for (u32 i = first; i < end; ++i) {
    const f64 x = (static_cast<f64>(i - first) - centre) * dt;
    sxy += x * (series[i] - mean);
    sxx += x * x;
  }
  fit.slope = sxx > 0.0 ? sxy / sxx : 0.0;
  f64 low = 1.0e30;
  f64 high = -1.0e30;
  for (u32 i = first; i < end; ++i) {
    const f64 x = (static_cast<f64>(i - first) - centre) * dt;
    const f64 residual = series[i] - mean - fit.slope * x;
    if (residual < low) low = residual;
    if (residual > high) high = residual;
  }
  fit.swing = high - low;
  return fit;
}

Result run_cushion(e22::Cushion& cushion, const Run& run, jobs::JobSystem* job_system) {
  Result result;
  cushion.build(run.config, job_system);
  const u32 hz = static_cast<u32>(1.0f / cushion.dt + 0.5f);
  result.settle_lowest_m = cushion.settle(bench::smoke_mode() ? hz / 2 : 2 * hz);
  cushion.set_down();
  result.plate_at_set_down = cushion.plate_y_at_set_down;

  const u32 ticks = run.seconds * hz;
  // "Settled" is two seconds after the plate is let go, as E19's sustained row waits two after its
  // drop; a run too short for that (the smoke run) takes its midpoint.
  u32 settled_tick = 2 * hz;
  if (settled_tick * 2 > ticks) settled_tick = ticks / 2;
  result.settled_s = static_cast<f32>(settled_tick) * cushion.dt;
  u32 window = 10 * hz;
  if (window * 3 > ticks) window = ticks / 3;
  result.window_s = static_cast<f32>(window) * cushion.dt;

  Vector<f64> plate(ticks);
  Vector<f64> sideways(ticks);
  Vector<f64> yaw(ticks);
  result.under_plate_min = e22::k_particles;
  Vector<i64> step_ns(ticks);
  Vector<f32> budget_ms(ticks);
  Second second;
  f64 after_low = 1.0e30;
  f64 after_high = -1.0e30;
  for (u32 i = 0; i < ticks; ++i) {
    cushion.step();
    const e22::Tick& tick = cushion.last;
    plate[i] = tick.plate_y;
    sideways[i] = static_cast<f64>(tick.sideways_m);
    yaw[i] = static_cast<f64>(tick.yaw);
    step_ns[i] = tick.step_ns;
    budget_ms[i] = tick.budget_ms;

    if (tick.lowest_m < result.lowest_m) result.lowest_m = tick.lowest_m;
    if (tick.lowest_m < 0.0f) ++result.under_ground_ticks;
    if (tick.under_plate != 0 && tick.into_plate_m > result.into_plate_m)
      result.into_plate_m = tick.into_plate_m;
    if (tick.inside_plate != 0) ++result.inside_plate_ticks;
    if (tick.under_plate < result.under_plate_min) result.under_plate_min = tick.under_plate;
    if (tick.volume < result.volume_min) result.volume_min = tick.volume;
    if (tick.inverted > result.inverted_max) result.inverted_max = tick.inverted;
    if (tick.guide_sideways_m > result.guide_sideways_max_m)
      result.guide_sideways_max_m = tick.guide_sideways_m;
    if (tick.guide_tilt > result.guide_tilt_max) result.guide_tilt_max = tick.guide_tilt;
    if (i + 1 == settled_tick) result.plate_settled = tick.plate_y;
    if (i + 1 >= settled_tick) {
      if (tick.plate_y < after_low) after_low = tick.plate_y;
      if (tick.plate_y > after_high) after_high = tick.plate_y;
    }

    const u32 in_second = i % hz;
    if (in_second == 0) {
      second = Second{};
      second.plate_low = tick.plate_y;
      second.plate_high = tick.plate_y;
      second.lowest_m = tick.lowest_m;
      second.into_plate_m = -1.0e30f;
    }
    if (tick.plate_y < second.plate_low) second.plate_low = tick.plate_y;
    if (tick.plate_y > second.plate_high) second.plate_high = tick.plate_y;
    if (tick.lowest_m < second.lowest_m) second.lowest_m = tick.lowest_m;
    if (tick.under_plate != 0 && tick.into_plate_m > second.into_plate_m)
      second.into_plate_m = tick.into_plate_m;
    if (tick.observed_speed > second.observed_max) second.observed_max = tick.observed_speed;
    if (tick.backend_speed > second.backend_max) second.backend_max = tick.backend_speed;
    if (tick.inverted > second.inverted) second.inverted = tick.inverted;
    second.us += static_cast<f64>(tick.step_ns) / 1000.0 / static_cast<f64>(hz);
    second.budget_ms += static_cast<f64>(tick.budget_ms) / static_cast<f64>(hz);
    if (in_second + 1 == hz) {
      second.plate_y = tick.plate_y;
      second.volume = tick.volume;
      second.observed_end = tick.observed_speed;
      second.sideways_m = tick.sideways_m;
      second.yaw = tick.yaw;
      second.plate_sideways_m = tick.plate_sideways_m;
      second.under_plate = tick.under_plate;
      result.seconds.push_back(second);
    }
  }

  // A run with nothing ever under a plate (the control) prints 0 there, and `under_plate` says why.
  if (result.into_plate_m < -1.0e29f) result.into_plate_m = 0.0f;
  for (Second& row : result.seconds)
    if (row.into_plate_m < -1.0e29f) row.into_plate_m = 0.0f;
  const e22::Tick& end = cushion.last;
  result.plate_end = end.plate_y;
  result.volume_end = end.volume;
  result.observed_end = end.observed_speed;
  result.backend_end = end.backend_speed;
  result.swing_after_mm = 1000.0 * (after_high - after_low);
  result.plate_sideways_end_m = end.plate_sideways_m;
  result.sideways_end_m = end.sideways_m;
  result.centroid_x_end = end.centroid_x;
  result.centroid_z_end = end.centroid_z;
  result.yaw_end = end.yaw;

  // Creep: the least-squares slope of the plate's height over the last half of the run, and the
  // swing about that line. The same fit gives the centroid's walk and the turn.
  const u32 half = ticks / 2;
  const f64 dt = static_cast<f64>(cushion.dt);
  const Fit height = fit_last(std::span<const f64>(plate), half, dt);
  result.slope_mm_s = 1000.0 * height.slope;
  result.swing_last_half_mm = 1000.0 * height.swing;
  result.walk_mm_s = 1000.0 * fit_last(std::span<const f64>(sideways), half, dt).slope;
  result.turn_mrad_s = 1000.0 * fit_last(std::span<const f64>(yaw), half, dt).slope;
  f64 low = 1.0e30;
  f64 high = -1.0e30;
  for (u32 i = ticks - window; i < ticks; ++i) {
    if (plate[i] < low) low = plate[i];
    if (plate[i] > high) high = plate[i];
  }
  result.swing_last_mm = 1000.0 * (high - low);

  const std::span<const i64> all(step_ns);
  result.us_first = median_us(all.first(window));
  result.us_last = median_us(all.last(window));
  result.us_first_mean = mean_us(all.first(window));
  result.us_last_mean = mean_us(all.last(window));
  for (u32 i = 0; i < window; ++i) {
    result.budget_first_ms += static_cast<f64>(budget_ms[i]) / static_cast<f64>(window);
    result.budget_last_ms +=
        static_cast<f64>(budget_ms[ticks - window + i]) / static_cast<f64>(window);
  }
  return result;
}

// A benchmark body runs again for calibration and warm-up, and the fixture is deterministic, so
// each row prints once.
bool report_once(i64 key) {
  static i64 seen[16];
  static u32 count = 0;
  for (u32 i = 0; i < count; ++i)
    if (seen[i] == key) return false;
  ENGINE_VERIFY(count < 16, "e22: more rows than the report table holds");
  seen[count++] = key;
  return true;
}

void print_run(i64 key, const Run& run, const e22::Cushion& cushion, const Result& r) {
  const char* build = ENGINE_DEBUG ? "debug" : "release";
  const f64 load_kg = static_cast<f64>(cushion.plate_mass());
  std::printf(
      "# e22 cushion: build=%s key=%lld particles=%u edges=%u tets=%u faces=%u cell=%.3fm "
      "size=%.2fx%.2fx%.2fm mass=%.1fkg load=%ux (%.1fkg) plate=%s workers=%u iterations=%u "
      "sub_steps=%u edge_compliance=%.3e volume_compliance=%.3e max_strain=%.2f "
      "particle_radius=%.4fm rest_volume=%.6fm3 surface_volume=%.6fm3 settled_top=%.5fm "
      "settle_lowest=%.5fm\n",
      build, static_cast<long long>(key), e22::k_particles, cushion.edge_count,
      static_cast<u32>(cushion.tets.size()), cushion.face_count, static_cast<f64>(e22::k_cell),
      static_cast<f64>(e22::k_width), static_cast<f64>(e22::k_thickness),
      static_cast<f64>(e22::k_width), static_cast<f64>(e22::k_mass), run.config.load_ratio, load_kg,
      run.config.guided ? "guided" : "free", run.config.workers, run.config.iterations,
      run.config.sub_steps, static_cast<f64>(e22::k_edge_compliance),
      static_cast<f64>(cushion.volume_compliance), static_cast<f64>(e22::k_max_strain),
      static_cast<f64>(e22::k_particle_radius), cushion.rest_volume, cushion.rest_surface_volume,
      static_cast<f64>(cushion.settled_top), static_cast<f64>(r.settle_lowest_m));

  for (u32 s = 0; s < r.seconds.size(); ++s) {
    const Second& row = r.seconds[s];
    std::printf(
        "{\"experiment\":\"e22\",\"case\":\"second\",\"key\":%lld,\"build\":\"%s\","
        "\"load_ratio\":%u,\"second\":%u,\"plate_m\":%.6f,\"plate_swing_mm\":%.4f,"
        "\"lowest_mm\":%.3f,\"into_plate_mm\":%.3f,\"under_plate\":%u,\"volume\":%.5f,"
        "\"sideways_mm\":%.3f,\"yaw_mrad\":%.3f,\"plate_sideways_mm\":%.3f,\"speed_mm_s\":%.4f,"
        "\"speed_max_mm_s\":%.4f,\"backend_speed_max_mm_s\":%.3f,\"inverted\":%u,"
        "\"us_per_tick\":%.1f,\"budget_ms\":%.4f}\n",
        static_cast<long long>(key), build, run.config.load_ratio, s + 1, row.plate_y,
        1000.0 * (row.plate_high - row.plate_low), 1000.0 * static_cast<f64>(row.lowest_m),
        1000.0 * static_cast<f64>(row.into_plate_m), row.under_plate, row.volume,
        1000.0 * static_cast<f64>(row.sideways_m), 1000.0 * static_cast<f64>(row.yaw),
        1000.0 * static_cast<f64>(row.plate_sideways_m),
        1000.0 * static_cast<f64>(row.observed_end), 1000.0 * static_cast<f64>(row.observed_max),
        1000.0 * static_cast<f64>(row.backend_max), row.inverted, row.us, row.budget_ms);
  }

  std::printf(
      "{\"experiment\":\"e22\",\"case\":\"sustained\",\"key\":%lld,\"build\":\"%s\","
      "\"load_ratio\":%u,\"load_kg\":%.1f,\"plate\":\"%s\",\"seconds\":%u,\"workers\":%u,"
      "\"iterations\":%u,\"sub_steps\":%u,\"plate_at_set_down_m\":%.6f,\"settled_s\":%.2f,"
      "\"plate_settled_m\":%.6f,\"plate_end_m\":%.6f,\"plate_end_bits\":\"%016llx\","
      "\"sunk_mm\":%.4f,\"creep_mm\":%.4f,\"creep_slope_mm_s\":%.6f,\"swing_after_settled_mm\":%."
      "4f,"
      "\"swing_last_half_mm\":%.4f,\"swing_last_window_mm\":%.4f,\"lowest_mm\":%.3f,"
      "\"under_ground_ticks\":%u,\"into_plate_mm\":%.3f,\"inside_plate_ticks\":%u,"
      "\"under_plate_min\":%u,\"sideways_end_mm\":%.3f,\"centroid_x_end_mm\":%.3f,"
      "\"centroid_z_end_mm\":%.3f,\"yaw_end_mrad\":%.3f,\"walk_mm_s\":%.5f,\"turn_mrad_s\":%.5f,"
      "\"volume_end\":%.5f,\"volume_min\":%.5f,\"inverted_max\":%u,\"speed_end_mm_s\":%.4f,"
      "\"backend_speed_end_mm_s\":%.3f,\"guide_sideways_max_mm\":%.4f,\"guide_tilt_max\":%.3e,"
      "\"plate_sideways_end_mm\":%.3f,\"window_s\":%.1f,\"us_first\":%.1f,\"us_last\":%.1f,"
      "\"us_last_over_first\":%.3f,\"us_first_mean\":%.1f,\"us_last_mean\":%.1f,"
      "\"budget_first_ms\":%.4f,\"budget_last_ms\":%.4f",
      static_cast<long long>(key), build, run.config.load_ratio, load_kg,
      run.config.guided ? "guided" : "free", run.seconds, run.config.workers, run.config.iterations,
      run.config.sub_steps, r.plate_at_set_down, static_cast<f64>(r.settled_s), r.plate_settled,
      r.plate_end, static_cast<unsigned long long>(e22::bits_of(r.plate_end)),
      1000.0 * (r.plate_at_set_down - r.plate_end), 1000.0 * (r.plate_settled - r.plate_end),
      r.slope_mm_s, r.swing_after_mm, r.swing_last_half_mm, r.swing_last_mm,
      1000.0 * static_cast<f64>(r.lowest_m), r.under_ground_ticks,
      1000.0 * static_cast<f64>(r.into_plate_m), r.inside_plate_ticks, r.under_plate_min,
      1000.0 * static_cast<f64>(r.sideways_end_m), 1000.0 * static_cast<f64>(r.centroid_x_end),
      1000.0 * static_cast<f64>(r.centroid_z_end), 1000.0 * static_cast<f64>(r.yaw_end),
      r.walk_mm_s, r.turn_mrad_s, r.volume_end, r.volume_min, r.inverted_max,
      1000.0 * static_cast<f64>(r.observed_end), 1000.0 * static_cast<f64>(r.backend_end),
      1000.0 * static_cast<f64>(r.guide_sideways_max_m), static_cast<f64>(r.guide_tilt_max),
      1000.0 * static_cast<f64>(r.plate_sideways_end_m), static_cast<f64>(r.window_s), r.us_first,
      r.us_last, r.us_first > 0.0 ? r.us_last / r.us_first : 0.0, r.us_first_mean, r.us_last_mean,
      r.budget_first_ms, r.budget_last_ms);
  // The sleep question, a reading at a time: the second each would first have let the cushion and
  // its plate sleep (-1: never in this run), and how far anything went after it.
  for (u32 c = 0; c < e22::CriterionCount; ++c) {
    const e22::SleepWatch& watch = cushion.sleep[c];
    const char* name = e22::criterion_name(c);
    std::printf(
        ",\"sleep_%s_s\":%.3f,\"moved_after_%s_mm\":%.4f,\"plate_moved_after_%s_mm\":%.4f,"
        "\"moved_after_%s\":%s",
        name,
        watch.allowed ? static_cast<f64>(watch.allowed_tick) * static_cast<f64>(cushion.dt) : -1.0,
        name, 1000.0 * static_cast<f64>(watch.moved_m), name,
        1000.0 * static_cast<f64>(watch.plate_moved_m), name,
        watch.moved_m > e22::k_moved_m || watch.plate_moved_m > e22::k_moved_m ? "true" : "false");
  }
  std::printf("}\n");
}

}  // namespace

ENGINE_BENCH_ARGS(physics_e22_cushion, "physics.e22.cushion", e22_key(1, 60), e22_key(5, 60),
                  e22_key(0, 60), e22_key(5, 60, 1), e22_key(5, 60, 0, 1), e22_key(1, 600)) {
  const Run run = decode(state.arg());
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = run.config.workers;
  jobs::JobSystem job_system(job_config);

  while (state.keep_running()) {
    e22::Cushion cushion;
    const Result result = run_cushion(cushion, run, &job_system);
    bench::keep(result.plate_end);
    if (report_once(state.arg())) print_run(state.arg(), run, cushion, result);
  }
  state.set_items(run.seconds * 60);
}
