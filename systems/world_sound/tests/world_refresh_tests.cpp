// The refresh off the frame's thread and the surf joined into lines (roadmap S122;
// docs/subsystems/world_sound.md, "The refresh off the frame's thread", "The surf joined into
// lines"): a steady world starts no refresh and sends no command; a refresh's result is applied at
// its tick whether a worker or the tick's own thread computed it, so the null render is the same
// bytes; a worker the tick finds late is counted and the result is still the one it would have
// been; the join keeps the surf's power, and its level heard where the line's law says it must be.
// Every case judges by counts, the stage's descriptions or the null backend's bytes; none opens a
// device.

#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/memory/memory.h>
#include <core/time/time.h>
#include <foundation/tunables/tunables.h>
#include <systems/world_sound/world_sound.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace engine;
using namespace engine::world_sound;

namespace {

constexpr f64 k_far = 1.0e7;
constexpr f64 k_line_pi = 3.14159265358979323846;

struct Tunable {
  tunables::Tunable* t;
  Tunable(const char* name, const char* value) : t(tunables::find(name)) {
    REQUIRE(t != nullptr);
    REQUIRE(t->set_from_text(value));
  }
  ~Tunable() { t->reset(); }
  Tunable(const Tunable&) = delete;
  Tunable& operator=(const Tunable&) = delete;
};

// The case's world: a grove (a crown overhead, a ring near, a wood far) and a channel, every one
// sent whatever its distance, and a shore of surf when asked.
struct World {
  std::vector<Crown> crowns;
  std::vector<Stretch> stretches;
  std::vector<Surf> surf;
  const Vector<SurfLine>* lines = nullptr;  // S128: a joined shore, sent as a host sends it
  const Vector<Surf>* rows = nullptr;
  static void canopy(void* user, const WorldPos&, f64, const CrownSink& sink) {
    for (const Crown& c : static_cast<World*>(user)->crowns)
      sink.emit(sink.user, c);
  }
  static void flow(void* user, const WorldPos&, f64, const StretchSink& sink) {
    for (const Stretch& s : static_cast<World*>(user)->stretches)
      sink.emit(sink.user, s);
  }
  static void shore(void* user, const WorldPos& centre, f64 reach_m, const SurfSink& sink) {
    const World& w = *static_cast<const World*>(user);
    for (const Surf& s : w.surf)
      sink.emit(sink.user, s);
    if (w.lines == nullptr || w.rows == nullptr) return;
    for (const SurfLine& l : *w.lines)
      emit_surf(l, *w.rows, centre, reach_m, world_surf_near_m(), sink);
  }
};

World world() {
  World w;
  w.crowns.push_back(
      Crown{WorldPos{k_far + 3.0, 0.0, k_far - 2.0}, 8.0f, 200.0f, CanopyClass::Blade, 1.0f});
  for (u32 i = 0; i < 40; ++i) {
    const f64 a = 0.157 * i;
    const f64 r = 12.0 + 4.0 * i;
    w.crowns.push_back(Crown{WorldPos{k_far + r * std::cos(a), 0.0, k_far + r * std::sin(a)}, 10.0f,
                             150.0f, i % 3 == 0 ? CanopyClass::Needle : CanopyClass::Blade, 1.2f});
  }
  for (u32 i = 0; i < 10; ++i) {
    const f64 x0 = -50.0 + 10.0 * i;
    Stretch s;
    s.a = WorldPos{k_far + x0, -0.02 * x0, k_far + 30.0};
    s.b = WorldPos{k_far + x0 + 10.0, -0.02 * (x0 + 10.0), k_far + 30.0};
    s.discharge_m3s = 0.3f;
    s.drop_m = 0.2f;
    s.wet_width_m = 3.0f;
    s.froude = 0.5f;
    w.stretches.push_back(s);
  }
  return w;
}

// A straight shore along +x at z = `z`, `n` records of 16 m, each giving up `w_m` watts a metre,
// their crests arriving together.
std::vector<Surf> shore(u32 n, f64 z, f64 w_m) {
  std::vector<Surf> out;
  for (u32 i = 0; i < n; ++i) {
    Surf s;
    s.at = WorldPos{k_far - 8.0 * n + 16.0 * i + 8.0, 0.0, k_far + z};
    s.along = Vec2{1.0f, 0.0f};
    s.length_m = 16.0f;
    s.power_w_m = static_cast<f32>(w_m);
    s.height_m = 1.0f;
    s.surf_similarity = 0.6f;
    s.period_s = 8.0f;
    s.arrival_s = 3.0f;
    out.push_back(s);
  }
  return out;
}

// S127's water, built so `audio.world.max_water` at 8 bites: `streams` stretches of a channel and
// two falls, sent farthest first (so the first eight sent are not the eight nearest), with a few
// refused before any cap (no flow; one past the water's 800 m reach); then a shore of surf 35 m
// off, nearer than most of the channel and the far fall, so a stretch of surf takes a slot a
// stretch held; and two far, faint records the surf's cull skips. With 24 streams the cap is
// crossed in the flow table's visit, with 4 in the surf table's.
World capped_water(u32 streams) {
  World w;
  for (u32 n = 0; n < streams; ++n) {
    const u32 i = streams - 1u - n;  // the farthest first
    const f64 z = 25.0 + 18.0 * static_cast<f64>(i);
    const f64 x0 = -30.0 + 7.0 * static_cast<f64>(i % 5u);
    Stretch s;
    s.a = WorldPos{k_far + x0, 0.0, k_far + z};
    s.b = WorldPos{k_far + x0 + 12.0, -0.3, k_far + z + 4.0};
    s.discharge_m3s = i % 7u == 3u ? 0.0f : 0.3f + 0.05f * static_cast<f32>(i % 4u);
    s.drop_m = 0.3f;
    s.wet_width_m = 3.0f;
    s.froude = 0.5f;
    w.stretches.push_back(s);
    if (i == streams / 2u) {  // past the water's reach: refused
      Stretch beyond = s;
      beyond.a.z += 900.0;
      beyond.b.z += 900.0;
      w.stretches.push_back(beyond);
    }
  }
  for (u32 k = 0; k < 2; ++k) {
    Stretch f;
    f.a = WorldPos{k_far - 20.0 + 60.0 * static_cast<f64>(k), 3.0,
                   k_far + 70.0 + 50.0 * static_cast<f64>(k)};
    f.b = WorldPos{f.a.x, 0.0, f.a.z + 1.0};
    f.discharge_m3s = 0.4f;
    f.drop_m = 3.0f;
    f.wet_width_m = 2.0f;
    f.fall = true;
    f.lands_on_water = k == 0u;
    w.stretches.push_back(f);
  }
  w.surf = shore(12, -35.0, 900.0);
  for (u32 k = 0; k < 2; ++k) {
    Surf faint = w.surf[k];
    faint.at.z = k_far - 700.0;
    faint.power_w_m = 1e-6f;
    w.surf.push_back(faint);
  }
  return w;
}

// Waits, bounded, until the stage has no refresh queued or being computed, so that the apply that
// follows finds the result in hand: the worker's path held by construction, never by who won a
// race. False past the bound (a worker that never ran), which the case reports after its window.
bool settle(const SoundStage& stage) {
  const i64 until = time::monotonic_ns() + 60'000'000'000ll;
  while (!stage.world_refresh_settled()) {
    if (time::monotonic_ns() > until) return false;
    std::this_thread::yield();
  }
  return true;
}

std::unique_ptr<jobs::JobSystem> make_jobs() {
  jobs::JobSystemConfig c;
  c.performance_workers = 1;
  c.efficiency_workers = 1;
  c.pin_threads = false;
  return std::make_unique<jobs::JobSystem>(c);
}

struct Session {
  SoundStage stage;
  gfx::WindDesc wind;
  WorldWind frame;
  World w;
  WorldPos ears{k_far, 1.7, k_far};
  bool walk = true;
  bool clock = true;  // the sky's and the world's clocks run
  bool turbulence = true;
  bool gather_cap = true;  // S127: off only for the reference the cap is held to
  u64 fail_write_at = 0;   // the fault seam's tick for the next `open_stage` (S127; 0: never)
  Session(World world_in, jobs::JobSystem* jobs, bool turbulence_in = true,
          bool gather_cap_in = true)
      : w(std::move(world_in)), turbulence(turbulence_in), gather_cap(gather_cap_in) {
    open_stage();
    wind.kind = gfx::WindKind::fixed;
    wind.speed_m_s = 6.0;
    wind.to_deg = 90.0;
    wind.roughness_m = 0.5;
    frame.scene = &wind;
    frame.sky_time_s = 1000.0;
    frame.world_time_s = 1000.0;
    stage.set_jobs(jobs);
  }
  ~Session() { stage.set_jobs(nullptr); }
  void open_stage() {
    StageConfig config;
    config.mode = AudioMode::Null;
    config.world = true;
    config.turbulence = turbulence;
    config.gather_cap = gather_cap;
    config.fault_fail_write_at_tick = fail_write_at;
    config.tick_hz = 60;
    REQUIRE(stage.open(config, nullptr, nullptr));
    stage.set_canopy(CanopySource{&w, &World::canopy});
    stage.set_flow(FlowSource{&w, &World::flow});
    stage.set_surf(SurfSource{&w, &World::shore});
  }
  // The stage closed and opened again over `next`, its job system kept (L8 of S122's review).
  void reopen(World next) {
    REQUIRE(stage.close(nullptr));
    w = std::move(next);
    open_stage();
  }
  void tick(u32 n = 1) {
    for (u32 i = 0; i < n; ++i) {
      stage.set_listener(ears, Vec3{0.0f, 0.0f, -1.0f}, Vec3{0.0f, 1.0f, 0.0f});
      stage.set_wind(frame);
      stage.tick();
      if (clock) {
        frame.sky_time_s += 1.0 / 60.0;
        frame.world_time_s += 1.0 / 60.0;  // the gust and the water (S123)
      }
      if (walk) ears.x += 1.4 / 60.0;  // a walker's pace along x
    }
  }
  // The beds' and the water voices' power summed (the surf's join is held by the level heard).
  f64 water_db() const {
    f64 p = 0.0;
    for (u32 i = 0; i < stage.world_voice_count(); ++i) {
      const WorldVoiceInfo v = stage.world_voice(i);
      if (v.kind != WorldVoiceKind::Bed && v.kind != WorldVoiceKind::Surf) continue;
      if (v.level_db > -999.0f) p += std::pow(10.0, static_cast<f64>(v.level_db) / 10.0);
    }
    return p > 0.0 ? 10.0 * std::log10(p) : -1000.0;
  }
};

}  // namespace

