#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/terrain_time.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <renderer_log.h>

namespace engine::renderer {

namespace {

// The startup trace's stages of the workers' latest tasks, which a wait for them names (timing
// only: profiling.md, "The startup trace").
std::atomic<u32> g_terrain_task_stage{profiling::k_trace_none};
std::atomic<u32> g_terrain_ring_stage{profiling::k_trace_none};

// Read when a time-lapse starts (docs/subsystems/renderer.md, "The dunes in time-lapse").
tunables::Float move_fraction{
    "renderer.terrain.move_fraction", 0.25, 0.01, 4.0,
    "How far, as a share of a terrain level's spacing, the dune field's fastest band may travel "
    "between two evaluated fields, and how far any vertex may move in one frame"};
tunables::Float min_step_s{"renderer.terrain.min_step_s", 1.0, 1.0, 1.0e7,
                           "Game seconds between two evaluated fields of the dune field, at least"};
tunables::Float max_step_s{"renderer.terrain.max_step_s", 2'592'000.0, 60.0, 3.2e7,
                           "Game seconds between two evaluated fields of the dune field, at most"};
tunables::Float lead{"renderer.terrain.lead", 1.5, 0.0, 100.0,
                     "How far ahead of what an evaluation of the dune field costs the next field "
                     "is timed, as a multiple of the last evaluation's wall time at the rate"};

// Blocks a job takes: a 4,097 grid's 4,225 blocks are a thousand jobs, a 257 grid's 25 still spread
// over a pool. The erg's blocks cost 2 to 12 ms on one core (median 3; a mega-draa's reach is the
// dear end), so sixteen a job left the last wave of a 32-thread pool 11% idle and four leave it 2%
// (docs/experiments/time-lapse-smoothness-2026-09-27.md, "Evaluation").
constexpr u32 k_blocks_per_job = 4;

// ...and one a job where a window has fewer blocks than four for each worker: a moved window's
// new strip is a handful of blocks a side, which four to a job left to two or three of the pool's
// workers. A far square's move carried its pair over a strip of 28,864 samples (8 blocks, 2 jobs)
// in 13 ms, and a ring's window move 197,472 samples in 23 (2026-10-03, far-ground's "A far
// square's move"). The heights are a function of the lattice point, so the split changes no byte.
u32 blocks_per_job(const jobs::JobSystem& jobs, u32 blocks) noexcept {
  const u32 workers = std::max<u32>(1u, jobs.worker_count(jobs::Pool::Performance));
  return blocks >= k_blocks_per_job * workers ? k_blocks_per_job : 1u;
}

}  // namespace

TimeLapseConfig time_lapse_config_from_tunables(f64 rate) {
  TimeLapseConfig c;
  c.rate = rate;
  c.fraction = move_fraction.get();
  c.min_step_s = min_step_s.get();
  c.max_step_s = std::max(max_step_s.get(), c.min_step_s);
  c.lead = lead.get();
  return c;
}

namespace {

// The cadence rule over any travel (`terrain_next_time`, both overloads).
template <class Travel>
f64 next_time(bool moves, const Travel& travel, f64 from_s, f64 spacing_m, f64 fraction,
              f64 min_step, f64 max_step) noexcept {
  const f64 lo_step = std::max(min_step, 1.0);
  const f64 hi_step = std::max(max_step, lo_step);
  const f64 target = fraction * spacing_m;
  if (!moves || !(target > 0.0)) return from_s + hi_step;
  if (travel(from_s, from_s + lo_step) >= target) return from_s + lo_step;
  if (travel(from_s, from_s + hi_step) <= target) return from_s + hi_step;
  // The travel only grows with the step (it is a path length), so the largest step within the
  // bound is found by bisection; forty-eight halvings of at most a year are well under a
  // millisecond, and the answer is rounded down to one, which keeps it under the bound.
  f64 lo = lo_step;
  f64 hi = hi_step;
  for (u32 i = 0; i < 48 && hi - lo > 1.0e-3; ++i) {
    const f64 mid = 0.5 * (lo + hi);
    if (travel(from_s, from_s + mid) <= target) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return from_s + std::max(lo_step, std::floor(lo * 1000.0) / 1000.0);
}

}  // namespace

f64 terrain_next_time(const TerrainSampler& sampler, f64 from_s, f64 spacing_m, f64 fraction,
                      f64 min_step, f64 max_step) noexcept {
  return next_time(
      sampler.moves(), [&](f64 a, f64 b) { return terrain_band_travel_m(sampler, a, b); }, from_s,
      spacing_m, fraction, min_step, max_step);
}

f64 terrain_next_time(const scene_gen::TileSource& source, f64 from_s, f64 spacing_m, f64 fraction,
                      f64 min_step, f64 max_step, i64 filter_mm) noexcept {
  return next_time(
      source.moves(), [&](f64 a, f64 b) { return source.travel_m(a, b, filter_mm); }, from_s,
      spacing_m, fraction, min_step, max_step);
}

f64 TerrainBlend::blend() const noexcept {
  if (!has_b || !(time_b > time_a)) return 0.0;
  return std::clamp((surface_s - time_a) / (time_b - time_a), 0.0, 1.0);
}

TerrainBlendStep terrain_blend_step(const TerrainBlend& state, f64 target_s,
                                    f64 budget_m) noexcept {
  TerrainBlendStep step;
  step.surface_s = state.surface_s;
  if (!state.has_b || !(state.time_b > state.time_a)) {
    // One field, or two at one time: nothing to blend towards. A pair of equal times is at its b.
    step.at_b = state.has_b;
    return step;
  }
  const f64 span = state.time_b - state.time_a;
  // Never backwards, never past b.
  f64 goal = std::clamp(target_s, state.surface_s, state.time_b);
  // Never more than the budget anywhere: a vertex moves by |b - a| times the change of the blend.
  if (state.delta_m > 0.0) {
    const f64 room = std::max(budget_m, 0.0) / state.delta_m * span;
    goal = std::min(goal, state.surface_s + room);
  }
  step.surface_s = goal;
  step.moved_m = state.delta_m * (goal - state.surface_s) / span;
  step.at_b = goal >= state.time_b;
  return step;
}

TerrainFrameResult terrain_blend_frame(TerrainBlend& blend, f64 target_s, f64 budget_m,
                                       TerrainNextField& next) noexcept {
  TerrainFrameResult result;
  f64 budget = budget_m;
  // Two passes at most: the old pair to its end, the new one from its start.
  for (u32 guard = 0; guard < 4; ++guard) {
    const bool at_end = !blend.has_b || blend.surface_s >= blend.time_b;
    if (at_end && next.ready && blend.surface_s < target_s) {
      // b is the new pair's a, the same heights to the bit, and the surface stands on it.
      if (blend.has_b) blend.time_a = blend.time_b;
      blend.time_b = next.time_s;
      blend.delta_m = next.delta_m;
      blend.has_b = true;
      blend.surface_s = blend.time_a;
      next.ready = false;
      ++result.installed;
      continue;
    }
    if (at_end) {
      result.held = blend.surface_s < target_s;
      break;
    }
    const TerrainBlendStep step = terrain_blend_step(blend, target_s, budget);
    result.moved_m += step.moved_m;
    budget -= step.moved_m;
    blend.surface_s = step.surface_s;
    if (!step.at_b) {
      result.capped = step.surface_s < std::min(target_s, blend.time_b);
      break;
    }
  }
  return result;
}

f64 terrain_field_delta(std::span<const f32> a, const gfx::TerrainField& wa, std::span<const f32> b,
                        const gfx::TerrainField& wb) noexcept {
  const i32 i0 = std::max(wa.i0, wb.i0);
  const i32 j0 = std::max(wa.j0, wb.j0);
  const i32 i1 = std::min(wa.i0 + static_cast<i32>(wa.nx), wb.i0 + static_cast<i32>(wb.nx));
  const i32 j1 = std::min(wa.j0 + static_cast<i32>(wa.nz), wb.j0 + static_cast<i32>(wb.nz));
  f64 most = 0.0;
  for (i32 j = j0; j < j1; ++j) {
    const usize ra = static_cast<usize>(j - wa.j0) * wa.nx;
    const usize rb = static_cast<usize>(j - wb.j0) * wb.nx;
    for (i32 i = i0; i < i1; ++i) {
      const f64 d = std::abs(static_cast<f64>(a[ra + static_cast<usize>(i - wa.i0)]) -
                             static_cast<f64>(b[rb + static_cast<usize>(i - wb.i0)]));
      most = d > most ? d : most;
    }
  }
  return most;
}

TerrainSurfaceResult terrain_surface_frame(std::span<TerrainBlend> blends, f64 target_s,
                                           std::span<const f64> budgets_m,
                                           std::span<TerrainNextField> next, std::span<f64> moved_m,
                                           std::span<u32> installed) noexcept {
  TerrainSurfaceResult result;
  // Every level a set can have (terrain_time.h); one past that is a caller's error, and its
  // outputs are written as nothing taken and nothing moved rather than left as they were.
  ENGINE_ASSERT(blends.size() <= k_max_surface_levels, "more levels than the surface can share");
  for (usize k = 0; k < moved_m.size(); ++k)
    moved_m[k] = 0.0;
  for (usize k = 0; k < installed.size(); ++k)
    installed[k] = 0;
  const u32 n = std::min<u32>(static_cast<u32>(blends.size()), k_max_surface_levels);
  if (n == 0) return result;
  f64 budget[k_max_surface_levels];
  for (u32 k = 0; k < n; ++k)
    budget[k] = std::max(budgets_m[k], 0.0);
  f64 s = blends[0].surface_s;
  // A pass per b the surface reaches: each pass either reaches the game's time, stops on a level's
  // bound or on a late field, or stops on a level's b, which the next pass replaces.
  for (u32 guard = 0; guard < 4 * k_max_surface_levels; ++guard) {
    if (s < target_s) {
      for (u32 k = 0; k < n; ++k) {
        TerrainBlend& b = blends[k];
        const bool at_end = !b.has_b || s >= b.time_b;
        if (!at_end || !next[k].ready) continue;
        // b is the new pair's a, the same heights to the bit, and the surface stands on it.
        if (b.has_b) b.time_a = b.time_b;
        b.time_b = next[k].time_s;
        b.delta_m = next[k].delta_m;
        b.has_b = true;
        next[k].ready = false;
        ++installed[k];
      }
    }
    // As far as every level allows: no level's b passed (a level with one field stands at it),
    // and no level's vertices moved by more than what is left of its budget.
    f64 limit = target_s;
    u32 by = ~0u;
    bool bound = false;
    for (u32 k = 0; k < n; ++k) {
      const TerrainBlend& b = blends[k];
      const f64 reach = b.has_b ? b.time_b : s;
      if (reach < limit) {
        limit = reach;
        by = k;
        bound = false;
      }
      if (b.has_b && b.delta_m > 0.0 && b.time_b > b.time_a) {
        const f64 room = s + budget[k] / b.delta_m * (b.time_b - b.time_a);
        if (room < limit) {
          limit = room;
          by = k;
          bound = true;
        }
      }
    }
    if (!(limit > s)) {
      if (s < target_s && by != ~0u) {
        result.held = !bound;
        result.capped = bound;
        result.limiting = by;
      }
      break;
    }
    for (u32 k = 0; k < n; ++k) {
      const TerrainBlend& b = blends[k];
      if (!b.has_b || !(b.time_b > b.time_a)) continue;
      const f64 m = b.delta_m * (limit - s) / (b.time_b - b.time_a);
      moved_m[k] += m;
      budget[k] = std::max(budget[k] - m, 0.0);
    }
    s = limit;
    for (u32 k = 0; k < n; ++k)
      blends[k].surface_s = s;
    if (s >= target_s) break;
    if (bound) {
      result.capped = true;
      result.limiting = by;
      break;
    }
  }
  for (u32 k = 0; k < n; ++k)
    blends[k].surface_s = s;
  result.surface_s = s;
  return result;
}

f64 terrain_keep_up_time(f64 from_s, f64 at_s, const TerrainKeepUp& keep, bool* late) noexcept {
  if (late != nullptr) *late = false;
  if (!(keep.rate > 0.0)) return at_s;
  f64 want = from_s;
  // Ready before the surface reaches it: a field takes its turnaround to come.
  if (keep.lead > 0.0 && keep.turnaround_s > 0.0)
    want = std::max(want, from_s + keep.rate * keep.turnaround_s * keep.lead);
  // Crossed at the rate within the per-frame bound: a vertex moves |b - a| times the blend's
  // change, so a pair `delta` apart needs `delta / budget` frames of game time.
  if (keep.delta_m > 0.0 && keep.budget_m > 0.0 && keep.frame_s > 0.0)
    want = std::max(want, from_s + 1.25 * keep.delta_m / keep.budget_m * keep.rate * keep.frame_s);
  if (!(want > at_s)) return at_s;
  if (late != nullptr) *late = true;
  return std::max(at_s, std::min(want, from_s + keep.longest_step_s));
}

void TerrainClock::reset(const TerrainClockConfig& config) noexcept {
  config_ = config;
  for (Level& level : levels_)
    level = Level{};
  latency_s_ = 0.0;
  braked_ = false;
  // A clock starts still: the first field is not there yet, and the sand sets off from rest.
  speed_ = 0.0;
  ramp_rate_ = 0.0;
  ramp_left_s_ = 0.0;
}

void TerrainClock::set_rate(f64 rate) noexcept {
  const f64 next = rate > 0.0 ? rate : 0.0;
  if (next == config_.rate) return;
  // The speed carries over, and changes at the acceleration of the speed it had — the rate the
  // sand was going at, which is the old rate once the clock has settled and whatever it had reached
  // when the keys come faster than that (terrain_time.h, "A change of rate") — for one latency's
  // worth of real time, how long the first field timed at the new rate takes to come, and after
  // that while it is still above the new rate's reach. From rest there is nothing to carry over,
  // and the new rate's own acceleration starts it, as at the start.
  ramp_rate_ = speed_;
  f64 worst = 0.0;
  for (u32 k = 0; k < k_max_surface_levels; ++k)
    worst = std::max(worst, turnaround_s(k));
  ramp_left_s_ = config_.margin * worst;
  config_.rate = next;
  update_latency();
}

void TerrainClock::arrived(u32 level, f64 turnaround_s) noexcept {
  if (level >= k_max_surface_levels) return;
  Level& l = levels_[level];
  l.turnaround_s[l.next] = std::max(turnaround_s, 0.0);
  l.next = (l.next + 1) % k_clock_samples;
  l.count = std::min(l.count + 1, k_clock_samples);
  update_latency();
}

f64 TerrainClock::turnaround_s(u32 level) const noexcept {
  if (level >= k_max_surface_levels) return 0.0;
  const Level& l = levels_[level];
  f64 worst = 0.0;
  for (u32 i = 0; i < l.count; ++i)
    worst = std::max(worst, l.turnaround_s[i]);
  return worst;
}

void TerrainClock::update_latency() noexcept {
  f64 worst = 0.0;
  for (u32 k = 0; k < k_max_surface_levels; ++k)
    worst = std::max(worst, turnaround_s(k));
  latency_s_ = config_.margin * worst * config_.rate;
}

f64 TerrainClock::advance(f64 real_dt_s, f64 game_s, f64 surface_s, f64 horizon_s) noexcept {
  const f64 rate = config_.rate;
  if (!(real_dt_s > 0.0)) return surface_s;
  if (!(rate > 0.0) && !(speed_ > 0.0)) {  // still, and at rest
    braked_ = false;
    return surface_s;
  }
  // After a change of rate, the speed it had then for a while (`set_rate`); otherwise the rate's.
  const f64 accel = (ramp_rate_ > 0.0 ? ramp_rate_ : rate) / std::max(config_.response_s, 1.0e-3);
  const f64 ceiling = config_.catch_up * rate;
  // Towards game time minus L: at the rate when there, faster (up to catch_up) when behind, slower
  // (down to still) when ahead, and never changing speed by more than `accel` allows.
  const f64 gap = game_s - latency_s_ - surface_s;
  const f64 want = std::clamp(rate + gap / std::max(config_.settle_s, 1.0e-3), 0.0, ceiling);
  const f64 slowest = speed_ - accel * real_dt_s;
  f64 speed = std::clamp(want, slowest, speed_ + accel * real_dt_s);
  // Braking for the newest field every level has: the fastest speed from which the surface can
  // still stop at it decelerating at `accel`, so a late field is approached like a stop sign.
  const f64 room = std::max(horizon_s - surface_s, 0.0);
  const f64 brake = std::min(std::sqrt(2.0 * accel * room), room / real_dt_s);
  braked_ = brake < speed;
  // Never above catch_up times the rate — except while coming down from a faster rate, which
  // decelerates rather than dropping to the new rate at once. At a constant rate the speed the last
  // frame settled on is within the ceiling, so `slowest` is too and this is the ceiling.
  speed = std::clamp(std::min(speed, brake), 0.0, std::max(ceiling, slowest));
  return std::min(surface_s + speed * real_dt_s, std::max(horizon_s, surface_s));
}

void TerrainClock::settle(f64 real_dt_s, f64 from_s, f64 to_s) noexcept {
  if (!(real_dt_s > 0.0)) return;
  speed_ = std::max(to_s - from_s, 0.0) / real_dt_s;
  // A change of rate is over once its latency has passed and the speed is within the rate's reach.
  ramp_left_s_ = std::max(ramp_left_s_ - real_dt_s, 0.0);
  if (ramp_left_s_ == 0.0 && speed_ <= config_.catch_up * config_.rate) ramp_rate_ = 0.0;
}

// ---- the motion ------------------------------------------------------------------------------

TerrainMotion::~TerrainMotion() { finish(); }

namespace {

// Read when a time-lapse starts (docs/subsystems/renderer.md, "The rings in the scene"). A copy
// runs at about 9.4 GB/s on the RTX 5090, so 16 MiB is under 2 ms of a frame, and the erg's
// re-centres (91 MB of chunks each on its path) go over in about six frames.
tunables::Float ring_upload_mib{
    "renderer.terrain.ring_upload_mib", 16.0, 0.0, 4096.0,
    "Megabytes of a terrain ring's rebuilt chunks copied onto the device a frame, at most (one "
    "chunk a frame whatever it weighs)"};
// **The world tiles' budget a frame on the frame's thread** (renderer.md, "What a frame waits
// for"): what a window's frame stages of a rebuild's tiles — the host copy into staging is the
// frame thread's whole share of a tile, about 0.55 ms a MiB on the owner's desktop. At 100 m/s the
// endless desert's tiles come to 1.2 MiB a frame at the mean and 6 MiB after a window's move, so 4
// MiB keeps every frame's share under about 2.5 ms and a rebuild's tiles reach the device within a
// frame or two of the rebuild; the old ring budget of 16 let one frame stage 6 MiB, 3.1 ms.
tunables::Float tile_upload_mib{
    "renderer.terrain.tile_upload_mib", 4.0, 0.0, 4096.0,
    "Megabytes of the world tiles' rebuilt chunks a window's frame stages for upload, at most (one "
    "tile a frame whatever it weighs)"};
// **The threads a window's tile work may take** (renderer.md, "What a frame waits for"): read by
// a host when it makes the terrain's job pool. A rebuild at 100 m/s and a level's window move
// each fill every worker they are given for tens of milliseconds, and with a worker on every
// logical CPU the frame's own thread lost its time slices to them: 50–65 ms frames every 2.2 s in
// the first windowed flight (2026-10-03). 0 is half the machine's logical CPUs.
tunables::Int terrain_workers{
    "renderer.terrain.workers", 0, 0, 1024,
    "Worker threads of the pool a window's terrain fields and world tiles are built on (0: half "
    "the logical CPUs)"};

}  // namespace

u32 terrain_window_workers() noexcept {
  const i64 asked = terrain_workers.get();
  if (asked > 0) return static_cast<u32>(asked);
  const u32 logical = std::thread::hardware_concurrency();
  return std::max<u32>(2u, logical / 2u);
}

namespace {

// The heights of a window, a job per `blocks_per_job` blocks, or on the calling thread.
void evaluate_window(const TerrainSampler& sampler, jobs::JobSystem* jobs, f64 time_s,
                     const TerrainLattice& lattice, const gfx::TerrainField& window,
                     Vector<f32>& out) {
  out.resize(static_cast<usize>(window.nx) * window.nz);
  const u32 blocks = terrain_window_blocks(window.nx, window.nz);
  const std::span<f32> heights(out.data(), out.size());
  if (jobs == nullptr) {
    evaluate_terrain_window(sampler, time_s, lattice, window.i0, window.j0, window.nx, window.nz, 0,
                            blocks, heights);
    return;
  }
  const u32 per = blocks_per_job(*jobs, blocks);
  jobs->parallel_for(jobs::Pool::Performance, (blocks + per - 1) / per, 1, [&](u32 begin, u32 end) {
    evaluate_terrain_window(sampler, time_s, lattice, window.i0, window.j0, window.nx, window.nz,
                            begin * per, std::min(blocks, end * per), heights);
  });
}

// The same from a tile source, on the world's lattice at the level's spacing: a tile level's
// fields (renderer.md, "The ground from the world's tiles"). Refusal is carried back to the
// caller: a missing tile or filter must never become a zero-height field (ADR-0057).
bool evaluate_window(const scene_gen::TileSource& source, jobs::JobSystem* jobs, f64 time_s,
                     const TerrainLattice& lattice, const gfx::TerrainField& window,
                     Vector<f32>& out) {
  out.assign(static_cast<usize>(window.nx) * window.nz, 0.0f);
  const u32 blocks = terrain_window_blocks(window.nx, window.nz);
  const std::span<f32> heights(out.data(), out.size());
  const i64 spacing_mm = lattice.spacing_mm;
  const i64 filter_mm = lattice.filter_mm;
  if (jobs == nullptr) {
    return source.filtered(time_s, spacing_mm, filter_mm, window.i0, window.j0, window.nx,
                           window.nz, 0, blocks, heights);
  }
  const u32 per = blocks_per_job(*jobs, blocks);
  std::atomic<bool> ok{true};
  jobs->parallel_for(jobs::Pool::Performance, (blocks + per - 1) / per, 1, [&](u32 begin, u32 end) {
    if (!source.filtered(time_s, spacing_mm, filter_mm, window.i0, window.j0, window.nx, window.nz,
                         begin * per, std::min(blocks, end * per), heights))
      ok.store(false, std::memory_order_relaxed);
  });
  return ok.load(std::memory_order_relaxed);
}

bool same_window(const gfx::TerrainField& a, const gfx::TerrainField& b) noexcept {
  return a.i0 == b.i0 && a.j0 == b.j0 && a.nx == b.nx && a.nz == b.nz;
}

u64 samples_of(const gfx::TerrainField& w) noexcept { return u64{w.nx} * w.nz; }

f64 ms_since(i64 started) noexcept {
  return static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
}

}  // namespace

bool TerrainMotion::evaluate_level(const Level& level, f64 time_s, const gfx::TerrainField& window,
                                   Vector<f32>& out) {
  if (level.source != nullptr) {
    return evaluate_window(*level.source, jobs_, time_s, level.lattice, window, out);
  } else {
    evaluate_window(*sampler_, jobs_, time_s, level.lattice, window, out);
    return true;
  }
}

f64 TerrainMotion::next_time_of(const Level& level, f64 from_s) const noexcept {
  if (level.source != nullptr) {
    return terrain_next_time(*level.source, from_s, level.spacing_m, config_.fraction,
                             config_.min_step_s, config_.max_step_s, level.lattice.filter_mm);
  }
  return terrain_next_time(*sampler_, from_s, level.spacing_m, config_.fraction, config_.min_step_s,
                           config_.max_step_s);
}

f64 TerrainMotion::surface_s() const noexcept {
  for (const Level& level : levels_) {
    if (!level.hidden) return level.blend.surface_s;
  }
  return levels_.empty() ? 0.0 : levels_[0].blend.surface_s;
}

bool TerrainMotion::start(GpuScene& scene, TerrainLevelSet* rings, const TimeLapseConfig& config,
                          jobs::JobSystem* jobs, std::string* error) {
  finish();
  levels_.clear();
  scene_ = nullptr;
  rings_ = nullptr;
  const auto fail = [&](std::string sentence) {
    if (error != nullptr) *error = std::move(sentence);
    return false;
  };
  if (!(config.rate >= 0.0)) return fail("time-lapse: the rate must not be negative");
  if (scene.terrain_level_count() == 0) {
    return fail(
        "time-lapse: the scene's terrain does not move (it must name the dune generator, and the "
        "settings ask for a time rate above zero or the terrain rings, when the GPU scene is "
        "made)");
  }
  if (rings != nullptr && rings->valid() && scene.terrain_level_count() > 1) {
    if (rings->level_count() != scene.terrain_level_count())
      return fail("terrain rings: the GPU scene was made with other rings than these");
    rings_ = rings;
  } else if (scene.terrain_level_count() > 1) {
    return fail("terrain rings: the GPU scene has ring levels, and no ring set was handed over");
  }
  config_ = config;
  jobs_ = jobs;
  // Offscreen a frame waits for the field it needs, so nothing is spread over frames: the next
  // frame copies every field whole (renderer.terrain.upload_mib is for a window's frames).
  if (config_.wait) scene.set_terrain_upload_budget(0);
  desc_ = std::make_unique<TerrainDesc>(scene.data().terrain);
  sampler_ = std::make_unique<TerrainSampler>(*desc_);
  const scene_gen::TileSource* source = rings_ != nullptr ? rings_->source() : nullptr;
  source_moves_ = source != nullptr ? source->moves() : sampler_->moves();
  // The level machinery also streams still ground. Time controls must not turn an authored
  // surface into a time-lapse or ask it for duplicate future fields.
  if (!source_moves_) config_.rate = 0.0;
  start_s_ = desc_->time_s;
  game_s_ = 0.0;
  real_s_ = 0.0;
  last_move_m_ = 0.0;
  TerrainClockConfig clock_config;
  clock_config.rate = config_.rate;
  clock_.reset(clock_config);
  max_latency_s_ = 0.0;
  speed_ratio_ = 0.0;
  start_rate_ = config_.rate;
  rate_changes_ = 0;
  moved_once_ = false;
  stopped_frames_ = 0;
  braked_frames_ = 0;
  recentre_ = Recentre::none;
  rings_stopped_ = false;
  frames_ = 0;
  asked_frame_ = 0;
  frozen_frame_ = 0;
  ring_stats_ = RingStats{};
  uploads_.clear();
  swap_slots_.clear();
  swap_mark_.clear();
  if (rings_ != nullptr) {
    u32 most_slots = 0;
    u32 all_slots = 0;
    for (u32 k = 1; k < rings_->level_count(); ++k) {
      ring_stats_.chunks_resident += rings_->chunks(k).size();
      most_slots = std::max(most_slots, scene.terrain_slots(k));
      all_slots += scene.terrain_slots(k);
    }
    ring_stats_.most_chunks = ring_stats_.chunks_resident;
    uploads_.reserve(all_slots);
    swap_slots_.reserve(most_slots);
    swap_mark_.assign(most_slots, u8{0});
  }
  upload_next_ = 0;
  upload_frames_ = 0;
  upload_bytes_ = 0;
  pending_moved_ = 0;
  for (Pair& p : pending_)
    p = Pair{};
  // The world's tiles have their own budget: their rebuilds come every few frames, a ring's every
  // few seconds.
  const bool tiles = rings_ != nullptr && rings_->shares_vertices();
  upload_budget_bytes_ =
      static_cast<u64>((tiles ? tile_upload_mib.get() : ring_upload_mib.get()) * 1024.0 * 1024.0);
  shown_layout_ = rings_ != nullptr ? rings_->layout() : TerrainRingLayout{};
  pending_layout_ = shown_layout_;
  levels_.resize(scene.terrain_level_count());
  for (u32 k = 0; k < levels_.size(); ++k) {
    Level& level = levels_[k];
    level.lattice = scene.terrain_lattice(k);
    level.spacing_m = level.lattice.spacing;
    level.slots = scene.terrain_field_slots(k);
    level.hidden = k == 0 && rings_ != nullptr && !rings_->grid_drawn();
    level.source = k > 0 && rings_ != nullptr ? rings_->source() : nullptr;
    if (k == 0) {
      level.window = gfx::TerrainField{};
      level.window.nx = level.hidden ? 1u : level.lattice.size;
      level.window.nz = level.hidden ? 1u : level.lattice.size;
    } else {
      level.window = rings_->field_window(k, shown_layout_);
    }
    if (samples_of(level.window) > scene.terrain_field_capacity(k))
      return fail("time-lapse: a terrain level's window is larger than its field slots");
    // The rest pose: the heights at the scene's own time, which on the scene's grid are the mesh's
    // to the bit (`evaluate_terrain_heights`) and on a ring its chunks' to the micrometre they
    // were built at. The first frame draws them; nothing jumps when the time-lapse starts. The
    // grid under the world's tiles draws nothing and is given nothing.
    const i64 started = time::monotonic_ns();
    Vector<f32> heights;
    if (!level.hidden && !evaluate_level(level, start_s_, level.window, heights))
      return fail("terrain source refused a field at spacing " +
                  std::to_string(level.lattice.spacing_mm) + " mm, filter " +
                  std::to_string(level.lattice.filter_mm) +
                  " mm (missing tile or unsupported filter)");
    f64 padding = 0.0;
    if (k == 0) {
      level.rest = heights;
    } else {
      padding =
          rings_->padding(k, std::span<const f32>(heights.data(), heights.size()), level.window);
    }
    if (!level.hidden) {
      gfx::BufferResource staging;
      if (!scene.terrain_staging(k, heights.size(), staging, error)) return false;
      std::memcpy(staging.mapped, heights.data(), heights.size() * sizeof(f32));
      // The first frame shows it: copied whole by that frame, whatever the budget.
      if (!scene.terrain_upload(k, 0, level.window, staging, error, true)) return false;
    }
    level.a = Field{0, start_s_, padding, 0.0, level.window};
    level.b = Field{};
    level.has_b = false;
    for (u32 e = 0; e < Level::k_ahead; ++e) {
      level.next[e] = Field{};
      level.next_state[e] = Level::Next::none;
    }
    level.ahead = 0;
    level.newest_delta_m = 0.0;
    level.wanted_s = 0.0;
    level.blend = TerrainBlend{};
    level.blend.time_a = level.blend.time_b = level.blend.surface_s = start_s_;
    level.eval_ms_ema = ms_since(started);
    level.stats = LevelStats{};
    level.stats.spacing_m = level.spacing_m;
    level.stats.last_eval_ms = level.eval_ms_ema;
    level.stats.last_hash = hash_bytes(heights.data(), heights.size() * sizeof(f32));
    level.shown_slots.clear();
    level.shown_mask.clear();
    if (k > 0 && rings_ != nullptr) {
      const u32 slots = scene.terrain_slots(k);
      level.shown_slots.reserve(slots);
      level.shown_mask.assign(slots, u8{0});
      for (const TerrainChunk& chunk : rings_->chunks(k)) {
        if (chunk.slot == ~0u) continue;
        level.shown_slots.push_back(chunk.slot);
        level.shown_mask[chunk.slot] = 1;
      }
    }
    level.cache.clear();
    level.cache.push_back(Cached{start_s_, level.window, std::move(heights)});
  }
  scene_ = &scene;
  for (u32 k = 0; k < levels_.size(); ++k)
    show(k);
  stop_ = false;
  busy_ = false;
  task_ = Task{};
  worker_ = std::thread([this] { worker_main(); });
  if (rings_ != nullptr) {
    ring_stop_ = false;
    ring_busy_ = false;
    ring_task_ = RingTask{};
    ring_worker_ = std::thread([this] { ring_worker_main(); });
  }
  schedule_next();
  ENGINE_LOG_INFO(log_renderer, "terrain time-lapse", log::field("rate", config_.rate),
                  log::field("levels", levels_.size()), log::field("fraction", config_.fraction),
                  log::field("spacing_m", levels_[0].spacing_m),
                  log::field("rest_ms", levels_[0].stats.last_eval_ms),
                  log::field("rings", rings_ != nullptr), log::field("wait", config_.wait));
  return true;
}

bool TerrainMotion::set_rate(f64 rate) noexcept {
  if (!active() || !(rate >= 0.0) || !std::isfinite(rate)) return false;
  if (!source_moves_) return true;  // still terrain stays at its authored time
  if (rate == config_.rate) return true;
  const f64 was = config_.rate;
  config_.rate = rate;
  clock_.set_rate(rate);
  ++rate_changes_;
  // The next field is timed at the new rate: `schedule` reads the rate, and the turnaround it is
  // timed by is the time from wanting a field to its being ready. A level with nothing on its way
  // comes to want its next field now, because the time before — at a rate of zero, when nothing is
  // asked for, or at a rate whose field it had already been given — is no field's turnaround. A
  // field on its way keeps the moment it was wanted: its turnaround is a real one.
  for (Level& level : levels_) {
    if (level.wanted_s >= 0.0 && !level.on_its_way()) level.wanted_s = real_s_;
  }
  ENGINE_LOG_INFO(log_renderer, "terrain time-lapse rate", log::field("from", was),
                  log::field("to", rate), log::field("game_time_s", game_time_s()),
                  log::field("latency_s", clock_.latency_s()), log::field("wait", config_.wait));
  return true;
}

void TerrainMotion::finish() {
  // Hosts finish before destroying their GPU scene, then the owning destructor finishes again.
  // A second finish must not touch that scene through the retained pointer used by summaries.
  if (!worker_.joinable() && !ring_worker_.joinable()) return;
  if (ring_worker_.joinable()) {
    {
      std::unique_lock<std::mutex> lock(ring_mutex_);
      ring_stop_ = true;
    }
    ring_wake_.notify_all();
    ring_worker_.join();
  }
  if (worker_.joinable()) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    worker_.join();
  }
  if (scene_ == nullptr) return;
  // A field finished and not handed over yet goes to the scene, which frees its staging with its
  // own if no frame copies it; a re-centre's goes back unused.
  Task finished;
  bool have = false;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (busy_ && task_.done) {
      finished = std::move(task_);
      task_ = Task{};
      have = true;
    }
    busy_ = false;
  }
  if (have && finished.kind == Task::Kind::field) take_field(finished);
  if (have && finished.kind == Task::Kind::pairs) {
    for (Pair& p : finished.pairs) {
      scene_->terrain_retire(p.staging_a);
      scene_->terrain_retire(p.staging_b);
    }
  }
  for (Pair& p : pending_) {
    scene_->terrain_retire(p.staging_a);
    scene_->terrain_retire(p.staging_b);
    p = Pair{};
  }
  ring_busy_ = false;
}

