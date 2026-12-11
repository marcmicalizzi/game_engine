#include <core/jobs/job_system.h>
#include <core/platform/thread.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::jobs;

namespace {

struct CounterJob {
  std::atomic<u32>* hits;
};

void hit(void* p) { static_cast<CounterJob*>(p)->hits->fetch_add(1, std::memory_order_relaxed); }

}  // namespace

TEST_CASE("JobSystem: starts and stops cleanly, repeatedly, and reports its layout") {
  for (int round = 0; round < 3; ++round) {
    JobSystem js;
    CHECK(js.worker_count(Pool::Performance) >= 1);
    CHECK(js.worker_count(Pool::Efficiency) >= 1);
    CHECK(js.total_worker_count() ==
          js.worker_count(Pool::Performance) + js.worker_count(Pool::Efficiency));
    if (round == 0) {
      MESSAGE("performance workers: " << js.worker_count(Pool::Performance)
                                      << ", efficiency workers: "
                                      << js.worker_count(Pool::Efficiency)
                                      << ", cache domains: " << js.topology().cache_domains.size());
    }
    for (u32 i = 0; i < js.worker_count(Pool::Performance); ++i) {
      const WorkerInfo& w = js.worker_info(Pool::Performance, i);
      CHECK(w.index == i);
      CHECK(w.pool == Pool::Performance);
    }
  }
  CHECK(JobSystem::current() == nullptr);
  CHECK(JobSystem::current_worker() == nullptr);
}

TEST_CASE("JobSystem: every scheduled job runs exactly once") {
  JobSystem js;
  for (Pool pool : {Pool::Performance, Pool::Efficiency}) {
    std::atomic<u32> hits{0};
    CounterJob ctx{&hits};
    constexpr u32 k_jobs = 20000;
    std::vector<Job> jobs(k_jobs, Job{hit, &ctx, nullptr});
    Counter counter;
    js.schedule(pool, std::span<const Job>(jobs.data(), jobs.size()), counter);
    js.wait(counter);
    CHECK(hits.load() == k_jobs);
    CHECK(counter.done());
  }
  const JobSystemStats s = js.stats();
  CHECK(s.jobs_executed == 40000);
}

TEST_CASE("JobSystem: single-job schedule with a manually managed counter") {
  JobSystem js;
  std::atomic<u32> hits{0};
  CounterJob ctx{&hits};
  Counter counter;
  for (int i = 0; i < 1000; ++i) {
    counter.add();
    js.schedule(Pool::Performance, Job{hit, &ctx, &counter});
  }
  js.wait(counter);
  CHECK(hits.load() == 1000);
}

