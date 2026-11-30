// **A raised waiter does not starve the thread that signals it** (R228; jobs.md, "A counter
// outlives its last signal"). The last signal of a counter marks "a notify is in flight", notifies,
// and takes the mark off; a waiter woken by the notify that sees the mark still on spins until it
// comes off. A waiter above the signaller's priority, on the one CPU the signaller can run on,
// preempts it between the notify and the mark's removal, and a spin that never yields then holds
// that CPU until the OS lifts the starved signaller (on Windows, seconds). The renderer can raise
// its frame thread and the job system pins its workers, so the case is the two on one CPU: many
// hand-offs, each waited for alone, against the same hand-offs with the waiter on another CPU.
//
// The counter is driven by a plain thread at normal priority rather than a job system's worker: it
// is the counter's spin that is under test, and an efficiency worker runs below normal, which a
// loaded machine can starve for reasons of its own.
#include <core/jobs/job_system.h>
#include <core/platform/thread.h>
#include <core/platform/topology.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace engine;
using namespace engine::jobs;

namespace {

struct Handoff {
  Counter counter;
  std::atomic<u32> go{0};
  std::atomic<bool> stop{false};
};

// The signaller: pinned to `cpu`, asleep until the waiter asks, then one signal a request.
void signaller(Handoff& h, u16 cpu) {
  (void)platform::pin_current_thread(cpu);
  u32 seen = 0;
  for (;;) {
    h.go.wait(seen, std::memory_order_acquire);
    seen = h.go.load(std::memory_order_acquire);
    if (h.stop.load(std::memory_order_acquire)) return;
    h.counter.signal();
  }
}

struct Run {
  f64 seconds = 0.0;
  u32 made = 0;
};

// `rounds` hand-offs from a waiter pinned to `waiter_cpu` and raised to the highest priority the
// process may take; stops early once past `limit_s`, so a stall costs one stall and not `rounds`.
Run hand_off(u16 waiter_cpu, u16 worker_cpu, u32 rounds, f64 limit_s) {
  Handoff h;
  Run run;
  std::thread worker([&] { signaller(h, worker_cpu); });
  std::thread waiter([&] {
    (void)platform::pin_current_thread(waiter_cpu);
    (void)platform::set_current_thread_priority(platform::ThreadPriority::High);
    const auto start = std::chrono::steady_clock::now();
    while (run.made < rounds) {
      h.counter.add(1);
      h.go.fetch_add(1, std::memory_order_release);
      h.go.notify_one();
      h.counter.wait_blocking();
      ++run.made;
      run.seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
      if (run.seconds > limit_s) break;
    }
  });
  waiter.join();
  h.stop.store(true, std::memory_order_release);
  h.go.fetch_add(1, std::memory_order_release);
  h.go.notify_one();
  worker.join();
  return run;
}

}  // namespace

TEST_CASE("Counter: a raised waiter on its signaller's CPU does not hold the signal up") {
  std::vector<u16> cpus;
  platform::topology().performance_cpus.for_each([&](u16 id) { cpus.push_back(id); });
  if (cpus.size() < 2) {
    MESSAGE("one performance CPU here: no CPU to compare the shared one against");
    return;
  }
  const u16 shared = cpus.back();
  const u16 other = cpus[cpus.size() - 2];
  constexpr u32 k_rounds = 200;
  // Sound: the waiter on another CPU. Its time bounds the shared run's at ten times, and never
  // below 50 ms, so a loaded machine's slices are not taken for the stall. Measured on the
  // 18-core dev machine (2026-11-30): apart 0.1 to 5.6 ms; together, the spin never yielding, one
  // stall of 150 to 290 ms, whichever hand-off met the window first (the OS lifting the starved
  // signaller; nothing bounds it below seconds), in 6 runs of 6; together, yielding, 3.0 ms.
  const Run apart = hand_off(other, shared, k_rounds, 10.0);
  REQUIRE(apart.made == k_rounds);
  const f64 bound = std::max(0.05, 10.0 * apart.seconds);
  const Run together = hand_off(shared, shared, k_rounds, bound);
  MESSAGE("hand-offs: " << k_rounds << " apart in " << apart.seconds * 1e3 << " ms; together "
                        << together.made << " in " << together.seconds * 1e3 << " ms (bound "
                        << bound * 1e3 << " ms)");
  CHECK(together.made == k_rounds);
  CHECK(together.seconds <= bound);
}