void TerrainMotion::worker_main() {
  for (;;) {
    std::unique_lock<std::mutex> lock(mutex_);
    wake_.wait(lock, [&] { return stop_ || (busy_ && !task_.done); });
    if (busy_ && !task_.done) {
      lock.unlock();
      {
        profiling::TraceStage stage(task_.kind == Task::Kind::field ? "terrain field"
                                                                    : "terrain pairs");
        g_terrain_task_stage.store(stage.id(), std::memory_order_relaxed);
        if (task_.kind == Task::Kind::field) {
          run_field(task_);
        } else {
          run_pairs(task_);
        }
      }
      lock.lock();
      task_.done = true;
      done_.notify_all();
      continue;
    }
    if (stop_) return;
  }
}

void TerrainMotion::ring_worker_main() {
  for (;;) {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    ring_wake_.wait(lock, [&] { return ring_stop_ || (ring_busy_ && !ring_task_.done); });
    if (ring_busy_ && !ring_task_.done) {
      lock.unlock();
      {
        profiling::TraceStage stage("terrain rebuild");
        g_terrain_ring_stage.store(stage.id(), std::memory_order_relaxed);
        run_rings(ring_task_);
      }
      lock.lock();
      ring_task_.done = true;
      ring_done_.notify_all();
      continue;
    }
    if (ring_stop_) return;
  }
}

