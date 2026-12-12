// What the allocator's own bookkeeping costs when several threads allocate at once (T254;
// docs/subsystems/memory.md, "What an allocation writes, and where"). N threads, the bench's own
// and N - 1 helpers, each allocate and free 4,096 small blocks a round, 64 live at a time, of 16 to
// 768 bytes; a round ends when every thread has finished its share, so the time is the slowest
// thread's. What the bench varies is only N and the tag the threads allocate under; the backend
// heap is the same on both sides of a pair, so a pair of builds reads what the counters, the tag
// lines and the tracking shards cost, and how that grows with N.
//
// `memory.churn.shared_tag/<N>`: every thread under one tag, the untagged one, the common case (a
// job worker building tiles allocates untagged). `memory.churn.own_tag/<N>`: each thread under a
// tag of its own, so two tags' totals sharing a line show as the difference between the two.
// Rows with N above the machine's performance cores are oversubscribed and are not read.

#include <core/memory/memory.h>
#include <foundation/bench/bench.h>

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

using namespace engine;

namespace {

constexpr u32 k_pairs = 4096;  // allocations, and as many frees, per thread a round
constexpr u32 k_live = 64;     // blocks a thread holds at once

struct Crew {
  std::atomic<u64> round{0};     // the round the helpers are released into
  std::atomic<u32> finished{0};  // helpers done with the current round
  std::atomic<bool> stop{false};
};

void churn(u32 seed) {
  void* live[k_live];
  usize sizes[k_live];
  for (u32 batch = 0; batch < k_pairs / k_live; ++batch) {
    for (u32 i = 0; i < k_live; ++i) {
      sizes[i] = static_cast<usize>(16 + ((i * 37u + seed * 11u + batch) % 48u) * 16u);
      live[i] = mem::allocate(sizes[i], 16);
    }
    for (u32 i = 0; i < k_live; ++i)
      mem::deallocate(live[i], sizes[i], 16);
  }
}

void helper_main(Crew* crew, u32 index, mem::TagId tag) {
  const mem::TagScope scope(tag);
  u64 seen = 0;
  for (;;) {
    u64 round = crew->round.load(std::memory_order_acquire);
    while (round == seen) {
      if (crew->stop.load(std::memory_order_acquire)) return;
      std::this_thread::yield();
      round = crew->round.load(std::memory_order_acquire);
    }
    seen = round;
    churn(index);
    crew->finished.fetch_add(1, std::memory_order_release);
  }
}

void run_crew(bench::State& state, bool own_tags) {
  const u32 threads = static_cast<u32>(state.arg());
  std::vector<mem::TagId> tags(threads, mem::k_untagged);
  if (own_tags) {
    for (u32 t = 0; t < threads; ++t) {
      char name[40];
      std::snprintf(name, sizeof(name), "bench.memory.thread%u", t);
      tags[t] = mem::register_tag(name);
    }
  }
  Crew crew;
  std::vector<std::thread> helpers;
  helpers.reserve(threads - 1);
  for (u32 t = 1; t < threads; ++t)
    helpers.emplace_back(helper_main, &crew, t, tags[t]);
  const mem::TagScope scope(tags[0]);
  u64 round = 0;
  while (state.keep_running()) {
    crew.finished.store(0, std::memory_order_relaxed);
    crew.round.store(++round, std::memory_order_release);
    churn(0);
    while (crew.finished.load(std::memory_order_acquire) != threads - 1)
      std::this_thread::yield();
  }
  crew.stop.store(true, std::memory_order_release);
  for (std::thread& helper : helpers)
    helper.join();
  state.set_items(static_cast<u64>(threads) * k_pairs);
}

}  // namespace

ENGINE_BENCH_ARGS(memory_churn_shared_tag, "memory.churn.shared_tag", 1, 2, 4, 8, 16) {
  run_crew(state, false);
}

ENGINE_BENCH_ARGS(memory_churn_own_tag, "memory.churn.own_tag", 1, 2, 4, 8, 16) {
  run_crew(state, true);
}