TEST_CASE("world refresh: a steady world starts no refresh and sends no command") {
  // A fixed wind with no turbulence and a listener standing still: the snapshot a refresh takes is
  // the last one's from the third refresh on (the first chose from nothing, the second kept what
  // the first chose), so nothing is started, and nothing is sent once every voice has its first.
  auto jobs = make_jobs();
  Session s(world(), jobs.get(), false);
  s.walk = false;
  s.clock = false;
  s.tick(7 * 3);  // three refreshes and their results
  const WorldStats warm = s.stage.world_stats();
  CHECK(warm.refresh_started == 2u);
  CHECK(warm.refresh_skipped == 1u);
  s.tick(7 * 40);
  const WorldStats& after = s.stage.world_stats();
  CHECK(after.refreshes == warm.refreshes + 40u);
  CHECK(after.refresh_started == 2u);
  CHECK(after.refresh_skipped == warm.refresh_skipped + 40u);
  CHECK(after.commands == warm.commands);
  CHECK(after.crown_voices > 0u);
  CHECK(after.stream_voices > 0u);
  MESSAGE("snapshot " << after.snapshot_bytes << " bytes; " << after.crown_voices << " crowns, "
                      << after.stream_voices << " streams");
}

TEST_CASE("world refresh: a result is applied at its tick, on a worker or not, the same bytes") {
  // At 60 ticks a second a refresh is gathered every 7 ticks (8 a second) and applied 3 after.
  const auto run = [](jobs::JobSystem* jobs, u32 ticks, WorldStats* stats) {
    Session s(world(), jobs);
    s.tick(3);  // ticks 0 to 2: the first refresh gathered at 0, not yet applied
    CHECK(s.stage.world_stats().crown_voices == 0u);
    CHECK(s.stage.world_stats().stream_voices == 0u);
    s.tick(1);  // tick 3: applied
    CHECK(s.stage.world_stats().crown_voices > 0u);
    CHECK(s.stage.world_stats().stream_voices > 0u);
    s.tick(ticks - 4);
    if (stats != nullptr) *stats = s.stage.world_stats();
    return s.stage.render_hash();
  };
  WorldStats here{};
  const u64 inline_hash = run(nullptr, 600, &here);
  CHECK(here.refresh_on_worker == 0u);
  CHECK(here.refresh_late == 0u);
  CHECK(here.refresh_started > 60u);  // a walker's world changes every refresh
  auto jobs = make_jobs();
  for (u32 n = 0; n < 3; ++n) {
    WorldStats worker{};
    CHECK(run(jobs.get(), 600, &worker) == inline_hash);
    CHECK(worker.refresh_started == here.refresh_started);
    CHECK(worker.refresh_on_worker + worker.refresh_late >= worker.refresh_started);
    CHECK(worker.commands == here.commands);
    MESSAGE("run " << n << ": " << worker.refresh_on_worker << " of " << worker.refresh_started
                   << " on the worker, " << worker.refresh_late << " late");
  }
}