// ---- the field worker's side: a level's cache and rest are its alone ---------------------------

const f32* TerrainMotion::field_heights(Level& level, f64 time_s, const gfx::TerrainField& window,
                                        Vector<f32>& scratch) {
  for (const Cached& c : level.cache) {
    if (c.time_s == time_s && same_window(c.window, window)) return c.heights.data();
  }
  // Not kept (it should have been): made again, which costs a field and changes nothing.
  if (field_over(level, time_s, window, scratch) == ~u64{0}) return nullptr;
  return scratch.data();
}

// A level's field at `time_s` over `window`, from a kept field at the same time over another
// window where the two overlap and evaluated where they do not: the evaluation is a function of
// the lattice point and the time (`evaluate_terrain_window`, which terrain_generator_tests.cpp
// holds to the point function), so the copy is the same bytes an evaluation would be — and a ring
// re-centred by a snap step has most of its new window in its old one.
u64 TerrainMotion::field_over(Level& level, f64 time_s, const gfx::TerrainField& window,
                              Vector<f32>& out) {
  out.resize(static_cast<usize>(window.nx) * window.nz);
  const Cached* from = nullptr;
  for (const Cached& c : level.cache) {
    if (c.time_s == time_s) from = &c;
  }
  const i32 wi1 = window.i0 + static_cast<i32>(window.nx);
  const i32 wj1 = window.j0 + static_cast<i32>(window.nz);
  i32 oi0 = window.i0;
  i32 oi1 = window.i0;
  i32 oj0 = window.j0;
  i32 oj1 = window.j0;
  if (from != nullptr) {
    oi0 = std::max(window.i0, from->window.i0);
    oj0 = std::max(window.j0, from->window.j0);
    oi1 = std::min(wi1, from->window.i0 + static_cast<i32>(from->window.nx));
    oj1 = std::min(wj1, from->window.j0 + static_cast<i32>(from->window.nz));
  }
  if (from == nullptr || oi0 >= oi1 || oj0 >= oj1) {
    if (!evaluate_level(level, time_s, window, out)) return ~u64{0};
    return samples_of(window);
  }
  for (i32 j = oj0; j < oj1; ++j) {
    const f32* src = from->heights.data() +
                     static_cast<usize>(j - from->window.j0) * from->window.nx +
                     static_cast<usize>(oi0 - from->window.i0);
    f32* dst = out.data() + static_cast<usize>(j - window.j0) * window.nx +
               static_cast<usize>(oi0 - window.i0);
    std::memcpy(dst, src, static_cast<usize>(oi1 - oi0) * sizeof(f32));
  }
  Vector<f32> part;
  u64 evaluated = 0;
  bool ok = true;
  const auto evaluate_rect = [&](i32 i0, i32 j0, i32 i1, i32 j1) {
    if (i0 >= i1 || j0 >= j1) return;
    gfx::TerrainField rect{};
    rect.i0 = i0;
    rect.j0 = j0;
    rect.nx = static_cast<u32>(i1 - i0);
    rect.nz = static_cast<u32>(j1 - j0);
    evaluated += samples_of(rect);
    if (!evaluate_level(level, time_s, rect, part)) {
      ok = false;
      return;
    }
    for (i32 j = j0; j < j1; ++j) {
      std::memcpy(out.data() + static_cast<usize>(j - window.j0) * window.nx +
                      static_cast<usize>(i0 - window.i0),
                  part.data() + static_cast<usize>(j - j0) * rect.nx, rect.nx * sizeof(f32));
    }
  };
  evaluate_rect(window.i0, window.j0, wi1, oj0);  // the rows before the overlap
  evaluate_rect(window.i0, oj1, wi1, wj1);        // and after it
  evaluate_rect(window.i0, oj0, oi0, oj1);        // the overlap's rows, to its left
  evaluate_rect(oi1, oj0, wi1, oj1);              // and to its right
  return ok ? evaluated : ~u64{0};
}

