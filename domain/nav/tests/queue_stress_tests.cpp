// T379: many rounds of a rebuild queue made, fed, dispatched and ended while its workers are still
// finishing, with no test seam. T376's case parks a worker before the lock that releases its slot
// and holds that it is still counted there; it cannot see a worker that touches the queue *after*
// that lock, which is the fault T376 mended. This case can, but only with a sanitizer under it:
// the touch is a read of freed memory, and AddressSanitizer's report is the failure. In a plain
// build it holds only that the counters add up and that no round hangs (nav.md, "Shutdown waits").

#include "nav_test_support.h"

#include <core/jobs/job_system.h>
#include <core/platform/thread.h>
#include <domain/nav/rebuild_queue.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fuzz_harness.h>
#include <mutex>
#include <optional>
#include <thread>

#if defined(__SANITIZE_ADDRESS__)
#define ENGINE_NAV_STRESS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ENGINE_NAV_STRESS_ASAN 1
#endif
#endif
#ifndef ENGINE_NAV_STRESS_ASAN
#define ENGINE_NAV_STRESS_ASAN 0
#endif

#if ENGINE_NAV_STRESS_ASAN && defined(__linux__)
#include <dlfcn.h>
#include <pthread.h>

// AddressSanitizer checks the loads and stores of code it compiled, and a condition variable's
// notify is not that: `std::condition_variable::notify_all` is the C++ library's and
// `pthread_cond_broadcast` the C library's, and the sanitizer intercepts neither, so a notify of a
// freed queue's condition variable (T376's fault with the notify moved back out of the lock) reads
// freed memory and no report follows. This definition stands in front of the C library's for the
// whole test executable and reads the condition variable's first byte from compiled code, which
// is the checked read; then it calls the real one. It changes nothing the engine does, and it is
// Linux's alone: under MSVC's sanitizer that mutation is not seen (nav.md, "Shutdown waits"). A
// notify_one is another function and is not stood in for. It needs glibc 2.36 or newer, whose
// `dlsym` gives RTLD_NEXT the default version of a symbol; an older one gives the first version,
// which is made for another layout of the condition variable (glibc bug 14932).
extern "C" int pthread_cond_broadcast(pthread_cond_t* cond) {
  using Broadcast = int (*)(pthread_cond_t*);
  static const Broadcast real = reinterpret_cast<Broadcast>(dlsym(RTLD_NEXT, __func__));
  [[maybe_unused]] const volatile char touched = *reinterpret_cast<const volatile char*>(cond);
  return real(cond);
}
#endif

using namespace engine;
using namespace engine::nav;
using namespace engine::nav::testing;

namespace {

// A plain run pays for this in every `test -Affected` that reaches nav and proves little with it,
// so it is short there; the rounds that find a fault are the sanitizer's.
#if ENGINE_NAV_STRESS_ASAN
constexpr u32 k_systems = 32;
#else
constexpr u32 k_systems = 6;
#endif
constexpr u32 k_rounds_per_system = 25;
constexpr u64 k_seed = 0x7379'0000'0000'0379ull;
constexpr u32 k_round_deadline_s = 120;

enum class Ending : u8 { Shutdown, Destructor, WaitIdleThenDestroy };

const char* name_of(Ending ending) {
  switch (ending) {
    case Ending::Shutdown: return "shutdown";
    case Ending::Destructor: return "the destructor";
    case Ending::WaitIdleThenDestroy: return "wait_idle then the destructor";
  }
  return "?";
}

// The round's deadline. A round that hangs is inside `shutdown` or `wait_idle` on the case's own
// thread, which nothing can unwind, so the failure is a line naming the round and the end of the
// process, as the fuzz runner's watchdog does it. Nothing of a passing run waits for it.
class RoundDeadline {
 public:
  RoundDeadline() {
    thread_ = std::thread([this] { loop(); });
  }
  ~RoundDeadline() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }
  RoundDeadline(const RoundDeadline&) = delete;
  RoundDeadline& operator=(const RoundDeadline&) = delete;

  void begin(u32 round, u64 seed, Ending ending) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      round_ = round;
      seed_ = seed;
      ending_ = ending;
      active_ = true;
      ++generation_;
    }
    wake_.notify_all();
  }
  void end() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      active_ = false;
      ++generation_;
    }
    wake_.notify_all();
  }

 private:
  void loop() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_) {
      if (!active_) {
        wake_.wait(lock, [this] { return stop_ || active_; });
        continue;
      }
      const u64 generation = generation_;
      if (wake_.wait_for(lock, std::chrono::seconds(k_round_deadline_s),
                         [this, generation] { return stop_ || generation_ != generation; }))
        continue;
      std::fprintf(stderr,
                   "\nnav: a rebuild queue ended while its workers finish: round %u (seed "
                   "0x%016llx, ended by %s) was still running after %u s, its deadline\n",
                   round_, static_cast<unsigned long long>(seed_), name_of(ending_),
                   k_round_deadline_s);
      std::fflush(stderr);
      std::_Exit(EXIT_FAILURE);
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::thread thread_;
  u64 generation_ = 0;
  u64 seed_ = 0;
  u32 round_ = 0;
  Ending ending_ = Ending::Shutdown;
  bool active_ = false;
  bool stop_ = false;
};

// Every tile of a round is its own coordinate and nothing is applied, so under the queue's lock a
// requested tile is pending, in flight or built, and a built one is ready or failed.
bool adds_up(const RebuildQueueStats& stats, u32 tiles) {
  return stats.requested == tiles && stats.coalesced == 0 && stats.evicted == 0 &&
         stats.applied == 0 && stats.pending + stats.in_flight + stats.built == tiles &&
         stats.ready + stats.failed == stats.built;
}

}  // namespace