TEST_CASE("world refresh: a late worker is counted and its result is the one it would have been") {
  // The Efficiency pool's one worker held by a job of the case's own: the refresh queues behind it,
  // its tick comes, and the tick's thread takes it (counted late); the bytes are the inline run's.
  // Late by construction, not by a slow worker: the hold has begun on the pool's one worker before
  // the first refresh is queued, Efficiency jobs run on Efficiency workers alone (core/jobs), and a
  // pool never steals from the other, so nothing can take the two queued refreshes but this
  // thread, whatever order the pool keeps its queue in. After the release, the next refresh's
  // result is waited for (bounded) before its tick, so the worker's path is held by construction
  // too, never by the worker winning a race against three back-to-back null ticks.
  struct Hold {
    std::atomic<bool> begun{false};
    std::atomic<bool> release{false};
  };
  const auto render = [](jobs::JobSystem* jobs, bool hold, WorldStats& stats, WorldStats& early,
                         WorldStats& next, bool& settled) {
    Hold h;
    jobs::Counter held;
    Session s(world(), jobs);
    if (hold) {
      held.add(1);
      jobs->schedule(jobs::Pool::Efficiency, jobs::Job{[](void* p) {
                                                         Hold& hh = *static_cast<Hold*>(p);
                                                         hh.begun.store(true);
                                                         while (!hh.release.load())
                                                           platform::pause_cpu();
                                                       },
                                                       &h, &held});
      const i64 until = time::monotonic_ns() + 60'000'000'000ll;
      while (!h.begun.load() && time::monotonic_ns() < until)
        std::this_thread::yield();
      REQUIRE(h.begun.load());
    }
    // Gathered at ticks 0 and 7 behind the held worker, applied at 3 and 10, both by this thread:
    // the second gather does not wait for the first's job, still queued behind the held one.
    s.tick(11);
    early = s.stage.world_stats();
    h.release.store(true);
    if (hold) held.wait_blocking();
    // The refresh gathered at tick 14 is computed before its apply at 17: on the worker, since the
    // stale jobs of 0 and 7 and the job of 14 are the pool's alone and the first to run claims it.
    s.tick(4);
    settled = settle(s.stage);
    s.tick(3);
    next = s.stage.world_stats();
    s.tick(193);
    stats = s.stage.world_stats();
    return s.stage.render_hash();
  };
  WorldStats here{}, here_early{}, here_next{};
  bool here_settled = false;
  const u64 expected = render(nullptr, false, here, here_early, here_next, here_settled);
  CHECK(here_settled);  // with no job system nothing is ever in flight
  auto jobs = make_jobs();
  WorldStats late{}, early{}, next{};
  bool settled = false;
  CHECK(render(jobs.get(), true, late, early, next, settled) == expected);
  REQUIRE(settled);
  CHECK(early.refresh_late == 2u);  // both refreshes before the release, taken by this thread
  CHECK(early.refresh_on_worker == 0u);
  CHECK(next.refresh_late == 2u);       // the one after it was in hand at its tick ...
  CHECK(next.refresh_on_worker == 1u);  // ... and the worker's
  CHECK(late.refresh_late >= 2u);
  CHECK(late.refresh_started == here.refresh_started);
  MESSAGE("late " << late.refresh_late << ", on the worker " << late.refresh_on_worker << " of "
                  << late.refresh_started);
}

TEST_CASE("world refresh: 2,400 ticks with a worker allocate nothing on the tick's thread") {
  // A walker, so every refresh in the window is gathered, scheduled, computed and applied (a still
  // listener's would all be skipped, which holds the skip path only). The first half waits for
  // each result before its tick (the worker's path, by construction); the second ticks back to
  // back (whatever the race gives: the worker's result, or one this thread takes or waits for).
  auto jobs = make_jobs();
  Session s(world(), jobs.get());
  s.tick(60);
  const WorldStats before_stats = s.stage.world_stats();
  const u64 before = mem::allocations_on_thread();
  bool settled = true;
  for (u32 t = 0; t < 1200; ++t) {
    s.tick(1);
    settled = settle(s.stage) && settled;
  }
  s.tick(1200);
  const u64 allocations = mem::allocations_on_thread() - before;
  const WorldStats& after = s.stage.world_stats();
  CHECK(settled);
  CHECK(allocations == 0u);
  // Ticks 60 to 2,459 hold the gathers at the multiples of 7 from 63 to 2,457: 343, each started
  // (the listener moves every tick), and the 342 gathered from 63 to 2,450 applied in the window.
  const u64 started = after.refresh_started - before_stats.refresh_started;
  CHECK(started == 343u);
  CHECK(after.refresh_skipped == before_stats.refresh_skipped);
  const u64 applied = (after.refresh_on_worker - before_stats.refresh_on_worker) +
                      (after.refresh_late - before_stats.refresh_late);
  CHECK(applied >= 342u);
  // The first half's 171 (gathered at 63 to 1,253, applied by tick 1,259) were the worker's.
  CHECK(after.refresh_on_worker - before_stats.refresh_on_worker >= 171u);
  MESSAGE(started << " refreshes started in the window, "
                  << after.refresh_on_worker - before_stats.refresh_on_worker << " on the worker, "
                  << after.refresh_late - before_stats.refresh_late << " late");
}

TEST_CASE("surf join: neighbouring records become lines and keep their power") {
  // A straight shore of 40 records of 16 m: lines of the 64 m squares they fall in, the power W' L
  // summed the same to a part in 10^6, and a record alone in its square kept as it is.
  const std::vector<Surf> records = shore(40, -20.0, 900.0);
  Vector<Surf> lines;
  const u32 n = join_surf(records.data(), static_cast<u32>(records.size()), lines);
  CHECK(n == lines.size());
  CHECK(n < records.size() / 3u);
  f64 before = 0.0, after = 0.0, length = 0.0;
  for (const Surf& s : records)
    before += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m);
  for (const Surf& s : lines) {
    after += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m);
    length += static_cast<f64>(s.length_m);
    CHECK(s.period_s == 8.0f);
    CHECK(s.arrival_s == doctest::Approx(3.0).epsilon(1e-5));
  }
  CHECK(after == doctest::Approx(before).epsilon(1e-6));
  CHECK(length == doctest::Approx(640.0).epsilon(1e-6));
  MESSAGE(records.size() << " records of surf joined into " << n << " lines");
  // Crests half a period apart do not share a line, nor do plunging and surging breakers.
  std::vector<Surf> mixed = shore(4, -20.0, 900.0);
  for (u32 i = 0; i < 4; ++i)  // all four in one 64 m square
    mixed[i].at.x = k_far + 8.0 + 16.0 * i;
  mixed[1].arrival_s = 7.0f;
  mixed[2].surf_similarity = 2.5f;
  Vector<Surf> apart;
  CHECK(join_surf(mixed.data(), static_cast<u32>(mixed.size()), apart) == 3u);
  // One alone is kept, bit for bit.
  Vector<Surf> one;
  CHECK(join_surf(records.data(), 1u, one) == 1u);
  CHECK(std::memcmp(&one[0], &records[0], sizeof(Surf)) == 0);
  // The join's time at attach (L9 of S122's review): 4,000 records, about the staging's sea's
  // 3,920, timed and reported, never checked (a count holds a promise; a clock is the machine's).
  const std::vector<Surf> sea = shore(4000, -20.0, 900.0);
  Vector<Surf> sea_lines;
  const i64 t0 = time::monotonic_ns();
  const u32 sea_n = join_surf(sea.data(), static_cast<u32>(sea.size()), sea_lines);
  const f64 ms = static_cast<f64>(time::monotonic_ns() - t0) * 1e-6;
  CHECK(sea_n == sea_lines.size());
  MESSAGE(sea.size() << " records joined into " << sea_n << " lines in " << ms << " ms");
}

TEST_CASE("surf join: the joined shore is heard at the records' level, by the line's law") {
  // Spreading alone (the path off) and the surf in the beds at its mean (no voice of its own): a
  // straight shore's lines are its records end to end, and a line's W' angle / (2 pi r) is additive
  // over collinear pieces, so the level heard is the same near and far (to the f32 rounding of W').
  // With the path, a line's terms are taken at its nearest point, so a joined line is heard a
  // little louder than its pieces (their far ends cross more air and ground); within 0.5 dB at
  // the near and the far places here.
  const Tunable voices("audio.world.surf", "0");
  for (const bool path : {false, true}) {
    const Tunable p("audio.world.path", path ? "true" : "false");
    for (const f64 off : {5.0, 60.0, 400.0}) {
      World a;
      a.surf = shore(40, -off, 900.0);
      World b;
      Vector<Surf> lines;
      join_surf(a.surf.data(), static_cast<u32>(a.surf.size()), lines);
      for (const Surf& s : lines)
        b.surf.push_back(s);
      Session records(std::move(a), nullptr);
      Session joined(std::move(b), nullptr);
      records.walk = false;
      joined.walk = false;
      records.tick(10);
      joined.tick(10);
      const f64 r = records.water_db();
      const f64 j = joined.water_db();
      REQUIRE(r > -999.0);
      if (!path) {
        CHECK(std::fabs(j - r) < 0.01);
      } else {
        CHECK(j - r >= -0.01);
        CHECK(j - r < 0.5);
      }
      CHECK(joined.stage.world_stats().surf_seen < records.stage.world_stats().surf_seen);
      MESSAGE(std::string(path ? "path on" : "path off")
              << ", the shore " << off << " m off: records " << r << " dB SPL, joined " << j << " ("
              << records.stage.world_stats().surf_seen << " to "
              << joined.stage.world_stats().surf_seen << ")");
    }
  }
}