void TerrainMotion::keep_field(Level& level, f64 time_s, const gfx::TerrainField& window,
                               Vector<f32>&& heights, f64 keep_from_s) {
  // What no later field is measured from and no re-centre carries over goes: fields older than
  // the level's a, and fields over a window the level no longer draws.
  Vector<Cached> kept;
  for (Cached& c : level.cache) {
    if (c.time_s >= keep_from_s && c.time_s != time_s && same_window(c.window, window))
      kept.push_back(std::move(c));
  }
  kept.push_back(Cached{time_s, window, std::move(heights)});
  while (kept.size() > 4)
    kept.erase(kept.begin());
  level.cache = std::move(kept);
}

void TerrainMotion::run_field(Task& task) {
  Level& level = levels_[task.level];
  const i64 started = time::monotonic_ns();
  Vector<f32> heights;
  if (!evaluate_level(level, task.time_s, task.window, heights)) {
    task.ok = false;
    return;
  }
  const usize n = heights.size();
  const std::span<const f32> field(heights.data(), n);
  Vector<f32> scratch;
  const f32* from = field_heights(level, task.from_s, task.window, scratch);
  if (from == nullptr) {
    task.ok = false;
    return;
  }
  task.delta_m =
      terrain_field_delta(std::span<const f32>(from, n), task.window, field, task.window);
  if (task.level == 0) {
    task.padding_m = terrain_field_delta(std::span<const f32>(level.rest.data(), level.rest.size()),
                                         task.window, field, task.window);
  } else {
    task.padding_m = rings_->padding(task.level, field, task.window);
  }
  std::memcpy(task.staging.mapped, heights.data(), n * sizeof(f32));
  task.hash = hash_bytes(heights.data(), n * sizeof(f32));
  keep_field(level, task.time_s, task.window, std::move(heights), task.keep_from_s);
  task.eval_ms = ms_since(started);
}