TEST_CASE("nav: a queue ended while its workers finish is never touched again") {
  constexpr i32 k_columns = 5;
  // A build's size is its voxels: the tile's width over the cell's. The smallest stands twice,
  // since a short build is a round that costs little and ends close to its workers' last steps.
  struct BuildSize {
    f32 tile_size;
    f32 cell_size;
  };
  constexpr BuildSize k_build_sizes[] = {{8.0f, 1.0f}, {8.0f, 1.0f}, {8.0f, 0.5f}, {8.0f, 0.25f}};
  // The same counts on every machine, never its processors': a round's tiles are drawn from its
  // workers, so a failure's round number names the same round everywhere. A worker preempted
  // between two of its steps is what opens the window a fault needs, and these are half, all, twice
  // and three times the four processors the case was measured on (nav.md, "Shutdown waits").
  constexpr u32 k_worker_counts[] = {2, 4, 8, 12};
  constexpr u32 k_tiles_max = 24;
  // How often the thread that asks for a result gives its processor up (below).
  constexpr u32 k_looks_per_yield = 4096;

  RoundDeadline deadline;
  u32 rounds = 0;
  u32 ended_early = 0;
  u64 built = 0;
  for (u32 system = 0; system < k_systems; ++system) {
    test::fuzz::Rng system_rng(k_seed + system);
    jobs::JobSystemConfig config;
    config.performance_workers = 1;
    config.efficiency_workers = k_worker_counts[system_rng.index(std::size(k_worker_counts))];
    config.pin_threads = !system_rng.one_in(3);
    jobs::JobSystem jobs_system(config);

    for (u32 r = 0; r < k_rounds_per_system; ++r) {
      const u32 round = system * k_rounds_per_system + r;
      const u64 seed = k_seed ^ (u64{round} << 32);
      test::fuzz::Rng rng(seed);

      const u32 tiles =
          1 + static_cast<u32>(rng.below(std::min(2 * config.efficiency_workers, k_tiles_max)));
      // How long a build is: a tile with no geometry is the backend's shortest answer (two rounds
      // in three), and a floor costs with the voxels under it.
      const bool empty = !rng.one_in(3);
      const BuildSize size = k_build_sizes[rng.index(std::size(k_build_sizes))];
      const Ending ending = static_cast<Ending>(rng.below(3));
      // The moment: at once, when some of the tiles are built, or (half the rounds) from the
      // thread that has just seen the last one land.
      const u32 wait_for_built = rng.one_in(2) ? tiles : static_cast<u32>(rng.below(tiles + 1));

      RebuildQueueOptions options;
      options.build = test_params();
      options.build.tile_size = size.tile_size;
      options.build.cell_size = size.cell_size;
      options.job_system = &jobs_system;
      options.max_in_flight =
          rng.one_in(3) ? 1 + static_cast<u32>(rng.below(config.efficiency_workers)) : 0;

      Soup soup;
      if (!empty) {
        const f32 extent = size.tile_size * static_cast<f32>(k_columns);
        add_floor(soup, 0.0f, 0.0f, extent, extent, 0.0f, 1 + static_cast<u32>(rng.below(16)));
      }

      CAPTURE(round);
      CAPTURE(seed);
      CAPTURE(tiles);
      deadline.begin(round, seed, ending);
      std::optional<RebuildQueue> queue;
      queue.emplace();
      REQUIRE(queue->init(options) == Status::Ok);
      for (u32 i = 0; i < tiles; ++i) {
        RebuildRequest request;
        request.coord = TileCoord{static_cast<i32>(i) % k_columns, static_cast<i32>(i) / k_columns};
        request.vertices = std::span<const Vec3>(soup.vertices.data(), soup.vertices.size());
        request.indices = std::span<const u32>(soup.indices.data(), soup.indices.size());
        REQUIRE(queue->request(request) == Status::Ok);
      }
      queue->dispatch();

      u32 wrong = 0;
      RebuildQueueStats last;
      if (ending == Ending::WaitIdleThenDestroy) {
        queue->wait_idle();
        last = queue->stats();
        if (!adds_up(last, tiles) || last.built != tiles) ++wrong;
        queue.reset();
      } else {
        // No sleep: this thread asks under the queue's lock as fast as it can, so the ending
        // follows the result it waited for by as little as the machine allows. One look in 4,096
        // yields: a pinned efficiency worker is below normal priority, so on Windows this loop on
        // the one processor the woken worker may use would hold it up until the OS lifts it
        // (R228's stall; jobs.md, "A counter outlives its last signal").
        for (u32 looks = 1;; ++looks) {
          last = queue->stats();
          if (!adds_up(last, tiles)) ++wrong;
          if (last.built >= wait_for_built) break;
          if (looks % k_looks_per_yield == 0) platform::yield_thread();
        }
        if (ending == Ending::Shutdown) {
          queue->shutdown();
          if (queue->initialized()) ++wrong;
        } else {
          queue.reset();
        }
      }
      deadline.end();

      CHECK(wrong == 0);
      ++rounds;
      built += last.built;
      if (last.built < tiles) ++ended_early;
    }
  }
  CHECK(rounds == k_systems * k_rounds_per_system);
  MESSAGE("rounds ", rounds, ", of them ended with tiles unbuilt ", ended_early,
          ", tiles seen built ", built);
}