TEST_CASE("surf join: a finite line falls 3 dB a doubling near it and 6 far, turning at L / pi") {
  // The law the stage must take for a line (the finite incoherent line source, W' angle / (2 pi
  // r)), broadside of a 128 m line from its middle: near (r << L) the angle is pi and the level
  // falls as 10 log r; far (r >> L) the angle is L / r and it falls as 20 log r; the two asymptotes
  // cross at r = L / pi, where the line is 1.95 dB under the near one.
  const f64 len = 128.0;
  const auto level = [len](f64 r) {
    const f64 angle = 2.0 * std::atan(0.5 * len / r);
    return 10.0 * std::log10(angle / (2.0 * k_line_pi * r));
  };
  const f64 turn = len / k_line_pi;
  const auto near_asymptote = [](f64 r) {
    return 10.0 * std::log10(k_line_pi / (2.0 * k_line_pi * r));
  };
  CHECK(near_asymptote(turn) - level(turn) == doctest::Approx(1.95).epsilon(0.01));
  // The stage held to it (L4 of S122's review: the law alone held nothing the stage does): one
  // line of 128 m at the ears' height (so its perpendicular distance is the horizontal one), heard
  // through the beds at its mean (no surf voice of its own), the path off (spreading alone), the
  // reaches past 8 km; the level the beds carry, at each distance, less the law's, is one constant.
  const Tunable voices("audio.world.surf", "0");
  const Tunable path("audio.world.path", "false");
  const Tunable reach("audio.world.reach_m", "20000");
  const Tunable water_reach("audio.world.water_reach_m", "20000");
  const auto heard = [len](f64 r) {
    World w;
    Surf s;
    s.at = WorldPos{k_far, 1.7, k_far - r};
    s.along = Vec2{1.0f, 0.0f};
    s.length_m = static_cast<f32>(len);
    s.power_w_m = 9000.0f;
    s.height_m = 1.0f;
    s.surf_similarity = 0.6f;
    s.period_s = 8.0f;
    s.arrival_s = 3.0f;
    w.surf.push_back(s);
    Session session(std::move(w), nullptr);
    session.walk = false;
    session.tick(10);
    CHECK(session.stage.world_stats().surf_seen == 1u);
    CHECK(session.stage.world_stats().held_db == 0.0f);  // under the world's ceiling
    return session.water_db();
  };
  const f64 at2 = heard(2.0), at4 = heard(4.0), at_turn = heard(turn);
  const f64 at4k = heard(4000.0), at8k = heard(8000.0);
  REQUIRE(at8k > -999.0);
  // Within 0.01 dB: the levels are f32s of about 80 dB, and the beds' arithmetic is the stage's.
  const f64 offset = at2 - level(2.0);
  CHECK(std::fabs(at4 - level(4.0) - offset) < 0.01);
  CHECK(std::fabs(at_turn - level(turn) - offset) < 0.01);
  CHECK(std::fabs(at4k - level(4000.0) - offset) < 0.01);
  CHECK(std::fabs(at8k - level(8000.0) - offset) < 0.01);
  // The three claims, in the stage's own levels: 3 dB a doubling near (3.10 for 128 m at 2 and
  // 4 m, the angle already short of pi), 6.02 far, and 1.95 dB under the near asymptote (in the
  // stage's units, through the offset found at 2 m) at the turn.
  CHECK(std::fabs((at2 - at4) - (level(2.0) - level(4.0))) < 0.01);
  CHECK(std::fabs((at4k - at8k) - 6.02) < 0.01);
  const f64 stage_near_at_turn = near_asymptote(turn) + offset;
  CHECK(std::fabs((stage_near_at_turn - at_turn) - 1.95) < 0.02);
  MESSAGE("a 128 m line heard at 2, 4, " << turn << ", 4000 and 8000 m: " << at2 << ", " << at4
                                         << ", " << at_turn << ", " << at4k << ", " << at8k
                                         << " dB SPL");
}

// ---- one line a shore stretch (S128; world_sound.md, "One line a shore stretch") ---------------

namespace {

// A surf zone along +x: `rows` rows of `n` records of `step` metres, `step` apart both ways, the
// first row `z` ahead (-z) of the listener and each next one farther, its crests arriving a second
// (an eighth of the 8 s period) after the row's before it.
std::vector<Surf> zone(u32 rows, u32 n, f64 step, f64 z) {
  std::vector<Surf> out;
  for (u32 k = 0; k < rows; ++k) {
    for (u32 i = 0; i < n; ++i) {
      Surf s;
      s.at = WorldPos{k_far + step * (static_cast<f64>(i) + 0.5 - 0.5 * static_cast<f64>(n)), 0.0,
                      k_far - z - step * static_cast<f64>(k)};
      s.along = Vec2{1.0f, 0.0f};
      s.length_m = static_cast<f32>(step);
      s.power_w_m = 900.0f;
      s.height_m = 1.0f;
      s.surf_similarity = 0.6f;
      s.period_s = 8.0f;
      s.arrival_s = 3.0f + static_cast<f32>(k);
      out.push_back(s);
    }
  }
  return out;
}

std::vector<Surf> joined_surf(const std::vector<Surf>& records, bool stretch) {
  const Tunable t("audio.world.surf_stretch", stretch ? "true" : "false");
  Vector<Surf> lines;
  const u32 n = join_surf(records.data(), static_cast<u32>(records.size()), lines);
  CHECK(n == lines.size());
  std::vector<Surf> out;
  for (const Surf& s : lines)
    out.push_back(s);
  return out;
}

bool same_bytes(const std::vector<Surf>& a, const std::vector<Surf>& b) {  // no padding: 64 bytes
  return a.size() == b.size() &&
         (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(Surf)) == 0);
}

}  // namespace

TEST_CASE("surf stretch: off, which is the default, the join is S122's") {
  // Fails if the default is turned on, if the switch reaches the off path, or if a line of the off
  // path carries a spread or a depth (either would move what `cost_surf` and `tick_water` answer).
  const std::vector<Surf> records = zone(4, 40, 16.0, 20.0);
  Vector<Surf> plain;
  join_surf(records.data(), static_cast<u32>(records.size()), plain);  // the tunable not touched
  const std::vector<Surf> off = joined_surf(records, false);
  REQUIRE(plain.size() == off.size());
  CHECK(std::memcmp(plain.data(), off.data(), off.size() * sizeof(Surf)) == 0);
  // 640 m over ten 64 m squares, four rows whose crests fall in four eighths: a line each.
  REQUIRE(off.size() == 40u);
  for (const Surf& s : off) {
    CHECK(s.length_m == 64.0f);
    CHECK(s.power_w_m == doctest::Approx(900.0).epsilon(1e-6));
    CHECK(s.phase_spread == 0.0f);
    CHECK(s.across_m == 0.0f);
  }
  // The squares' order, by x then z: the first is the farthest row's, 68 m off, arriving at 6 s.
  CHECK(off[0].at.x == doctest::Approx(k_far - 288.0).epsilon(1e-12));
  CHECK(off[0].at.z == doctest::Approx(k_far - 68.0).epsilon(1e-12));
  CHECK(off[0].arrival_s == doctest::Approx(6.0).epsilon(1e-5));
}