// A re-centre's pairs, once the rings hold them: each moved ring's pair over its new window (kept
// fields copied, the new strip evaluated), and every moved ring's paddings measured against the
// chunks it will be drawn over from the swap on — and the ones it is drawn over until then.
void TerrainMotion::run_pairs(Task& task) {
  const i64 started = time::monotonic_ns();
  for (u32 k = 1; k < levels_.size(); ++k) {
    Pair& p = task.pairs[k];
    if (!p.moved && !p.window_changed) continue;
    Level& level = levels_[k];
    if (!p.frozen) {
      // A tile level taking fields through the swap (its window stays): every field it holds —
      // its cache keeps its a and everything after — measured against the tiles it will be drawn
      // over and the ones it is drawn over now.
      p.measured = 0;
      for (const Cached& c : level.cache) {
        if (p.measured >= std::size(p.measured_time) || !same_window(c.window, p.a.window))
          continue;
        p.measured_time[p.measured] = c.time_s;
        // Against the chunks the rebuild added, where the set knows them: the swap keeps the
        // larger of this and what the field had, which covers every chunk kept and let go.
        const std::span<const f32> heights(c.heights.data(), c.heights.size());
        p.measured_padding[p.measured] = rings_->changed_only()
                                             ? rings_->padding_added(k, heights, c.window)
                                             : rings_->padding(k, heights, c.window);
        ++p.measured;
      }
      continue;
    }
    const gfx::TerrainField& w = p.a.window;
    const usize count = samples_of(w);
    Vector<f32> ha;
    Vector<f32> hb;
    const f32* pa = nullptr;
    const f32* pb = nullptr;
    if (p.window_changed) {
      const u64 a_samples = field_over(level, p.a.time_s, w, ha);
      if (a_samples == ~u64{0}) {
        task.ok = false;
        return;
      }
      task.evaluated += a_samples;
      pa = ha.data();
      if (p.has_b) {
        const u64 b_samples = field_over(level, p.b.time_s, w, hb);
        if (b_samples == ~u64{0}) {
          task.ok = false;
          return;
        }
        task.evaluated += b_samples;
        pb = hb.data();
        p.b.delta_m = terrain_field_delta(std::span<const f32>(pa, count), w,
                                          std::span<const f32>(pb, count), w);
      }
    } else {
      pa = field_heights(level, p.a.time_s, w, ha);
      if (p.has_b) pb = field_heights(level, p.b.time_s, w, hb);
    }
    if (pa == nullptr || (p.has_b && pb == nullptr)) {
      task.ok = false;
      return;
    }
    // A field over a moved window is the same heights at every point the old one had (a function
    // of the point and the time), so what it measured over the chunks kept still holds and only
    // the chunks the rebuild added are new to it — where the set knows which those are.
    if (rings_->changed_only()) {
      p.a.padding_m =
          std::max(p.a.padding_m, rings_->padding_added(k, std::span<const f32>(pa, count), w));
      if (p.has_b)
        p.b.padding_m =
            std::max(p.b.padding_m, rings_->padding_added(k, std::span<const f32>(pb, count), w));
    } else {
      p.a.padding_m = rings_->padding(k, std::span<const f32>(pa, count), w);
      if (p.has_b) p.b.padding_m = rings_->padding(k, std::span<const f32>(pb, count), w);
    }
    if (p.window_changed) {
      std::memcpy(p.staging_a.mapped, pa, count * sizeof(f32));
      if (p.has_b) std::memcpy(p.staging_b.mapped, pb, count * sizeof(f32));
      keep_field(level, p.a.time_s, w, std::move(ha), p.a.time_s);
      if (p.has_b) keep_field(level, p.b.time_s, w, std::move(hb), p.a.time_s);
    }
  }
  task.eval_ms = ms_since(started);
}

// ---- the ring worker's side: the ring set's chunk lists are its while a re-centre runs ---------

void TerrainMotion::run_rings(RingTask& task) {
  const i64 started = time::monotonic_ns();
  std::string error;
  u32 moved = 0;
  // What the levels held before: what a re-centre did not keep, it dropped.
  u32 before = 0;
  for (u32 k = 1; k < rings_->level_count(); ++k)
    before += rings_->chunks(k).size();
  // The chunks' rest heights are the field at the surface's time when the camera asked, which a
  // drawn field differs from by what the sand moved since: the padding measures it.
  if (!rings_->update(task.camera, task.time_s, task.layout,
                      std::span<const TerrainLevelSet::Heights>(), jobs_, moved, &error)) {
    task.ok = false;
    task.error = error;
  } else if (!(rings_->layout() == task.layout)) {
    task.ok = false;
    task.error = "terrain rings: a re-centre did not land where the frame asked it to";
  }
  task.moved = moved;
  task.built = rings_->last_built();
  task.kept = rings_->last_kept();
  task.dropped = before > task.kept ? before - task.kept : 0;
  rings_->last_build_cpu(task.heights_cpu_ms, task.mesh_cpu_ms);
  task.ms = ms_since(started);
}

// ---- the frame's side ---------------------------------------------------------------------------

bool TerrainMotion::worker_busy() {
  std::unique_lock<std::mutex> lock(mutex_);
  return busy_;
}

void TerrainMotion::wait_worker() {
  {
    const profiling::TraceWait wait("terrain worker wait",
                                    g_terrain_task_stage.load(std::memory_order_relaxed));
    const i64 waited_from = time::monotonic_ns();
    std::unique_lock<std::mutex> lock(mutex_);
    done_.wait(lock, [&] { return !busy_ || task_.done; });
    frame_layout_.wait_ms += ms_since(waited_from);  // the frame's thread, standing still (T137)
  }
  take_finished();
}

void TerrainMotion::post(Task&& task) {
  {
    std::unique_lock<std::mutex> lock(mutex_);
    task_ = std::move(task);
    task_.done = false;
    busy_ = true;
  }
  wake_.notify_all();
}

u32 TerrainMotion::free_slot(const Level& level, u32 besides) const noexcept {
  for (u32 s = 0; s < level.slots; ++s) {
    if (s == besides || s == level.a.slot) continue;
    if (level.has_b && s == level.b.slot) continue;
    bool taken = false;
    for (u32 e = 0; e < level.ahead; ++e)
      taken = taken || s == level.next[e].slot;
    if (taken) continue;
    return s;
  }
  return ~0u;
}

// Asks the worker for the field after `level`'s newest, timed by the cadence rule (and, without
// `wait`, far enough ahead that it is there before the surface needs it and the pair it ends is
// crossed within the per-frame bound: `terrain_keep_up_time`). False when the worker is busy, the
// level holds its pair for a re-centre, has a field on its way or no room for another, or there is
// no slot.
bool TerrainMotion::schedule(u32 k) {
  Level& level = levels_[k];
  if (level.hidden || frozen(k) || level.ahead >= level.max_ahead() || level.on_its_way() ||
      !(config_.rate > 0.0))
    return false;
  if (worker_busy()) return false;
  const u32 slot = free_slot(level);
  if (slot == ~0u) return false;
  const f64 from = level.newest_s();
  f64 at = next_time_of(level, from);
  if (!config_.wait) {
    TerrainKeepUp keep;
    keep.rate = config_.rate;
    // The worst recent turnaround; before the first, the rest pose's evaluation.
    keep.turnaround_s = std::max(clock_.turnaround_s(k), level.eval_ms_ema / 1000.0);
    keep.lead = config_.lead * static_cast<f64>(Level::k_ahead + 1 - level.max_ahead());
    keep.frame_s = frame_s_ema_;
    keep.delta_m = level.newest_delta_m;
    keep.budget_m = config_.fraction * level.spacing_m;
    keep.longest_step_s = config_.max_step_s;
    bool late = false;
    at = terrain_keep_up_time(from, at, keep, &late);
    if (late) ++level.stats.late;
  }
  level.stats.max_step_s = std::max(level.stats.max_step_s, at - from);
  gfx::BufferResource staging;
  std::string error;
  if (!scene_->terrain_staging(k, samples_of(level.window), staging, &error)) {
    ENGINE_LOG_ERROR(log_renderer, "a terrain field's staging could not be made",
                     log::field("error", error));
    return false;
  }
  const u32 e = level.ahead++;
  level.next[e] = Field{slot, at, 0.0, 0.0, level.window};
  level.next_state[e] = Level::Next::evaluating;
  Task task;
  task.kind = Task::Kind::field;
  task.level = k;
  task.time_s = at;
  task.from_s = from;
  // The scene's grid measures its next field from its newest alone; a ring keeps its a too, which a
  // re-centre carries over to the new layout with its b.
  task.keep_from_s = k == 0 ? from : level.a.time_s;
  task.window = level.window;
  task.staging = staging;
  post(std::move(task));
  return true;
}

// The field worker's next task when it has none: a re-centre's pairs when the rings hold them,
// else the next field of the level whose newest field the surface reaches first.
void TerrainMotion::schedule_next() {
  if (worker_busy()) return;
  if (recentre_ == Recentre::pairs_asked) {
    schedule_pairs();
    return;
  }
  if (!(config_.rate > 0.0)) return;
  u32 best = ~0u;
  f64 best_from = 0.0;
  for (u32 k = 0; k < levels_.size(); ++k) {
    const Level& level = levels_[k];
    if (level.hidden || frozen(k) || level.ahead >= level.max_ahead() || level.on_its_way())
      continue;
    const f64 from = level.newest_s();
    if (best == ~0u || from < best_from) {
      best = k;
      best_from = from;
    }
  }
  if (best != ~0u) schedule(best);
}

void TerrainMotion::take_finished() {
  Task finished;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!busy_ || !task_.done) return;
    finished = std::move(task_);
    task_ = Task{};
    busy_ = false;
  }
  if (finished.kind == Task::Kind::field) {
    take_field(finished);
  } else {
    take_pairs(finished);
  }
}

// A field the worker finished goes to the scene, which the next frame copies into its slot.
void TerrainMotion::take_field(Task& finished) {
  Level& level = levels_[finished.level];
  if (!finished.ok) {
    scene_->terrain_retire(finished.staging);
    drop_ahead(finished.level);
    set_rate(0.0);
    ENGINE_LOG_ERROR(log_renderer, "terrain source refused a field; surface time stopped",
                     log::field("level", finished.level));
    return;
  }
  const u32 e = level.ahead > 0 ? level.ahead - 1 : 0;
  if (frozen(finished.level) || level.ahead == 0 ||
      level.next_state[e] != Level::Next::evaluating) {
    // A ring's field the freeze made stale (`drop_ahead`): the re-centre carries the ring's pair
    // over, and the fields after it are asked for again once the rings are swapped.
    scene_->terrain_retire(finished.staging);
    return;
  }
  std::string error;
  if (!scene_->terrain_upload(finished.level, level.next[e].slot, finished.window, finished.staging,
                              &error)) {
    ENGINE_LOG_ERROR(log_renderer, "a terrain field could not be handed over",
                     log::field("error", error));
    scene_->terrain_retire(finished.staging);
    level.next[e] = Field{};
    level.next_state[e] = Level::Next::none;
    --level.ahead;
    return;
  }
  level.next[e].delta_m = finished.delta_m;
  level.next[e].padding_m = finished.padding_m;
  level.next[e].window = finished.window;
  level.newest_delta_m = finished.delta_m;
  level.eval_ms_ema = level.stats.evaluated == 0 ? finished.eval_ms
                                                 : 0.5 * level.eval_ms_ema + 0.5 * finished.eval_ms;
  ++level.stats.evaluated;
  level.stats.last_eval_ms = finished.eval_ms;
  level.stats.total_eval_ms += finished.eval_ms;
  level.stats.last_hash = finished.hash;
  // Taken as b only once its last piece is in a frame (`GpuScene::terrain_slot_uploaded`).
  level.next_state[e] = Level::Next::uploading;
  if (scene_->terrain_slot_uploaded(finished.level, level.next[e].slot))
    field_ready(finished.level, e);
}

// A level's field has its last piece in a frame: it may be drawn, and how long it took to come is
// what the clock's latency and the next field's timing are made of.
void TerrainMotion::field_ready(u32 k, u32 e) {
  Level& level = levels_[k];
  level.next_state[e] = Level::Next::ready;
  const f64 took = std::max(real_s_ - level.wanted_s, 0.0);
  if (level.wanted_s >= 0.0) {
    clock_.arrived(k, took);
    level.stats.last_turnaround_s = took;
    level.stats.max_turnaround_s = std::max(level.stats.max_turnaround_s, took);
  }
  level.wanted_s = level.ahead < level.max_ahead() ? real_s_ : -1.0;
}