TEST_CASE("JobSystem: parallel_for covers the range exactly once and runs on workers") {
  JobSystem js;
  constexpr u32 k_n = 1'000'003;
  std::vector<std::atomic<u8>> seen(k_n);
  std::atomic<u32> on_worker{0};
  std::atomic<u32> chunks{0};
  // The caller helps while it waits, and on a loaded machine it could run every chunk before a
  // worker was scheduled (T199: 4 runs in 10 at full load). `parallel_for` hands every chunk to the
  // pool before the caller helps, so a chunk the caller takes holds it until a worker has run one:
  // the workers are then the only threads that can take the rest, and a pool that never runs the
  // chunks it was handed fails by name after a minute instead of passing on the caller's work.
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  js.parallel_for(Pool::Performance, k_n, 4096, [&](u32 begin, u32 end) {
    chunks.fetch_add(1);
    if (JobSystem::current_worker() != nullptr) {
      on_worker.fetch_add(1);
    } else {
      while (on_worker.load() == 0 && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (u32 i = begin; i < end; ++i)
      seen[i].fetch_add(1);
  });
  for (u32 i = 0; i < k_n; ++i)
    REQUIRE(seen[i].load() == 1);
  CHECK(chunks.load() == (k_n + 4095) / 4096);
  // The main thread helps while waiting, so not every chunk is on a worker; at least one is.
  CHECK(on_worker.load() > 0);
}

TEST_CASE("JobSystem: parallel_for reduction") {
  JobSystem js;
  constexpr u32 k_n = 1 << 20;
  std::vector<u64> partial(js.worker_count(Pool::Performance) + 1, 0);
  std::atomic<u64> total{0};
  js.parallel_for(Pool::Performance, k_n, 1024, [&](u32 begin, u32 end) {
    u64 local = 0;
    for (u32 i = begin; i < end; ++i)
      local += i;
    total.fetch_add(local, std::memory_order_relaxed);
  });
  CHECK(total.load() == static_cast<u64>(k_n) * (k_n - 1) / 2);
}

TEST_CASE("JobSystem: nested scheduling from inside jobs, and waiting on a worker helps") {
  JobSystem js;
  struct Outer {
    JobSystem* js;
    std::atomic<u32>* hits;
  };
  std::atomic<u32> hits{0};
  Outer outer{&js, &hits};
  auto outer_fn = [](void* p) {
    auto* o = static_cast<Outer*>(p);
    CounterJob inner{o->hits};
    std::vector<Job> inner_jobs(64, Job{hit, &inner, nullptr});
    Counter inner_counter;
    o->js->schedule(Pool::Performance, std::span<const Job>(inner_jobs.data(), inner_jobs.size()),
                    inner_counter);
    o->js->wait(inner_counter);  // worker waits by running other jobs
    o->hits->fetch_add(1000);
  };
  std::vector<Job> outers(32, Job{outer_fn, &outer, nullptr});
  Counter counter;
  js.schedule(Pool::Performance, std::span<const Job>(outers.data(), outers.size()), counter);
  js.wait(counter);
  CHECK(hits.load() == 32 * 64 + 32 * 1000);
}

TEST_CASE("JobSystem: cross-pool scheduling works from workers and outside") {
  JobSystem js;
  struct Ctx {
    JobSystem* js;
    std::atomic<u32>* hits;
    Counter* counter;
    CounterJob inner;
  };
  std::atomic<u32> hits{0};
  Counter eff_counter;
  Ctx ctx{&js, &hits, &eff_counter, CounterJob{&hits}};
  auto perf_fn = [](void* p) {
    auto* c = static_cast<Ctx*>(p);
    // Performance jobs run on Performance workers or on the waiting main thread (null).
    const WorkerInfo* me = JobSystem::current_worker();
    CHECK((me == nullptr || me->pool == Pool::Performance));
    c->counter->add();
    c->js->schedule(Pool::Efficiency, Job{hit, &c->inner, c->counter});
  };
  std::vector<Job> perf_jobs(100, Job{perf_fn, &ctx, nullptr});
  Counter perf_counter;
  js.schedule(Pool::Performance, std::span<const Job>(perf_jobs.data(), perf_jobs.size()),
              perf_counter);
  js.wait(perf_counter);
  js.wait(eff_counter);
  CHECK(hits.load() == 100);
}

TEST_CASE("JobSystem: workers are pinned to distinct CPUs of the right class") {
  JobSystem js;
  const platform::Topology& t = js.topology();
  struct Probe {
    std::atomic<u32>* mismatches;
  };
  std::atomic<u32> mismatches{0};
  Probe probe{&mismatches};
  auto probe_fn = [](void* p) {
    auto* pr = static_cast<Probe*>(p);
    const WorkerInfo* me = JobSystem::current_worker();
    if (me == nullptr || me->cpu == platform::k_invalid_cpu) return;
    // Sample a few times; the OS may briefly run us elsewhere right after pinning.
    u16 cpu = platform::k_invalid_cpu;
    for (int i = 0; i < 64; ++i) {
      cpu = platform::current_cpu();
      if (cpu == me->cpu) break;
      platform::yield_thread();
    }
    if (cpu != me->cpu) pr->mismatches->fetch_add(1);
  };
  std::vector<Job> jobs(js.worker_count(Pool::Performance) * 8, Job{probe_fn, &probe, nullptr});
  Counter counter;
  js.schedule(Pool::Performance, std::span<const Job>(jobs.data(), jobs.size()), counter);
  js.wait(counter);
  CHECK(mismatches.load() == 0);

  // Performance workers sit on performance CPUs; distinct workers on distinct CPUs when possible.
  std::vector<u16> cpus;
  for (u32 i = 0; i < js.worker_count(Pool::Performance); ++i) {
    const WorkerInfo& w = js.worker_info(Pool::Performance, i);
    CHECK(t.performance_cpus.test(w.cpu));
    cpus.push_back(w.cpu);
  }
  std::sort(cpus.begin(), cpus.end());
  CHECK(std::adjacent_find(cpus.begin(), cpus.end()) == cpus.end());
  if (!t.efficiency_cpus.empty()) {
    for (u32 i = 0; i < js.worker_count(Pool::Efficiency); ++i) {
      CHECK(t.efficiency_cpus.test(js.worker_info(Pool::Efficiency, i).cpu));
    }
  }
}

TEST_CASE("JobSystem: stealing happens when one worker is flooded") {
  JobSystemConfig cfg;
  cfg.queue_capacity = 1 << 15;
  JobSystem js(cfg);
  if (js.worker_count(Pool::Performance) < 2) {
    MESSAGE("single performance worker; stealing not observable");
    return;
  }
  // A worker that schedules thousands of jobs onto its own deque forces others to steal.
  struct Flood {
    JobSystem* js;
    Counter* counter;
    CounterJob ctx;
  };
  std::atomic<u32> hits{0};
  Counter counter;
  Flood flood{&js, &counter, CounterJob{&hits}};
  auto flood_fn = [](void* p) {
    auto* f = static_cast<Flood*>(p);
    auto slow_hit = [](void* q) {
      auto* c = static_cast<CounterJob*>(q);
      volatile u32 spin = 0;
      for (u32 i = 0; i < 2000; ++i)
        spin = spin + i;
      c->hits->fetch_add(1);
    };
    for (int i = 0; i < 20000; ++i) {
      f->counter->add();
      f->js->schedule(Pool::Performance, Job{slow_hit, &f->ctx, f->counter});
    }
  };
  Counter flood_counter;
  const Job flood_job{flood_fn, &flood, nullptr};
  js.schedule(Pool::Performance, std::span<const Job>(&flood_job, 1), flood_counter);
  // Block without helping so the flood runs on a worker and lands in that worker's deque.
  flood_counter.wait_blocking();
  counter.wait_blocking();
  CHECK(hits.load() == 20000);
  const JobSystemStats s = js.stats();
  CHECK(s.steals_local + s.steals_remote > 0);
  MESSAGE("steals local=" << s.steals_local << " remote=" << s.steals_remote << " inbox="
                          << s.inbox_pops << " sleeps=" << s.sleeps << " inline=" << s.inline_runs);
}

TEST_CASE("JobSystem: idle workers sleep rather than spin forever") {
  JobSystem js;
  // Every worker goes to sleep at least once. How soon depends on the spin budget and on how
  // loaded the machine is, so poll for the condition rather than assume a fixed delay.
  JobSystemStats before = js.stats();
  for (int i = 0; i < 400 && before.sleeps < js.total_worker_count(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    before = js.stats();
  }
  CHECK(before.sleeps >= js.total_worker_count());
  // Wake them with work and confirm they come back.
  std::atomic<u32> hits{0};
  CounterJob ctx{&hits};
  std::vector<Job> jobs(256, Job{hit, &ctx, nullptr});
  Counter counter;
  js.schedule(Pool::Performance, std::span<const Job>(jobs.data(), jobs.size()), counter);
  js.wait(counter);
  CHECK(hits.load() == 256);
}

// stats() is read while the workers count (T186: the counters were plain integers, a race TSan
// reported). Each total only grows between reads, and once the wait returns it holds every job.
TEST_CASE("JobSystem: stats() may be read while workers run, and only grows") {
  JobSystemConfig config;
  config.performance_workers = 4;
  config.efficiency_workers = 1;
  JobSystem js(config);
  std::atomic<u32> hits{0};
  CounterJob ctx{&hits};
  constexpr u32 k_jobs = 20000;
  std::vector<Job> jobs(k_jobs, Job{hit, &ctx, nullptr});
  std::atomic<bool> stop{false};
  std::atomic<bool> grew_only{true};
  std::thread reader([&] {
    u64 last = 0;
    while (!stop.load(std::memory_order_acquire)) {
      const JobSystemStats s = js.stats();
      if (s.jobs_executed < last) grew_only.store(false, std::memory_order_relaxed);
      last = s.jobs_executed;
    }
  });
  Counter counter;
  js.schedule(Pool::Performance, std::span<const Job>(jobs.data(), jobs.size()), counter);
  js.wait(counter);
  const JobSystemStats after = js.stats();
  stop.store(true, std::memory_order_release);
  reader.join();
  CHECK(hits.load() == k_jobs);
  CHECK(after.jobs_executed == k_jobs);
  CHECK(grew_only.load());
}

// The outside thread's wait counts fruitless looks, not jobs (T254; jobs.md, "How an outside thread
// waits"). Its loop used to count every look towards 256, so after its 256th job it blocked with
// thousands of its group's still queued. The one worker is parked in a gate job until every job of
// the group has run, so the waiting thread is the only one that can take them: it runs them all,
// and the count it ran is a count, not a race. On the old rule it stops at 256 and blocks; the gate
// then gives up at its deadline, the worker runs the rest, and the case fails by the count. The
// deadline is only that bound: nothing is asserted about when anything happened.
TEST_CASE("JobSystem: an outside thread's wait runs its group's jobs until none is queued") {
  JobSystemConfig config;
  config.performance_workers = 1;
  config.efficiency_workers = 1;
  config.pin_threads = false;
  config.queue_capacity = 1 << 14;  // the whole group in the guest deque: no job runs inline
  JobSystem js(config);
  static constexpr u32 k_jobs = 10000;  // static: the captureless gate below reads it

  struct Gate {
    std::atomic<u32> ran{0};
    std::atomic<bool> started{false};
    std::atomic<bool> gave_up{false};
  } gate;
  const Job gate_job{[](void* p) {
                       auto* g = static_cast<Gate*>(p);
                       g->started.store(true, std::memory_order_release);
                       const auto until =
                           std::chrono::steady_clock::now() + std::chrono::seconds(20);
                       while (g->ran.load(std::memory_order_acquire) < k_jobs) {
                         if (std::chrono::steady_clock::now() >= until) {
                           g->gave_up.store(true, std::memory_order_relaxed);
                           return;
                         }
                         platform::pause_cpu();
                       }
                     },
                     &gate, nullptr};
  Counter gate_counter;
  js.schedule(Pool::Performance, std::span<const Job>(&gate_job, 1), gate_counter);
  // The worker has taken the gate before the group is queued: from here it runs nothing else
  // until the gate opens.
  while (!gate.started.load(std::memory_order_acquire))
    std::this_thread::yield();

  const Job job{[](void* p) {
                  static_cast<Gate*>(p)->ran.fetch_add(1, std::memory_order_release);
                },
                &gate, nullptr};
  std::vector<Job> jobs(k_jobs, job);
  const JobSystemStats before = js.stats();
  Counter counter;
  js.schedule(Pool::Performance, std::span<const Job>(jobs.data(), jobs.size()), counter);
  js.wait(counter);
  js.wait(gate_counter);
  const JobSystemStats after = js.stats();

  const u64 helped =
      (after.helper_runs - before.helper_runs) - (after.inline_runs - before.inline_runs);
  MESSAGE("the waiting thread ran " << helped << " of " << k_jobs << " jobs; the gate "
                                    << (gate.gave_up.load() ? "gave up" : "opened"));
  CHECK(gate.ran.load() == k_jobs);
  CHECK(after.inline_runs == before.inline_runs);
  CHECK(helped > 256);
}

// A counter on the waiter's stack, destroyed the moment it reads as done (T193): the last signal
// marks a notify in flight with its decrement, so done() waits for the notify to return, and
// remaining() never shows the mark. Thousands of short-lived counters, each waited by spinning
// and by blocking, and one added to again as it reaches zero.
TEST_CASE("Counter: done only after the last signal has finished with it") {
  JobSystem js;
  std::atomic<u32> hits{0};
  CounterJob ctx{&hits};
  for (u32 round = 0; round < 4000; ++round) {
    Counter counter;
    counter.add(2);
    js.schedule(Pool::Performance, Job{hit, &ctx, &counter});
    js.schedule(Pool::Performance, Job{hit, &ctx, &counter});
    if (round % 2 == 0) {
      while (!counter.done())
        platform::pause_cpu();
    } else {
      counter.wait_blocking();
    }
    CHECK(counter.remaining() == 0);
  }
  CHECK(hits.load() == 8000);

  Counter reused(1);
  std::thread signaller([&] { reused.signal(); });
  reused.add(1);  // may land before, during or after the first signal's notify
  CHECK(reused.remaining() <= 2);
  signaller.join();
  CHECK(reused.remaining() == 1);
  CHECK_FALSE(reused.done());
  reused.signal();
  reused.wait_blocking();
  CHECK(reused.done());
}

// **A system's threads carry its name** (W297; jobs.md, "A system's threads carry its name"): every
// job reads, through the platform layer, the name the OS holds for the thread it runs on, and the
// case holds each read to the name the worker that ran it should carry. Only workers run the jobs
// (the case waits with `wait_blocking`, which never helps), and a worker names itself before its
// first job, so the reads assume nothing about which worker ran which job or when: a job run at all
// reads its own worker's name. Every pool runs at least one job (64 a pool, run only by that pool's
// workers), so no read the case wants is missing.
namespace {

struct NameRead {
  bool on_worker = false;
  bool read = false;
  Pool pool = Pool::Performance;
  u16 index = 0;
  char name[32] = {};
};

void read_name(void* p) {
  auto* r = static_cast<NameRead*>(p);
  const WorkerInfo* w = JobSystem::current_worker();
  r->on_worker = w != nullptr;
  if (w != nullptr) r->pool = w->pool, r->index = w->index;
  r->read = platform::current_thread_name(r->name, sizeof(r->name));
}

// Runs 64 jobs a pool on `js` and checks every read against `perf`/`eff` and the worker's index.
void check_names(JobSystem& js, const std::string& perf, const std::string& eff) {
  constexpr u32 k_per_pool = 64;
  std::vector<NameRead> reads(2 * k_per_pool);
  Counter counter;
  counter.add(2 * k_per_pool);
  for (u32 i = 0; i < 2 * k_per_pool; ++i)
    js.schedule(i < k_per_pool ? Pool::Performance : Pool::Efficiency,
                Job{read_name, &reads[i], &counter});
  counter.wait_blocking();
  u32 seen[2] = {0, 0};
  for (u32 i = 0; i < 2 * k_per_pool; ++i) {
    const NameRead& r = reads[i];
    INFO("job ", i);
    REQUIRE(r.on_worker);
    REQUIRE(r.read);
    CHECK((r.pool == Pool::Performance) == (i < k_per_pool));
    const std::string want = (r.pool == Pool::Performance ? perf : eff) + std::to_string(r.index);
    CHECK(std::string(r.name) == want);
    ++seen[r.pool == Pool::Performance ? 0 : 1];
  }
  CHECK(seen[0] == k_per_pool);
  CHECK(seen[1] == k_per_pool);
  CHECK(js.stats().names_refused == 0u);
}

}  // namespace

TEST_CASE("JobSystem: a system's threads carry its name, cut to its bound, and the default's") {
  // The default: the engine pool's names, exactly as before a config took a name.
  {
    JobSystem js(
        JobSystemConfig{.performance_workers = 3, .efficiency_workers = 2, .pin_threads = false});
    CHECK(std::string(js.name()).empty());
    check_names(js, "perf-", "eff-");
  }
  // A name of its own, and the string it came from gone before a job runs: copied at the start.
  {
    std::string asked = "wind";
    JobSystem js(JobSystemConfig{.performance_workers = 3,
                                 .efficiency_workers = 2,
                                 .pin_threads = false,
                                 .name = asked.c_str()});
    asked.assign("overwritten");
    CHECK(std::string(js.name()) == "wind");
    check_names(js, "wind-", "wind-e");
  }
  // A name past the bound is cut to `k_job_system_name_max` characters, never refused, so its
  // longest thread name fits Linux's 15.
  {
    JobSystem js(JobSystemConfig{.performance_workers = 2,
                                 .efficiency_workers = 1,
                                 .pin_threads = false,
                                 .name = "abcdefghijklmnop"});
    CHECK(std::string(js.name()) == "abcdefgh");
    CHECK(std::string(js.name()).size() == k_job_system_name_max);
    check_names(js, "abcdefgh-", "abcdefgh-e");
  }
}