TEST_CASE("surf stretch: a straight shore is one line a 128 m of it, whatever the zone's depth") {
  // Fails if the crests' phases or the 64 m squares still split the zone, or if the cap moves.
  for (const u32 rows : {1u, 2u, 4u, 8u}) {
    const std::vector<Surf> lines = joined_surf(zone(rows, 40, 16.0, 20.0), true);
    REQUIRE(lines.size() == 5u);  // 640 m
    for (const Surf& s : lines) {
      CHECK(s.length_m == doctest::Approx(128.0).epsilon(1e-6));
      CHECK(s.power_w_m == doctest::Approx(900.0 * rows).epsilon(1e-6));
      // The rows' root mean square about their middle: 16 sqrt((rows^2 - 1) / 12).
      CHECK(static_cast<f64>(s.across_m) ==
            doctest::Approx(16.0 * std::sqrt((rows * rows - 1.0) / 12.0)).epsilon(1e-5));
      CHECK(s.at.z == doctest::Approx(k_far - 20.0 - 8.0 * (rows - 1.0)).epsilon(1e-12));
    }
  }
  // Twelve rows are 176 m deep between the first and the last: over the 128 m a line stands for,
  // so the zone is two lines deep (nine rows and three).
  CHECK(joined_surf(zone(12, 8, 16.0, 20.0), true).size() == 2u);
}

TEST_CASE("surf stretch: a shore splits where it turns and where it is broken, and nowhere else") {
  // Fails if the direction is held to the neighbour's and not to the stretch's first (a shore could
  // then turn right round in one line), or if a hole of two records is bridged.
  const auto bent = [](f64 degrees) {
    const f64 a = degrees * k_line_pi / 180.0;
    std::vector<Surf> out = zone(1, 8, 16.0, 20.0);  // from x = -64 to 64, turned past its middle
    for (u32 i = 4; i < 8; ++i) {
      const f64 d = 16.0 * (static_cast<f64>(i) - 3.5);
      out[i].at.x = k_far + d * std::cos(a);
      out[i].at.z = k_far - 20.0 + d * std::sin(a);
      out[i].along = Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))};
    }
    return out;
  };
  CHECK(joined_surf(bent(0.0), true).size() == 1u);
  CHECK(joined_surf(bent(15.0), true).size() == 1u);
  CHECK(joined_surf(bent(30.0), true).size() == 2u);
  CHECK(joined_surf(bent(90.0), true).size() == 2u);
  // A bay turning 10 degrees a record, 70 in all: no neighbour is past 22.5, but the fourth is 30
  // from the first, so the lines are three, three and two records.
  std::vector<Surf> bay = zone(1, 8, 16.0, 20.0);
  for (u32 i = 0; i < 8; ++i) {
    const f64 a = 10.0 * static_cast<f64>(i) * k_line_pi / 180.0;
    bay[i].along = Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))};
    if (i == 7) break;
    bay[i + 1].at.x = bay[i].at.x + 16.0 * std::cos(a);
    bay[i + 1].at.z = bay[i].at.z + 16.0 * std::sin(a);
  }
  CHECK(joined_surf(bay, true).size() == 3u);
  // The same shore written the other way round is the same shore: a direction has no sign.
  std::vector<Surf> turned = bent(0.0);
  for (u32 i = 0; i < 8; i += 2)
    turned[i].along = Vec2{-1.0f, 0.0f};
  CHECK(joined_surf(turned, true).size() == 1u);
  // One record missing leaves its neighbours 32 m apart, and the shore whole; two, 48 m, and split.
  std::vector<Surf> one = zone(1, 8, 16.0, 20.0);
  one.erase(one.begin() + 3);
  CHECK(joined_surf(one, true).size() == 1u);
  std::vector<Surf> two = zone(1, 8, 16.0, 20.0);
  two.erase(two.begin() + 3, two.begin() + 5);
  CHECK(joined_surf(two, true).size() == 2u);
  // Another train (a period of its own) is another line.
  std::vector<Surf> trains = zone(1, 8, 16.0, 20.0);
  for (u32 i = 0; i < 8; i += 2)
    trains[i].period_s = 9.0f;
  CHECK(joined_surf(trains, true).size() == 2u);
}

TEST_CASE("surf stretch: the line carries the power its records are heard with") {
  // A plunging and a surging breaker share a line, and a surging one gives a quarter: the power
  // times the line's own share is the records' (fails if the share is taken twice or not at all).
  std::vector<Surf> records = zone(2, 8, 16.0, 20.0);
  const auto heard = [](const std::vector<Surf>& v) {
    f64 p = 0.0;
    for (const Surf& s : v)
      p += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m) *
           (s.surf_similarity > 2.0f ? 0.25 : 1.0);
    return p;
  };
  for (const f32 xi : {2.5f, 40.0f}) {  // the line's own mean falls on either side of 2
    for (u32 i = 0; i < 16; i += 2)
      records[i].surf_similarity = xi;
    const std::vector<Surf> line = joined_surf(records, true);
    REQUIRE(line.size() == 1u);
    CHECK((line[0].surf_similarity > 2.0f) == (xi > 10.0f));
    CHECK(heard(line) == doctest::Approx(heard(records)).epsilon(1e-6));
  }
  // What sounds nothing is no line: no power, no period, a place that is not a number.
  std::vector<Surf> silent = zone(1, 3, 16.0, 20.0);
  silent[0].power_w_m = 0.0f;
  silent[1].period_s = 0.0f;
  silent[2].at.x = std::nan("");
  CHECK(joined_surf(silent, true).empty());
}

TEST_CASE("surf stretch: the lines are the same bytes whatever order the records come in") {
  // Fails if anything but the records' values orders the seeds, the chain or the sums.
  std::vector<Surf> records = zone(5, 23, 16.0, 20.0);
  for (u32 i = 0; i < records.size(); ++i) {  // no two alike, and no sum exact
    records[i].power_w_m += 0.37f * static_cast<f32>(i % 11u);
    records[i].at.x += 0.13 * static_cast<f64>(i % 7u);
    records[i].at.z += 0.29 * static_cast<f64>(i % 5u);
    records[i].arrival_s += 0.11f * static_cast<f32>(i % 13u);
    records[i].along = Vec2{0.995f, i % 2u == 0u ? 0.0998f : -0.0998f};
  }
  records.push_back(records[17]);  // and one sent twice
  const std::vector<Surf> want = joined_surf(records, true);
  REQUIRE(want.size() > 1u);
  REQUIRE(want.size() < records.size() / 4u);
  u32 rng = 128u;
  for (u32 round = 0; round < 8; ++round) {
    for (u32 i = static_cast<u32>(records.size()) - 1u; i > 0; --i) {
      rng = rng * 1664525u + 1013904223u;
      std::swap(records[i], records[(rng >> 8) % (i + 1u)]);
    }
    CHECK(same_bytes(joined_surf(records, true), want));
  }
}