// A ring's fields after b, dropped at a freeze: their slots are what the re-centre carries its
// pair over into. One on the worker comes back while the ring is frozen (the pairs wait for the
// worker) and is retired then (`take_field`).
void TerrainMotion::drop_ahead(u32 k) {
  Level& level = levels_[k];
  for (u32 e = 0; e < Level::k_ahead; ++e) {
    level.next[e] = Field{};
    level.next_state[e] = Level::Next::none;
  }
  level.ahead = 0;
  level.wanted_s = -1.0;
}

// ---- the rings' re-centres
// -----------------------------------------------------------------------

// The camera has left a ring's middle half: its chunks are rebuilt on the ring worker, from the
// field at the surface's time, while the sand goes on moving.
void TerrainMotion::ask_recentre(WorldPos camera) {
  const TerrainRingLayout next = rings_->next_layout(camera, shown_layout_);
  if (next == shown_layout_) {
    // What is drawn is what this camera asks for: no lag.
    shown_camera_ = camera;
    shown_asked_frame_ = frames_;
    return;
  }
  pending_layout_ = next;
  asked_frame_ = frames_;
  pending_camera_ = camera;
  // What the rebuild is to be of, taken on this thread before the worker has it: a tile set's
  // tiles as the world last handed them over, which the frame may change again meanwhile.
  rings_->prepare(next);
  RingTask task;
  task.camera = camera;
  task.time_s = surface_s();
  task.layout = next;
  {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    ring_task_ = std::move(task);
    ring_task_.done = false;
    ring_busy_ = true;
  }
  ring_wake_.notify_all();
  recentre_ = Recentre::rebuilding;
}

// A finished rebuild: its new chunks queued for upload. `block` waits for it.
bool TerrainMotion::take_rings(bool block) {
  RingTask finished;
  {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    if (!ring_busy_) return false;
    if (block) {
      const profiling::TraceWait wait("terrain rebuild wait",
                                      g_terrain_ring_stage.load(std::memory_order_relaxed));
      // **The offscreen wait** (T137; renderer.md, "What a frame waits for"): the frame's thread
      // stands here for the whole rebuild, which a window's never does. Named in the frame's
      // record (`terrain.wait_ms`) so that a flight's long frames say they are this.
      const i64 waited_from = time::monotonic_ns();
      ring_done_.wait(lock, [&] { return ring_task_.done; });
      frame_layout_.wait_ms += ms_since(waited_from);
    }
    if (!ring_task_.done) return false;
    finished = std::move(ring_task_);
    ring_task_ = RingTask{};
    ring_busy_ = false;
  }
  ++ring_stats_.rebuilds;
  ring_stats_.chunks_built += finished.built;
  ring_stats_.chunks_kept += finished.kept;
  ring_stats_.chunks_dropped += finished.dropped;
  ring_stats_.last_rebuild_ms = finished.ms;
  ring_stats_.max_rebuild_ms = std::max(ring_stats_.max_rebuild_ms, finished.ms);
  pending_built_ = finished.built;
  pending_dropped_ = finished.dropped;
  pending_rebuild_ms_ = finished.ms;
  pending_heights_cpu_ms_ = finished.heights_cpu_ms;
  pending_mesh_cpu_ms_ = finished.mesh_cpu_ms;
  if (!finished.ok) {
    abandon_recentre(finished.error);
    return true;
  }
  pending_moved_ = finished.moved;
  ring_stats_.chunks_resident = 0;
  for (u32 k = 1; k < levels_.size(); ++k)
    ring_stats_.chunks_resident += rings_->chunks(k).size();
  ring_stats_.most_chunks = std::max(ring_stats_.most_chunks, ring_stats_.chunks_resident);
  uploads_.clear();
  upload_next_ = 0;
  upload_frames_ = 0;
  upload_bytes_ = 0;
  stage_ms_ = 0.0;
  for (u32 k = 1; k < levels_.size(); ++k) {
    if ((pending_moved_ & (1u << k)) == 0) continue;
    const Vector<TerrainChunk>& chunks = rings_->chunks(k);
    if (rings_->changed_only()) {
      // The chunks the rebuild added, and nothing else to look at (terrain_levels.h).
      for (const u32 c : rings_->added(k)) {
        if (c < chunks.size() && chunks[c].slot == ~0u && !chunks[c].lod.mesh.clusters.empty())
          uploads_.push_back(Upload{k, c});
      }
      continue;
    }
    for (u32 c = 0; c < chunks.size(); ++c) {
      if (chunks[c].slot == ~0u && !chunks[c].lod.mesh.clusters.empty())
        uploads_.push_back(Upload{k, c});
    }
  }
  recentre_ = Recentre::uploading;
  return true;
}

// The queued chunks into free slots, `renderer.terrain.ring_upload_mib` a frame (at least one
// chunk), or all of them. False when one does not fit, which abandons the re-centre.
bool TerrainMotion::upload_chunks(bool all) {
  const i64 started = time::monotonic_ns();
  const u64 before = scene_->terrain_chunk_upload_bytes();
  u32 done = 0;
  // The chunks from the next on that this frame stages — as many as the budget below lets through
  // and the ring has room for — begun as one run of the ring, stream by stream (R440,
  // chunk_batch.h). 0 when that is one chunk or none, which is staged by itself.
  const auto begin_run = [&]() -> u32 {
    const u64 spent = scene_->terrain_chunk_upload_bytes() - before;
    ChunkBatch batch;
    for (u32 n = upload_next_; n < uploads_.size(); ++n) {
      if (!all && done + batch.chunks > 0 && spent + batch.bytes >= upload_budget_bytes_) break;
      if (!scene_->terrain_batch_add(rings_->chunks(uploads_[n].level)[uploads_[n].chunk], batch))
        break;
    }
    return batch.chunks > 1 && scene_->terrain_batch_begin(batch) ? batch.chunks : 0u;
  };
  u32 in_run = 0;  // chunks of the run begun that are still to come
  while (upload_next_ < uploads_.size()) {
    if (!all && done > 0 && scene_->terrain_chunk_upload_bytes() - before >= upload_budget_bytes_)
      break;
    const Upload u = uploads_[upload_next_];
    TerrainChunk& chunk = rings_->chunks(u.level)[u.chunk];
    // A window's frame stages what the staging ring has room for and leaves the rest to the next,
    // whose slot's release makes room (GpuScene::terrain_chunk_fits); one that waits for its
    // rebuild stages it all, and what does not fit goes through a buffer of its own. A run's
    // chunks have their room already.
    if (in_run == 0 && !all && done > 0 && !scene_->terrain_chunk_fits(chunk)) break;
    if (in_run == 0) in_run = begin_run();
    if (in_run > 0) --in_run;
    std::string error;
    if (!scene_->terrain_chunk_upload(u.level, chunk, &error)) {
      abandon_recentre(error);
      return false;
    }
    ++upload_next_;
    ++done;
  }
  const u64 bytes = scene_->terrain_chunk_upload_bytes() - before;
  frame_layout_.upload_bytes += bytes;
  if (done > 0) {
    ++upload_frames_;
    upload_bytes_ += bytes;
    ++ring_stats_.upload_frames;
    ring_stats_.chunks_uploaded += done;
    ring_stats_.upload_bytes += bytes;
  }
  stage_ms_ += ms_since(started);
  return true;
}

// Every chunk is on the device: the rings hold their pairs from here to the swap. A next field a
// ring has ready is not taken — its copy lands in a slot nothing shows — and is asked for again
// after the swap.
void TerrainMotion::freeze_rings() {
  frozen_frame_ = frames_;
  recentre_ = Recentre::pairs_asked;
  // Every ring level; a tile level only when its window moves (`frozen`).
  freeze_mask_ = 0;
  for (u32 k = 1; k < levels_.size(); ++k) {
    const bool freeze = !rings_->shares_vertices() ||
                        !same_window(rings_->field_window(k, pending_layout_), levels_[k].window);
    if (!freeze) continue;
    freeze_mask_ |= 1u << k;
    drop_ahead(k);
  }
}

// The field worker carries the held pairs over: into a ring's two free slots when its window
// moves, with new paddings either way.
bool TerrainMotion::schedule_pairs() {
  if (recentre_ != Recentre::pairs_asked || worker_busy()) return false;
  Task task;
  task.kind = Task::Kind::pairs;
  const auto give_back = [&] {
    for (Pair& p : task.pairs) {
      scene_->terrain_retire(p.staging_a);
      scene_->terrain_retire(p.staging_b);
    }
  };
  for (u32 k = 1; k < levels_.size(); ++k) {
    Level& level = levels_[k];
    Pair& p = task.pairs[k];
    p.moved = (pending_moved_ & (1u << k)) != 0;
    p.frozen = frozen(k);
    p.has_b = level.has_b;
    p.a = level.a;
    p.b = level.has_b ? level.b : Field{};
    const gfx::TerrainField w = rings_->field_window(k, pending_layout_);
    p.window_changed = !same_window(w, level.window);
    if (!p.window_changed) continue;
    const u32 sa = free_slot(level);
    const u32 sb = p.has_b ? free_slot(level, sa) : ~0u;
    std::string error;
    if (samples_of(w) > scene_->terrain_field_capacity(k)) {
      error = "a ring's new window is larger than its field slots";
    } else if (sa == ~0u || (p.has_b && sb == ~0u)) {
      error = "a ring has no free field slot for its pair over the new window";
    } else if (!scene_->terrain_staging(k, samples_of(w), p.staging_a, &error) ||
               (p.has_b && !scene_->terrain_staging(k, samples_of(w), p.staging_b, &error))) {
      if (error.empty()) error = "a ring's field staging could not be made";
    }
    if (!error.empty()) {
      give_back();
      abandon_recentre(error);
      return false;
    }
    p.a.slot = sa;
    p.a.window = w;
    p.a.delta_m = 0.0;
    if (p.has_b) {
      p.b.slot = sb;
      p.b.window = w;
    }
  }
  post(std::move(task));
  recentre_ = Recentre::pairing;
  return true;
}

// The carried pairs go to their slots; the swap waits for their copies to reach a frame.
void TerrainMotion::take_pairs(Task& finished) {
  pairs_samples_ = finished.evaluated;
  ring_stats_.last_pairs_ms = finished.eval_ms;
  ring_stats_.max_pairs_ms = std::max(ring_stats_.max_pairs_ms, finished.eval_ms);
  if (recentre_ != Recentre::pairing) {
    for (Pair& p : finished.pairs) {
      scene_->terrain_retire(p.staging_a);
      scene_->terrain_retire(p.staging_b);
    }
    return;
  }
  for (u32 k = 0; k < k_max_terrain_levels; ++k)
    pending_[k] = std::move(finished.pairs[k]);
  if (!finished.ok) {
    abandon_recentre(
        "terrain source refused the moved field window (missing tile or unsupported filter)");
    return;
  }
  for (u32 k = 1; k < levels_.size(); ++k) {
    Pair& p = pending_[k];
    if (!p.window_changed) continue;
    std::string error;
    bool ok = scene_->terrain_upload(k, p.a.slot, p.a.window, p.staging_a, &error);
    if (ok) p.staging_a = gfx::BufferResource{};
    if (ok && p.has_b) {
      ok = scene_->terrain_upload(k, p.b.slot, p.b.window, p.staging_b, &error);
      if (ok) p.staging_b = gfx::BufferResource{};
    }
    if (!ok) {
      abandon_recentre(error);
      return;
    }
  }
  recentre_ = Recentre::swapping;
}

// **The swap**, in one frame: every moved ring's new chunks on and its replaced ones off, the
// rings' pairs over their new windows (the same times, the same blend: the same sand), the scene
// grid's hole where the middle ring now is.
void TerrainMotion::swap_rings() {
  const i64 swap_started = time::monotonic_ns();
  // The arenas are fullest now, the new chunks in beside the old: what a ring's room is sized for.
  for (u32 k = 1; k < levels_.size(); ++k) {
    const GpuScene::ArenaFree a = scene_->terrain_arena_free(k);
    if (a.triangle_capacity == 0 || a.vertex_capacity == 0) continue;
    const f64 share =
        std::max(1.0 - static_cast<f64>(a.triangles) / static_cast<f64>(a.triangle_capacity),
                 1.0 - static_cast<f64>(a.vertices) / static_cast<f64>(a.vertex_capacity));
    ring_stats_.arena_peak_share = std::max(ring_stats_.arena_peak_share, share);
  }
  for (u32 k = 1; k < levels_.size(); ++k) {
    Level& level = levels_[k];
    Pair& p = pending_[k];
    if (p.moved && rings_->changed_only()) {
      // What the rebuild let go goes off and what it added comes on, and nothing else is looked
      // at: a tile level's swap costs the tiles that changed (renderer.md, "What a frame waits
      // for"). The list of slots shown is the full swap's, and is made again from the marks
      // should one ever follow.
      for (const u32 s : rings_->released(k)) {
        if (s >= level.shown_mask.size() || level.shown_mask[s] == 0) continue;
        scene_->terrain_chunk_show(k, s, false);
        level.shown_mask[s] = 0;
      }
      const Vector<TerrainChunk>& chunks = rings_->chunks(k);
      for (const u32 c : rings_->added(k)) {
        const u32 s = c < chunks.size() ? chunks[c].slot : ~0u;
        if (s >= level.shown_mask.size() || level.shown_mask[s] != 0) continue;
        scene_->terrain_chunk_show(k, s, true);
        level.shown_mask[s] = 1;
      }
      level.shown_stale = true;
    } else if (p.moved) {
      if (level.shown_stale) {
        level.shown_slots.clear();
        for (u32 s = 0; s < level.shown_mask.size(); ++s) {
          if (level.shown_mask[s] != 0) level.shown_slots.push_back(s);
        }
        level.shown_stale = false;
      }
      // The slots drawn from now on, marked; the ones drawn until now and not marked go off, the
      // marked ones not drawn until now come on. Linear in the level's chunks and allocating
      // nothing (every list was sized for the level's slots at `start`): a tile level holds
      // thousands of chunks, and the search this replaced was quadratic and made a list a swap.
      swap_slots_.clear();
      for (const TerrainChunk& chunk : rings_->chunks(k)) {
        if (chunk.slot == ~0u) continue;
        swap_slots_.push_back(chunk.slot);
        swap_mark_[chunk.slot] = 1;
      }
      for (const u32 s : level.shown_slots) {
        if (swap_mark_[s] != 0) continue;
        scene_->terrain_chunk_show(k, s, false);
        level.shown_mask[s] = 0;
      }
      level.shown_slots.clear();
      for (const u32 s : swap_slots_) {
        swap_mark_[s] = 0;
        level.shown_slots.push_back(s);
        if (level.shown_mask[s] != 0) continue;
        scene_->terrain_chunk_show(k, s, true);
        level.shown_mask[s] = 1;
      }
    }
    if (p.window_changed) {
      level.a = p.a;
      if (p.has_b) level.b = p.b;
      level.window = p.a.window;
    } else if (p.moved && !p.frozen) {
      // Whichever fields the level still holds of the ones measured: no smaller than they were,
      // since what they are drawn over until this frame is part of what was measured.
      const auto apply = [&](Field& f) {
        for (u32 i = 0; i < p.measured; ++i) {
          if (p.measured_time[i] == f.time_s)
            f.padding_m = std::max(f.padding_m, p.measured_padding[i]);
        }
      };
      apply(level.a);
      if (level.has_b) apply(level.b);
      for (u32 e = 0; e < level.ahead; ++e)
        apply(level.next[e]);
    } else if (p.moved) {
      level.a.padding_m = p.a.padding_m;
      if (p.has_b) level.b.padding_m = p.b.padding_m;
    }
    p = Pair{};
  }
  shown_layout_ = pending_layout_;
  recentre_ = Recentre::none;
  shown_camera_ = pending_camera_;
  shown_asked_frame_ = asked_frame_;
  frame_layout_.built = pending_built_;
  frame_layout_.dropped = pending_dropped_;
  frame_layout_.rebuild_ms = pending_rebuild_ms_;
  frame_layout_.heights_cpu_ms = pending_heights_cpu_ms_;
  frame_layout_.mesh_cpu_ms = pending_mesh_cpu_ms_;
  // The frozen levels want their next fields again from here: a freeze is not a field's
  // turnaround.
  for (u32 k = 1; k < levels_.size(); ++k) {
    if ((freeze_mask_ & (1u << k)) != 0 && levels_[k].ahead == 0) levels_[k].wanted_s = real_s_;
  }
  freeze_mask_ = 0;
  ++ring_stats_.swaps;
  ring_stats_.last_swap_frames = static_cast<u32>(frames_ - asked_frame_);
  ring_stats_.last_frozen_frames = static_cast<u32>(frames_ - frozen_frame_);
  ring_stats_.last_upload_frames = upload_frames_;
  ring_stats_.last_upload_bytes = upload_bytes_;
  uploads_.clear();
  upload_next_ = 0;
  ENGINE_LOG_INFO(
      log_renderer, "terrain rings swapped", log::field("frames", frames_ - asked_frame_),
      log::field("frozen_frames", frames_ - frozen_frame_),
      log::field("rebuild_ms", ring_stats_.last_rebuild_ms),
      log::field("pairs_ms", ring_stats_.last_pairs_ms), log::field("upload_bytes", upload_bytes_),
      log::field("upload_frames", upload_frames_), log::field("stage_ms", stage_ms_),
      log::field("swap_ms", ms_since(swap_started)), log::field("pairs_samples", pairs_samples_));
  pairs_samples_ = 0;
}

// A re-centre that cannot be drawn: whatever it uploaded is freed, the rings stay where they are
// drawn, and no further re-centre is asked for — the ground near the camera stays fine where it
// was and coarse past it, which is a picture, where a half-swapped ring would be a hole.
void TerrainMotion::abandon_recentre(const std::string& why) {
  ENGINE_LOG_ERROR(log_renderer,
                   "a terrain ring re-centre was dropped; the rings stay where they are",
                   log::field("error", why));
  for (u32 k = 1; k < levels_.size(); ++k) {
    const GpuScene::ArenaFree a = scene_->terrain_arena_free(k);
    ENGINE_LOG_INFO(
        log_renderer, "terrain ring arenas", log::field("level", k),
        log::field("free_vertices", a.vertices), log::field("largest_vertices", a.largest_vertices),
        log::field("vertex_capacity", a.vertex_capacity), log::field("free_triangles", a.triangles),
        log::field("largest_triangles", a.largest_triangles),
        log::field("triangle_capacity", a.triangle_capacity),
        log::field("free_slots", scene_->terrain_free_slots(k)));
  }
  ++ring_stats_.failed;
  rings_stopped_ = true;
  for (u32 u = 0; u < upload_next_ && u < uploads_.size(); ++u) {
    TerrainChunk& chunk = rings_->chunks(uploads_[u].level)[uploads_[u].chunk];
    if (chunk.slot != ~0u) {
      scene_->terrain_chunk_show(uploads_[u].level, chunk.slot, false);
      chunk.slot = ~0u;
    }
  }
  for (Pair& p : pending_) {
    scene_->terrain_retire(p.staging_a);
    scene_->terrain_retire(p.staging_b);
    p = Pair{};
  }
  uploads_.clear();
  upload_next_ = 0;
  recentre_ = Recentre::none;
  freeze_mask_ = 0;
}

// One frame's step of a re-centre; with `complete` (offscreen, and a frame whose surface waits
// for a frozen ring), every step at once, waiting for the workers: the re-centre is then drawn
// from the frame that asked for it, and the pictures of a run are a function of its frames.
void TerrainMotion::advance_recentre(bool complete) {
  for (u32 guard = 0; guard < 64; ++guard) {
    switch (recentre_) {
      case Recentre::none: return;
      case Recentre::rebuilding:
        if (!take_rings(complete)) return;
        break;
      case Recentre::uploading:
        if (!upload_chunks(complete)) return;
        if (upload_next_ < uploads_.size()) return;
        freeze_rings();
        break;
      case Recentre::pairs_asked:
        if (schedule_pairs()) break;
        if (recentre_ != Recentre::pairs_asked || !complete) return;
        wait_worker();  // another field first; the pairs next time round
        break;
      case Recentre::pairing:
        if (!complete) {
          take_finished();
          if (recentre_ == Recentre::pairing) return;
          break;
        }
        wait_worker();
        break;
      case Recentre::swapping:
        // The carried pairs are drawn from the frame that records their last pieces on.
        for (u32 k = 1; k < levels_.size(); ++k) {
          const Pair& p = pending_[k];
          if (!p.window_changed) continue;
          if (!scene_->terrain_slot_uploaded(k, p.a.slot)) return;
          if (p.has_b && !scene_->terrain_slot_uploaded(k, p.b.slot)) return;
        }
        swap_rings();
        return;
    }
  }
}