TEST_CASE("surf stretch: 200 m of shore is heard at its records' level at 10, 100 and 1,000 m") {
  // Spreading alone, the surf in the beds at its mean, 16 records of 12.5 m a row, the listener
  // `off` in front of the nearest row. One row is its records end to end and two rows are the two
  // lines the depth is costed as, so both are exact; four are 0.30 dB under at 10 m and 0.0013 at
  // 100 (the arithmetic is on the page). Without the depth (`across_m` never read) four rows are
  // 1.68 dB under at 10 m and the case fails.
  const Tunable voices("audio.world.surf", "0");
  const Tunable path("audio.world.path", "false");
  const Tunable reach("audio.world.water_reach_m", "2000");
  for (const u32 rows : {1u, 2u, 4u}) {
    for (const f64 off : {10.0, 100.0, 1000.0}) {
      World a;
      a.surf = zone(rows, 16, 12.5, off);
      World b;
      b.surf = joined_surf(a.surf, true);
      CHECK(b.surf.size() == 2u);  // 125 m and 75 m
      Session records(std::move(a), nullptr);
      Session joined(std::move(b), nullptr);
      records.walk = false;
      joined.walk = false;
      records.tick(10);
      joined.tick(10);
      REQUIRE(records.water_db() > -999.0);
      CHECK(records.stage.world_stats().held_db == 0.0f);
      CHECK(records.stage.world_stats().surf_seen == 16u * rows);
      CHECK(joined.stage.world_stats().surf_seen == 2u);
      const f64 moved = joined.water_db() - records.water_db();
      const f64 allowed = rows == 4u && off < 50.0 ? 0.35 : 0.02;
      CHECK(std::fabs(moved) < allowed);
      MESSAGE(rows << " rows, " << off << " m off: " << records.water_db() << " dB SPL, joined "
                   << moved << " dB from it");
    }
  }
}

TEST_CASE("surf stretch: the deeper the zone, the less the line pulses, and its mean is kept") {
  // Rows an eighth of the period apart: the spread is the even one with the arrivals' resultant,
  // R = sin(n pi / 8) / (n sin(pi / 8)), and the voice's swing over a period falls with it to
  // nothing where the zone holds a whole period of crests. Fails if the line carries one crest's
  // envelope (its swing would not move), or if the envelope's window is not divided by its width.
  struct Row {
    u32 rows;
    f64 spread;
    f64 swing_db;
  };
  // The spreads and the swings are the model's own arithmetic (world_sound.md), not a measurement.
  constexpr Row k_table[] = {
      {2, 0.21765, 12.99}, {4, 0.48683, 8.47}, {6, 0.74416, 4.15}, {8, 1.0, 0.0}};
  const Tunable path("audio.world.path", "false");
  const std::vector<Surf> crest = joined_surf(zone(1, 8, 16.0, 40.0), true);
  REQUIRE(crest.size() == 1u);
  CHECK(crest[0].phase_spread == 0.0f);  // one row is one crest
  f64 last = 1e9;
  for (const Row& row : k_table) {
    World w;
    w.surf = joined_surf(zone(row.rows, 8, 16.0, 40.0), true);
    REQUIRE(w.surf.size() == 1u);
    CHECK(static_cast<f64>(w.surf[0].phase_spread) == doctest::Approx(row.spread).epsilon(1e-3));
    World same = w;
    Session s(std::move(w), nullptr);
    s.walk = false;
    s.tick(10);
    f64 least = 1e9, most = -1e9, power = 0.0;
    for (u32 i = 0; i < 480; ++i) {  // one period of 8 s at 60 ticks a second
      s.tick();
      f64 level = -1000.0;
      for (u32 v = 0; v < s.stage.world_voice_count(); ++v) {
        const WorldVoiceInfo info = s.stage.world_voice(v);
        if (info.kind == WorldVoiceKind::Surf && info.level_db > -999.0f)
          level = std::max(level, static_cast<f64>(info.level_db));
      }
      least = std::min(least, level);
      most = std::max(most, level);
      power += std::pow(10.0, level / 10.0) / 480.0;
    }
    REQUIRE(least > -999.0);
    CHECK(std::fabs((most - least) - row.swing_db) < 0.2);
    CHECK(most - least < last);
    last = most - least;
    // The mean over the period is the level the beds carry the same line at.
    const Tunable voices("audio.world.surf", "0");
    Session bed(std::move(same), nullptr);
    bed.walk = false;
    bed.tick(10);
    CHECK(std::fabs(10.0 * std::log10(power) - bed.water_db()) < 0.05);
    MESSAGE(row.rows << " rows: spread " << row.spread << ", " << most - least << " dB of swing");
  }
}

namespace {

// What a host sends a listener of these records (`emit_surf` over the lines and their rows).
std::vector<Surf> sent_surf(const std::vector<Surf>& records, bool stretch, const WorldPos& ears) {
  const Tunable t("audio.world.surf_stretch", stretch ? "true" : "false");
  Vector<SurfLine> lines;
  Vector<Surf> rows;
  join_surf(records.data(), static_cast<u32>(records.size()), lines, rows);
  std::vector<Surf> out;
  const SurfSink sink{&out, [](void* user, const Surf& s) noexcept {
                        static_cast<std::vector<Surf>*>(user)->push_back(s);
                      }};
  for (const SurfLine& l : lines)
    emit_surf(l, rows, ears, 800.0, world_surf_near_m(), sink);
  return out;
}

// The surf's level over one 8 s period, its loudest less its quietest and its mean, dB.
struct Pulse {
  f64 swing_db = 0.0;
  f64 mean_db = 0.0;
};
Pulse pulse_of(const std::vector<Surf>& surf) {
  World w;
  w.surf = surf;
  Session s(std::move(w), nullptr);
  s.walk = false;
  s.tick(10);
  f64 least = 1e9, most = -1e9, power = 0.0;
  for (u32 i = 0; i < 480; ++i) {
    s.tick();
    const f64 level = s.water_db();
    least = std::min(least, level);
    most = std::max(most, level);
    power += std::pow(10.0, level / 10.0) / 480.0;
  }
  REQUIRE(least > -999.0);
  return Pulse{most - least, 10.0 * std::log10(power)};
}

}  // namespace

TEST_CASE("surf stretch: near the water the rows are sent, past it the line") {
  // Fails if the rows are never sent (a listener at the water hears a steady hiss), if they are
  // sent at any distance (nothing is saved), or if the off form sends anything but S122's lines.
  const WorldPos ears{k_far, 1.7, k_far};
  // One stretch, eight rows deep: its zone's edge is taken 7.5 m nearer than the first row (sqrt(3)
  // of the root mean square, 63.5 m, against the 56 m to the row), so the band of 140 to 180 m runs
  // from 147.5 to 187.5 off, and both are sent in it, their power still the records'.
  for (const f64 off : {5.0, 50.0, 145.0, 150.0, 165.0, 185.0, 190.0, 500.0}) {
    const std::vector<Surf> records = zone(8, 8, 16.0, off);
    const std::vector<Surf> squares = joined_surf(records, false);
    REQUIRE(squares.size() == 16u);  // two 64 m squares of eight rows
    CHECK(same_bytes(sent_surf(records, false, ears), squares));
    const std::vector<Surf> sent = sent_surf(records, true, ears);
    REQUIRE(sent.size() == (off < 147.5 ? 16u : (off < 187.5 ? 17u : 1u)));
    f64 power = 0.0;
    u32 joined = 0;
    for (const Surf& s : sent) {
      power += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m);
      joined += s.across_m > 0.0f ? 1u : 0u;
    }
    CHECK(joined == (off < 147.5 ? 0u : 1u));
    CHECK(power == doctest::Approx(900.0 * 16.0 * 64.0).epsilon(1e-6));
  }
  // The rows are S122's lines of each stretch's own records, so where a stretch's end cuts a 64 m
  // square its rows are cut there too: 256 m of shore begun mid-square is five squares of eight
  // rows, and two stretches of three.
  std::vector<Surf> shifted = zone(8, 16, 16.0, 10.0);
  for (Surf& s : shifted)
    s.at.x += 32.0;
  CHECK(sent_surf(shifted, false, ears).size() == 40u);
  const std::vector<Surf> cut = sent_surf(shifted, true, ears);
  CHECK(cut.size() == 48u);
  f64 whole = 0.0;
  for (const Surf& s : cut)
    whole += static_cast<f64>(s.power_w_m) * static_cast<f64>(s.length_m);
  CHECK(whole == doctest::Approx(900.0 * 16.0 * 128.0).epsilon(1e-6));
  // One row is one crest on one line: nothing to keep apart, so the lines are sent at the water.
  CHECK(sent_surf(zone(1, 40, 16.0, 5.0), true, ears).size() == 5u);
  // Out of reach neither is sent.
  CHECK(sent_surf(zone(8, 8, 16.0, 900.0), true, ears).empty());
}