void TerrainMotion::frame(f64 real_dt_s, WorldPos camera) {
  if (!active()) return;
  const i64 frame_started = time::monotonic_ns();
  ++frames_;
  frame_layout_ = FrameLayout{};
  if (!shown_camera_set_) {
    // The first layout was built round the first frame's camera.
    shown_camera_ = camera;
    shown_asked_frame_ = frames_;
    shown_camera_set_ = true;
  }
  game_s_ += real_dt_s * config_.rate;
  real_s_ += real_dt_s;
  if (real_dt_s > 0.0) frame_s_ema_ = 0.9 * frame_s_ema_ + 0.1 * real_dt_s;
  const f64 target = start_s_ + game_s_;
  take_finished();
  // A field whose last piece earlier frames recorded may be taken as b now.
  for (u32 k = 0; k < levels_.size(); ++k) {
    Level& level = levels_[k];
    for (u32 e = 0; e < level.ahead; ++e) {
      if (level.next_state[e] == Level::Next::uploading &&
          scene_->terrain_slot_uploaded(k, level.next[e].slot)) {
        field_ready(k, e);
      }
    }
  }
  if (rings_ != nullptr && !rings_stopped_) {
    if (recentre_ == Recentre::none) ask_recentre(camera);
    advance_recentre(config_.wait);
  }
  const u32 n = levels_.size();
  const f64 before = surface_s();
  // The levels the surface's time is shared by: all of them, but the scene's grid under the world's
  // tiles, which is given no field and would hold the surface at the one it has. `drawn[d]` is the
  // level of the surface frame's d-th entry.
  u32 drawn[k_max_terrain_levels];
  u32 m = 0;
  for (u32 k = 0; k < n && m < k_max_terrain_levels; ++k) {
    if (!levels_[k].hidden) drawn[m++] = k;
  }
  // Where the surface goes this frame. Offscreen (`wait`), to game time, waiting below for a field
  // it has caught up with; in a window, where the clock says — game time minus L, at a speed that
  // changes a little a frame and brakes for the newest field every level has. At a rate of zero
  // too: a surface still moving from a faster rate is brought to rest by the clock rather than
  // sent to where game time stopped, L ahead of it (`set_rate`), and one at rest stays put.
  f64 goal = target;
  u32 horizon_level = ~0u;
  if (!config_.wait) {
    f64 horizon = target;
    for (u32 d = 0; d < m; ++d) {
      const u32 k = drawn[d];
      const Level& level = levels_[k];
      f64 frontier = level.has_b ? level.blend.time_b : level.blend.time_a;
      if (!frozen(k)) {
        for (u32 e = 0; e < level.ahead && level.next_state[e] == Level::Next::ready; ++e)
          frontier = level.next[e].time_s;
      }
      if (frontier < horizon) {
        horizon = frontier;
        horizon_level = k;
      }
    }
    goal = clock_.advance(real_dt_s, target, before, std::max(horizon, before));
  }
  f64 budget[k_max_terrain_levels];
  f64 moved[k_max_terrain_levels] = {};
  bool waited[k_max_terrain_levels] = {};
  for (u32 d = 0; d < m; ++d)
    budget[d] = config_.fraction * levels_[drawn[d]].spacing_m;
  TerrainSurfaceResult result;
  u32 limiting = ~0u;  // the level `result.limiting` names
  for (u32 guard = 0; guard < 256; ++guard) {
    TerrainBlend blends[k_max_terrain_levels];
    TerrainNextField next[k_max_terrain_levels];
    f64 step[k_max_terrain_levels] = {};
    u32 installed[k_max_terrain_levels] = {};
    for (u32 d = 0; d < m; ++d) {
      const u32 k = drawn[d];
      const Level& level = levels_[k];
      blends[d] = level.blend;
      next[d].ready = level.ahead > 0 && level.next_state[0] == Level::Next::ready && !frozen(k);
      next[d].time_s = level.next[0].time_s;
      next[d].delta_m = level.next[0].delta_m;
    }
    result =
        terrain_surface_frame(std::span<TerrainBlend>(blends, m), goal,
                              std::span<const f64>(budget, m), std::span<TerrainNextField>(next, m),
                              std::span<f64>(step, m), std::span<u32>(installed, m));
    limiting = result.limiting < m ? drawn[result.limiting] : ~0u;
    for (u32 d = 0; d < m; ++d) {
      const u32 k = drawn[d];
      Level& level = levels_[k];
      level.blend = blends[d];
      moved[k] += step[d];
      budget[d] = std::max(budget[d] - step[d], 0.0);
      if (installed[d] > 0) {
        // The field slots follow the pair: b's slot is a's now, the next field's is b's, and the
        // one after it moves up.
        if (level.has_b) level.a = level.b;
        level.b = level.next[0];
        level.has_b = true;
        for (u32 e = 1; e < Level::k_ahead; ++e) {
          level.next[e - 1] = level.next[e];
          level.next_state[e - 1] = level.next_state[e];
        }
        level.next[Level::k_ahead - 1] = Field{};
        level.next_state[Level::k_ahead - 1] = Level::Next::none;
        --level.ahead;
        if (level.wanted_s < 0.0) level.wanted_s = real_s_;
        level.stats.max_delta_m = std::max(level.stats.max_delta_m, level.b.delta_m);
        ++level.stats.installed;
      }
    }
    if (!result.held || !config_.wait || limiting >= n) break;
    // Offscreen: a field the surface has caught up with is waited for, so the picture of a frame
    // is a function of the frame. The worker may be busy with another level's field; that one is
    // taken, and this one asked for.
    const u32 h = limiting;
    Level& level = levels_[h];
    if (frozen(h)) {
      advance_recentre(true);
      if (frozen(h)) break;
    } else if (level.ahead == 0) {
      if (!schedule(h)) {
        if (!worker_busy()) break;
        wait_worker();
      }
    } else if (level.next_state[0] == Level::Next::evaluating) {
      wait_worker();
    } else if (level.next_state[0] == Level::Next::ready) {
      // Already here: the next pass takes it. A pass offers a level one field and a ring holds two
      // after its b, so a ring with both ready took the first, stood on it, and until 2026-10-07
      // the frame gave up here at the second — short of game time by up to a pair, in a run whose
      // field worker had got ahead of its frames and not in one whose had not, so an offscreen
      // run's pictures depended on how busy the machine was (roadmap F1,
      // docs/experiments/load-sensitive-tests-2026-10-07.md).
      continue;
    } else {
      break;
    }
    waited[h] = true;
  }
  // The grid under the world's tiles stands where the surface does, for what a summary reads of it.
  for (u32 k = 0; k < n; ++k) {
    if (levels_[k].hidden) {
      levels_[k].blend.surface_s = surface_s();
      levels_[k].blend.time_a = levels_[k].blend.surface_s;
      levels_[k].a.time_s = levels_[k].blend.surface_s;
    }
  }
  const f64 after = surface_s();
  if (!config_.wait) {
    clock_.settle(real_dt_s, before, after);
    max_latency_s_ = std::max(max_latency_s_, clock_.latency_s());
  }
  speed_ratio_ =
      config_.rate > 0.0 && real_dt_s > 0.0 ? (after - before) / (config_.rate * real_dt_s) : 0.0;
  const bool braked = !config_.wait && clock_.braked();
  if (after > before) moved_once_ = true;
  if (moved_once_ && !(after > before) && config_.rate > 0.0 && real_dt_s > 0.0) ++stopped_frames_;
  if (braked) ++braked_frames_;
  last_move_m_ = 0.0;
  for (u32 k = 0; k < n; ++k) {
    Level& level = levels_[k];
    LevelStats& stats = level.stats;
    if (result.held && limiting == k) ++stats.held;
    if (result.capped && limiting == k) ++stats.capped;
    if (waited[k]) ++stats.waited;
    stats.max_move_m = std::max(stats.max_move_m, moved[k]);
    stats.max_lag_s = std::max(stats.max_lag_s, target - level.blend.surface_s);
    stats.frame_move_m = moved[k];
    stats.frame_held = result.held && limiting == k;
    stats.frame_late = braked && horizon_level == k;
    last_move_m_ = std::max(last_move_m_, moved[k]);
    show(k);
  }
  // The sand's detail lies across the wind at the time the surface stands for, which every level
  // shares (renderer.md, "The sand close up").
  scene_->set_ground_time(after);
  schedule_next();
  // How far behind the camera the layout this frame draws is: the camera now against where it was
  // when that layout was asked for.
  if (rings_ != nullptr) {
    const f64 dx = camera.x - shown_camera_.x;
    const f64 dz = camera.z - shown_camera_.z;
    frame_layout_.lag_m = std::sqrt(dx * dx + dz * dz);
    frame_layout_.lag_frames = static_cast<u32>(frames_ - shown_asked_frame_);
    max_lag_m_ = std::max(max_lag_m_, frame_layout_.lag_m);
    max_lag_frames_ = std::max(max_lag_frames_, frame_layout_.lag_frames);
  }
  frame_layout_.host_ms = ms_since(frame_started);
}

f64 TerrainMotion::lag_s() const noexcept {
  return levels_.empty() ? 0.0 : game_time_s() - surface_s();
}

void TerrainMotion::show(u32 k) {
  const Level& level = levels_[k];
  f64 padding = std::max(level.a.padding_m, level.has_b ? level.b.padding_m : 0.0);
  // A tile draws the vertices it shares with a coarser tile from that tile's level (renderer.md,
  // "The ground from the world's tiles"), so its clusters' spheres have to cover how far those
  // levels' fields stand off its rest heights too: the largest padding of any chunk level, and the
  // largest difference between two fields of a pair, which bounds how far two levels' blends of
  // the same ground at one surface time can stand apart.
  if (k > 0 && rings_ != nullptr && rings_->shares_vertices()) {
    f64 most = 0.0;
    f64 apart = 0.0;
    for (u32 o = 1; o < levels_.size(); ++o) {
      const Level& other = levels_[o];
      most = std::max(most, std::max(other.a.padding_m, other.has_b ? other.b.padding_m : 0.0));
      if (other.has_b) apart = std::max(apart, other.b.delta_m);
    }
    padding = most + apart;
  }
  // The scene's grid leaves out the square the middle ring draws: its clusters wholly inside are
  // culled and its vertices inside are moved onto the square's edge (deform.slang). Under the
  // world's tiles it leaves out the whole world.
  const Vec4 hole = k == 0 && rings_ != nullptr ? rings_->grid_hole(shown_layout_) : Vec4{};
  scene_->terrain_show(k, level.a.slot, level.has_b ? level.b.slot : ~0u,
                       static_cast<f32>(level.blend.blend()), static_cast<f32>(padding) + 0.01f,
                       hole);
}

TerrainMotion::LevelStats TerrainMotion::level_stats(u32 k) const noexcept {
  if (k >= levels_.size()) return LevelStats{};
  const Level& level = levels_[k];
  LevelStats s = level.stats;
  s.surface_s = level.blend.surface_s;
  s.time_a = level.blend.time_a;
  s.time_b = level.has_b ? level.blend.time_b : level.blend.time_a;
  s.blend = level.blend.blend();
  s.padding_m = std::max(level.a.padding_m, level.has_b ? level.b.padding_m : 0.0);
  s.ahead = level.ahead;
  for (u32 e = 0; e < level.ahead; ++e)
    s.ready += level.next_state[e] == Level::Next::ready ? 1u : 0u;
  return s;
}

}  // namespace engine::renderer