TEST_CASE("surf stretch: a listener at the water hears each row break as before the join") {
  // 640 m of shore, eight rows an eighth of the period apart: the zone whose line is steady. At
  // 10 m S122's lines swing 6.3 dB over a period by the page's sum, and what is sent near the water
  // must swing with them. At 250 m the line is sent, which takes the 1.0 dB left. Fails if the rows
  // are not sent at 10 m (the swing is then 0 and the level 1.1 dB under).
  const Tunable path("audio.world.path", "false");
  const WorldPos ears{k_far, 1.7, k_far};
  const std::vector<Surf> shallows = zone(8, 40, 16.0, 10.0);
  const Pulse before = pulse_of(sent_surf(shallows, false, ears));
  const Pulse after = pulse_of(sent_surf(shallows, true, ears));
  CHECK(before.swing_db > 5.0);
  CHECK(std::fabs(after.swing_db - before.swing_db) < 0.2);
  CHECK(std::fabs(after.mean_db - before.mean_db) < 0.05);
  const std::vector<Surf> offshore = zone(8, 40, 16.0, 250.0);
  const std::vector<Surf> line = sent_surf(offshore, true, ears);
  CHECK(line.size() == 5u);
  const Pulse far_before = pulse_of(sent_surf(offshore, false, ears));
  const Pulse far_after = pulse_of(line);
  CHECK(far_before.swing_db - far_after.swing_db < 1.2);
  CHECK(std::fabs(far_after.mean_db - far_before.mean_db) < 0.05);
  MESSAGE("swing at 10 m " << before.swing_db << " dB, on " << after.swing_db << "; at 250 m "
                           << far_before.swing_db << ", on " << far_after.swing_db);
}

TEST_CASE("surf stretch: a far line does not take the voice of the wave in front") {
  // 1,664 m of shore, eight rows deep, 100 m off: the near stretches' rows are sent, and past them
  // lines that each hold sixteen rows' power and are steady. The three voices must still go to the
  // near rows, as before the join. Fails if a line is ranked by its whole power (`s.total` without
  // `s.rank`): all three voices are then far lines and the swing is 0.
  const Tunable path("audio.world.path", "false");
  const WorldPos ears{k_far, 1.7, k_far};
  const std::vector<Surf> records = zone(8, 104, 16.0, 100.0);
  const std::vector<Surf> sent = sent_surf(records, true, ears);
  u32 joined = 0;
  for (const Surf& s : sent)
    joined += s.across_m > 0.0f ? 1u : 0u;
  CHECK(joined > 3u);  // enough lines to fill the voices
  const Pulse before = pulse_of(sent_surf(records, false, ears));
  const Pulse after = pulse_of(sent);
  CHECK(before.swing_db > 0.9);  // 1.1 to 1.2 by the page's sum
  CHECK(std::fabs(after.swing_db - before.swing_db) < 0.1);
  MESSAGE("swing at 100 m " << before.swing_db << " dB, on " << after.swing_db);
}

TEST_CASE("surf stretch: walking away from the rows into the line, the level does not jump") {
  // A lone 128 m stretch four rows deep, walked from 130 to 230 m with the water's clock stopped at
  // sixteen moments of the wave, so the level moves only with the walk and with what is voiced. By
  // the page's sum the worst step is 0.7 dB. Fails if the rows are swapped for the line at once
  // (3.9 dB), or if the line ranks as one row through the band (3.7 dB, as it takes the voices
  // only when it is nearly all there is).
  const Tunable path("audio.world.path", "false");
  Vector<SurfLine> lines;
  Vector<Surf> rows;
  {
    const Tunable form("audio.world.surf_stretch", "true");
    const std::vector<Surf> records = zone(4, 8, 16.0, 130.0);
    join_surf(records.data(), static_cast<u32>(records.size()), lines, rows);
  }
  REQUIRE(lines.size() == 1u);
  REQUIRE(rows.size() == 8u);
  f64 worst = 0.0;
  for (u32 moment = 0; moment < 16; ++moment) {
    World w;
    w.lines = &lines;
    w.rows = &rows;
    Session s(std::move(w), nullptr);
    s.walk = false;
    s.clock = false;
    s.frame.world_time_s = 1000.25 + 0.5 * static_cast<f64>(moment);
    s.tick(14);
    f64 last = s.water_db();
    REQUIRE(last > -999.0);
    for (u32 i = 0; i < 333; ++i) {
      s.ears.z += 0.3;  // the shore is ahead, along -z
      s.tick();
      const f64 level = s.water_db();
      worst = std::max(worst, std::fabs(level - last));
      last = level;
    }
  }
  CHECK(worst < 1.2);
  MESSAGE("the worst step walking out through the band: " << worst << " dB");
}

TEST_CASE("surf stretch: a deep line's cull bound is over what it delivers") {
  // The bound takes the nearer of the two lines the depth is costed as (`surf_bound_db` less
  // `across_m`): fails 3 m in front of a zone that breaks at its two edges, with next to nothing
  // between, if it takes the line in its middle (it is then about a fourteenth of what is heard).
  const Tunable voices("audio.world.surf", "0");
  const Tunable path("audio.world.path", "false");  // nothing taken back on the way
  const Tunable cull("audio.world.surf_cull", "false");
  for (const f64 off : {3.0, 30.0, 300.0}) {
    std::vector<Surf> records = zone(8, 1, 16.0, off);
    for (u32 k = 1; k < 7; ++k)
      records[k].power_w_m = 0.01f;
    World w;
    w.surf = joined_surf(records, true);
    REQUIRE(w.surf.size() == 1u);
    const Surf line = w.surf[0];
    Session s(std::move(w), nullptr);
    s.walk = false;
    s.tick(10);
    REQUIRE(s.water_db() > -999.0);
    CHECK(surf_bound_db(line, s.ears) >= s.water_db());
  }
}

TEST_CASE("world refresh: a reopened stage starts clean") {
  // L8 of S122's review: open, walk, close, open again. Over a different world (a shore and no
  // trees), the first refresh is started and its result is the new world's at its tick, never the
  // last session's result applied; over the same world at the same place, the first refresh is
  // started rather than skipped on the last session's hash.
  auto jobs = make_jobs();
  Session s(world(), jobs.get());
  s.tick(30);
  REQUIRE(s.stage.world_stats().crown_voices > 0u);
  World shore_only;
  shore_only.surf = shore(8, -40.0, 900.0);
  s.reopen(std::move(shore_only));
  s.tick(3);  // ticks 0 to 2: gathered at 0, nothing applied yet
  CHECK(s.stage.world_stats().refresh_started == 1u);
  CHECK(s.stage.world_stats().refresh_skipped == 0u);
  CHECK(s.stage.world_stats().crown_voices == 0u);
  CHECK(s.stage.world_stats().stream_voices == 0u);
  CHECK(s.stage.world_stats().surf_voices == 0u);
  REQUIRE(settle(s.stage));
  s.tick(1);  // tick 3: the new world's result
  CHECK(s.stage.world_stats().crown_voices == 0u);
  CHECK(s.stage.world_stats().stream_voices == 0u);
  CHECK(s.stage.world_stats().surf_voices > 0u);
  // The same world, the listener standing where it stood: not skipped.
  s.walk = false;
  s.tick(30);
  World again;
  again.surf = shore(8, -40.0, 900.0);
  s.reopen(std::move(again));
  s.tick(1);
  CHECK(s.stage.world_stats().refresh_started == 1u);
  CHECK(s.stage.world_stats().refresh_skipped == 0u);
}

TEST_CASE("world refresh: a stage stopped with a refresh in flight and opened again sounds") {
  // S127 (`open` starts a session clean) with S122's worker: the write fails at the stage's ninth
  // tick (60 / 8: gathers at ticks 1, 8, 15, each applied three on), while the eighth's refresh is
  // in flight, two ticks short of its apply (queued, on the worker, or written: whichever the race
  // gives), so the stop settles it
  // (`settle`: a queued one computed here, a running one waited for, a written one left).
  // The stage is closed and opened again over the same world with its job system kept: the first
  // refresh is started, its result applied at its tick, and frames are pulled again. Until S127
  // `stopped` outlived the session and the reopened stage ticked nothing.
  auto jobs = make_jobs();
  Session s(world(), jobs.get());
  s.tick(30);
  s.fail_write_at = 9;
  s.reopen(world());
  s.tick(12);
  REQUIRE(s.stage.world_refresh_settled());  // the stop settled the refresh in flight
  const JsonValue failed = s.stage.summary_json();
  const JsonValue* was_stopped = failed.find("stopped");
  REQUIRE(was_stopped != nullptr);
  REQUIRE(write_json(*was_stopped) == "true");
  CHECK(s.stage.stats().frames == 8u * 800u);  // ticks 1 to 8 pulled, 48,000 / 60 frames each
  s.fail_write_at = 0;
  s.reopen(world());
  CHECK(s.stage.stats().frames == 0u);
  s.tick(3);
  CHECK(s.stage.world_stats().refresh_started == 1u);
  REQUIRE(settle(s.stage));
  s.tick(1);
  CHECK(s.stage.world_stats().crown_voices > 0u);
  CHECK(s.stage.stats().frames == 4u * 800u);
  const JsonValue again = s.stage.summary_json();
  const JsonValue* stopped = again.find("stopped");
  REQUIRE(stopped != nullptr);
  CHECK(write_json(*stopped) == "false");
}

TEST_CASE("world refresh: past the cap the gather keeps exactly what the compute would keep") {
  // S127, the row's cap clause: with `audio.world.max_water` at 8 and 40 or so records sent, a
  // walker's 600 ticks rendered with the cap at the gather and without it (S122's snapshot, every
  // record copied and `compute` capping what it costs) are the same bytes, the same voices to the
  // last bit of their levels, and the same counts — so the gather kept the same sources in the
  // order `take_water` holds them, since the beds sum them in that order and a source out of place
  // moves a level's last bits. Once with the cap crossed in the flow table's visit, once in the
  // surf's; the capped run again with a worker; and the capped snapshot the smaller.
  const Tunable cap("audio.world.max_water", "8");
  for (const u32 streams : {24u, 4u}) {
    const auto run = [streams](bool gather_cap, jobs::JobSystem* jobs, WorldStats& stats,
                               std::vector<WorldVoiceInfo>& voices) {
      Session s(capped_water(streams), jobs, true, gather_cap);
      s.tick(600);
      stats = s.stage.world_stats();
      voices.clear();
      for (u32 i = 0; i < s.stage.world_voice_count(); ++i)
        voices.push_back(s.stage.world_voice(i));
      return s.stage.render_hash();
    };
    WorldStats ref{}, capped{};
    std::vector<WorldVoiceInfo> ref_voices, capped_voices;
    const u64 expected = run(false, nullptr, ref, ref_voices);
    CHECK(run(true, nullptr, capped, capped_voices) == expected);
    // The cap bites at the last refresh, and what it counted is what the compute counted.
    CHECK(ref.water_dropped > 0u);
    CHECK(capped.water_dropped == ref.water_dropped);
    CHECK(capped.surf_culled == ref.surf_culled);
    CHECK(capped.surf_culled == 2u);
    CHECK(capped.surf_seen == ref.surf_seen);
    CHECK(capped.stretches_seen == ref.stretches_seen);
    CHECK(capped.refresh_started == ref.refresh_started);
    CHECK(capped.refresh_skipped == ref.refresh_skipped);
    CHECK(capped.commands == ref.commands);
    CHECK(capped.stream_voices == ref.stream_voices);
    CHECK(capped.fall_voices == ref.fall_voices);
    CHECK(capped.surf_voices == ref.surf_voices);
    CHECK(capped.bubbles == ref.bubbles);
    CHECK(capped.surf_voices > 0u);
    CHECK(capped.snapshot_bytes < ref.snapshot_bytes);
    REQUIRE(capped_voices.size() == ref_voices.size());
    for (u32 i = 0; i < ref_voices.size(); ++i) {
      CHECK(capped_voices[i].kind == ref_voices[i].kind);
      CHECK(capped_voices[i].sounding == ref_voices[i].sounding);
      CHECK(capped_voices[i].level_db == ref_voices[i].level_db);
      CHECK(capped_voices[i].tone_hz == ref_voices[i].tone_hz);
    }
    auto jobs = make_jobs();
    WorldStats worker{};
    std::vector<WorldVoiceInfo> worker_voices;
    CHECK(run(true, jobs.get(), worker, worker_voices) == expected);
    CHECK(worker.water_dropped == ref.water_dropped);
    MESSAGE(streams << " streams: " << ref.stretches_seen << " stretches and "
                    << ref.surf_seen + ref.surf_culled << " surf records sent or culled, "
                    << ref.water_dropped << " dropped past the cap; the snapshot "
                    << capped.snapshot_bytes << " bytes capped against " << ref.snapshot_bytes);
  }
}

TEST_CASE("world refresh: past the cap a walker's ticks allocate nothing") {
  // S127: the capped snapshot's room is `open`'s (its slots and its heap reserved at `max_water`,
  // each table holding at most the slots of its kind), so a walk whose every gather crosses the
  // cap allocates nothing on the tick's thread, the compute's included (no job system: it runs at
  // the gather). Counted from the first tick, so the first gather to cross the cap is inside the
  // count: counted after a warm-up, the slots grow once at that gather and the case would pass
  // without `open`'s reserve.
  const Tunable cap("audio.world.max_water", "8");
  for (const u32 streams : {24u, 4u}) {
    Session s(capped_water(streams), nullptr);
    const u64 before = mem::allocations_on_thread();
    s.tick(1260);
    CHECK(mem::allocations_on_thread() - before == 0u);
    CHECK(s.stage.world_stats().water_dropped > 0u);
    CHECK(s.stage.world_stats().refresh_started > 100u);
  }
}
