#include <core/memory/allocator.h>
#include <core/memory/large_allocations.h>
#include <core/memory/memory.h>

#include <doctest/doctest.h>

#include <atomic>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace engine;

TEST_CASE("memory: tags register once and are named") {
  const mem::TagId a = mem::register_tag("test.alpha");
  const mem::TagId b = mem::register_tag("test.beta");
  const mem::TagId a2 = mem::register_tag("test.alpha");
  CHECK(a == a2);
  CHECK_FALSE(a == b);
  CHECK(std::string(mem::tag_name(a)) == "test.alpha");
  CHECK(std::string(mem::tag_name(mem::k_untagged)) == "untagged");
  CHECK(std::string(mem::tag_name(mem::TagId{60000})) == "<unregistered>");
  CHECK(mem::tag_count() >= 3);
}

TEST_CASE("memory: TagScope nests and restores") {
  const mem::TagId a = mem::register_tag("test.scope.a");
  const mem::TagId b = mem::register_tag("test.scope.b");
  const mem::TagId before = mem::current_tag();
  {
    mem::TagScope sa(a);
    CHECK(mem::current_tag() == a);
    {
      mem::TagScope sb(b);
      CHECK(mem::current_tag() == b);
    }
    CHECK(mem::current_tag() == a);
  }
  CHECK(mem::current_tag() == before);
}

TEST_CASE("memory: allocate honours alignment and rounds zero-byte requests") {
  for (usize align : {usize{8}, usize{16}, usize{64}, usize{256}, usize{4096}}) {
    void* p = mem::allocate(100, align);
    REQUIRE(p != nullptr);
    CHECK((reinterpret_cast<usize>(p) & (align - 1)) == 0);
    std::memset(p, 0xAB, 100);
    mem::deallocate(p, 100, align);
  }
  void* z = mem::allocate(0, 8);
  REQUIRE(z != nullptr);
  mem::deallocate(z, 0, 8);
  mem::deallocate(nullptr, 0, 8);  // no-op
}

TEST_CASE("memory: totals and the allocation counter move with allocations") {
  const mem::Stats before = mem::total_stats();
  const u64 counter_before = mem::allocation_counter();
  void* p = mem::allocate(1000, 16);
  const mem::Stats during = mem::total_stats();
  CHECK(during.bytes_current == before.bytes_current + 1000);
  CHECK(during.allocation_count == before.allocation_count + 1);
  CHECK(during.bytes_peak >= during.bytes_current);
  CHECK(mem::allocation_counter() == counter_before + 1);
  mem::deallocate(p, 1000, 16);
  const mem::Stats after = mem::total_stats();
  CHECK(after.bytes_current == before.bytes_current);
  CHECK(after.free_count == before.free_count + 1);
  CHECK(mem::allocation_counter() == counter_before + 1);  // frees do not count
}

// The frame loop's metric counts the frame's thread alone (renderer.md, "What a frame waits for"):
// another thread's allocations, which the global counter sees, are not this thread's, and the
// count does not depend on tracking or on the tag in force.
TEST_CASE("memory: a thread's own allocation count sees its allocations and no other thread's") {
  const u64 mine_before = mem::allocations_on_thread();
  const u64 all_before = mem::allocation_counter();
  u64 theirs = 0;
  std::thread other([&theirs] {
    const u64 start = mem::allocations_on_thread();
    for (u32 i = 0; i < 3; ++i)
      mem::deallocate(mem::allocate(64, 8), 64, 8);
    theirs = mem::allocations_on_thread() - start;
  });
  other.join();
  CHECK(theirs == 3);
  CHECK(mem::allocations_on_thread() == mine_before);
  CHECK(mem::allocation_counter() >= all_before + 3);
  {
    const mem::TagScope scope(mem::register_tag("test.thread-count"));
    void* p = mem::allocate(32, 8);
    mem::deallocate(p, 32, 8);
  }
  CHECK(mem::allocations_on_thread() == mine_before + 1);
}

TEST_CASE("memory: per-tag attribution follows the allocating scope, not the freeing one") {
  if (!mem::tracking_enabled()) {
    MESSAGE("memory tracking compiled out; skipping per-tag checks");
    return;
  }
  const mem::TagId a = mem::register_tag("test.attr.a");
  const mem::TagId b = mem::register_tag("test.attr.b");
  const mem::Stats a0 = mem::stats(a);
  const mem::Stats b0 = mem::stats(b);

  void* p;
  {
    mem::TagScope scope(a);
    p = mem::allocate(4096, 64);
  }
  CHECK(mem::stats(a).bytes_current == a0.bytes_current + 4096);
  CHECK(mem::stats(a).bytes_peak >= a0.bytes_current + 4096);
  CHECK(mem::stats(b).bytes_current == b0.bytes_current);
  {
    mem::TagScope scope(b);  // freeing under a different tag still credits tag a
    mem::deallocate(p, 4096, 64);
  }
  CHECK(mem::stats(a).bytes_current == a0.bytes_current);
  CHECK(mem::stats(a).free_count == a0.free_count + 1);
  CHECK(mem::stats(b).bytes_current == b0.bytes_current);
  CHECK(mem::stats(b).free_count == b0.free_count);
}

TEST_CASE("memory: many concurrent allocations balance to zero") {
  const mem::TagId tag = mem::register_tag("test.concurrent");
  const mem::Stats before = mem::stats(tag);
  const mem::Stats total_before = mem::total_stats();

  constexpr int k_threads = 8;
  constexpr int k_per_thread = 2000;
  std::vector<std::thread> threads;
  for (int t = 0; t < k_threads; ++t) {
    threads.emplace_back([tag, t] {
      mem::TagScope scope(tag);
      std::vector<std::pair<void*, usize>> live;
      live.reserve(k_per_thread);
      for (int i = 0; i < k_per_thread; ++i) {
        const usize bytes = static_cast<usize>(1 + ((i * 7 + t) % 300));
        live.emplace_back(mem::allocate(bytes, 16), bytes);
        if ((i % 3) == 0 && !live.empty()) {
          mem::deallocate(live.back().first, live.back().second, 16);
          live.pop_back();
        }
      }
      for (auto [p, bytes] : live)
        mem::deallocate(p, bytes, 16);
    });
  }
  for (auto& th : threads)
    th.join();

  CHECK(mem::total_stats().bytes_current == total_before.bytes_current);
  if (mem::tracking_enabled()) {
    CHECK(mem::stats(tag).bytes_current == before.bytes_current);
    CHECK(mem::stats(tag).allocation_count == before.allocation_count + k_threads * k_per_thread);
  }
}

// The counts are a slot per thread, summed when read (T254; memory.md, "What an allocation writes,
// and where"). A thread's slot outlives it: the next thread to claim it adds on. Threads started
// and joined one after another take the same slot in turn, so a slot that forgot its counts when
// given back, or a new owner that started its own from zero, loses them here, and the totals are
// exact because nothing else in this process allocates through mem:: while the case runs.
TEST_CASE("memory: counts made on threads that have ended stay in the totals") {
  static constexpr u32 k_threads = 64;
  static constexpr u32 k_per_thread = 5;
  const u64 counter_before = mem::allocation_counter();
  const mem::Stats before = mem::total_stats();
  for (u32 t = 0; t < k_threads; ++t) {
    std::thread worker([] {
      for (u32 i = 0; i < k_per_thread; ++i)
        mem::deallocate(mem::allocate(48, 8), 48, 8);
    });
    worker.join();
  }
  const mem::Stats after = mem::total_stats();
  CHECK(mem::allocation_counter() == counter_before + k_threads * k_per_thread);
  CHECK(after.allocation_count == before.allocation_count + k_threads * k_per_thread);
  CHECK(after.free_count == before.free_count + k_threads * k_per_thread);
  CHECK(after.bytes_current == before.bytes_current);
}

// More threads alive at once than there are slots (256): the ones that find none count in the
// shared slot, and the sum is still every allocation and free. Each thread allocates, then waits
// until all have, so all of them hold a slot or the shared one at the same time.
TEST_CASE("memory: the totals stay exact with more threads alive than count slots") {
  static constexpr u32 k_threads = 300;
  static constexpr u32 k_per_thread = 4;
  const u64 counter_before = mem::allocation_counter();
  const mem::Stats before = mem::total_stats();
  std::atomic<u32> arrived{0};
  std::vector<std::thread> threads;
  threads.reserve(k_threads);
  for (u32 t = 0; t < k_threads; ++t) {
    threads.emplace_back([&arrived] {
      void* blocks[k_per_thread];
      for (void*& block : blocks)
        block = mem::allocate(32, 8);
      arrived.fetch_add(1, std::memory_order_acq_rel);
      while (arrived.load(std::memory_order_acquire) < k_threads)
        std::this_thread::yield();
      for (void* block : blocks)
        mem::deallocate(block, 32, 8);
    });
  }
  for (std::thread& th : threads)
    th.join();
  const mem::Stats after = mem::total_stats();
  CHECK(mem::allocation_counter() == counter_before + k_threads * k_per_thread);
  CHECK(after.allocation_count == before.allocation_count + k_threads * k_per_thread);
  CHECK(after.free_count == before.free_count + k_threads * k_per_thread);
  CHECK(after.bytes_current == before.bytes_current);
}

// The sum is read while threads come and go and their slots change hands: it never goes back.
TEST_CASE("memory: the allocation counter read while slots change hands only grows") {
  std::atomic<bool> stop{false};
  std::atomic<bool> grew_only{true};
  std::thread reader([&] {
    u64 last = 0;
    while (!stop.load(std::memory_order_acquire)) {
      const u64 now = mem::allocation_counter();
      if (now < last) grew_only.store(false, std::memory_order_relaxed);
      last = now;
    }
  });
  for (u32 round = 0; round < 50; ++round) {
    std::vector<std::thread> crew;
    crew.reserve(8);
    for (u32 t = 0; t < 8; ++t) {
      crew.emplace_back([] {
        for (u32 i = 0; i < 64; ++i)
          mem::deallocate(mem::allocate(64, 8), 64, 8);
      });
    }
    for (std::thread& th : crew)
      th.join();
  }
  stop.store(true, std::memory_order_release);
  reader.join();
  CHECK(grew_only.load());
}

TEST_CASE("memory: DefaultAlloc satisfies the policy and is empty") {
  static_assert(mem::AllocatorPolicy<mem::DefaultAlloc>);
  static_assert(std::is_empty_v<mem::DefaultAlloc>);
  mem::DefaultAlloc alloc;
  void* p = alloc.allocate(64, 16);
  REQUIRE(p != nullptr);
  alloc.deallocate(p, 64, 16);
}

#if ENGINE_DEBUG
TEST_CASE("memory: bounded allocation capture excludes paused work and counts overflow") {
  mem::AllocationSite sites[1];
  const u64 before = mem::allocations_on_thread();
  mem::begin_allocation_capture(sites, 1);
  void* first = mem::allocate(16, 16);
  const bool previous = mem::pause_allocation_capture(true);
  void* excluded = mem::allocate(32, 16);
  (void)mem::pause_allocation_capture(previous);
  void* overflow = mem::allocate(64, 16);
  const u64 dropped = mem::end_allocation_capture();
  CHECK(sites[0].count == 1);
  CHECK(sites[0].bytes == 16);
  CHECK(sites[0].depth > 0);
  CHECK(dropped == 1);
  CHECK(mem::allocations_on_thread() == before + 3);
  mem::deallocate(first, 16, 16);
  mem::deallocate(excluded, 32, 16);
  mem::deallocate(overflow, 64, 16);
}
#endif

// The large-allocation log (memory.md, "Who sized the largest blocks"): off, a large allocation is
// not kept; on, a live one is kept with its size, tag and a call stack, and leaves when it is
// freed.
TEST_CASE("memory: the large-allocation log keeps live large blocks while it is on") {
  constexpr usize k_bytes = mem::k_large_allocation_bytes * 2;
  // About 1 MiB: on the heap, not the stack.
  std::vector<mem::LargeAllocation> seen_storage(mem::k_large_allocation_slots);
  mem::LargeAllocation* seen = seen_storage.data();
  void* before_on = mem::allocate(k_bytes, 64);
  mem::set_large_allocation_log(true);
  CHECK(mem::large_allocation_log());
  const mem::TagId tag = mem::register_tag("test.large");
  void* p = nullptr;
  {
    mem::TagScope scope(tag);
    p = mem::allocate(k_bytes, 64);
  }
  void* small = mem::allocate(mem::k_large_allocation_bytes - 1, 64);
  u32 n = mem::large_allocations(seen, mem::k_large_allocation_slots);
  REQUIRE(n == 1);
  CHECK(seen[0].address == reinterpret_cast<u64>(p));
  CHECK(seen[0].bytes == k_bytes);
  CHECK(seen[0].tag == tag);
  CHECK(seen[0].depth > 0);
  mem::deallocate(p, k_bytes, 64);
  n = mem::large_allocations(seen, mem::k_large_allocation_slots);
  CHECK(n == 0);
  mem::set_large_allocation_log(false);
  CHECK_FALSE(mem::large_allocation_log());
  void* after_off = mem::allocate(k_bytes, 64);
  CHECK(mem::large_allocations(seen, mem::k_large_allocation_slots) == 0);
  mem::deallocate(after_off, k_bytes, 64);
  mem::deallocate(small, mem::k_large_allocation_bytes - 1, 64);
  mem::deallocate(before_on, k_bytes, 64);
  CHECK(mem::large_allocations_dropped() == 0);
}

// The log's floor (W51-2; memory.md, "Who sized the largest blocks"): lowered, a block between the
// floor and 16 MiB is kept and leaves when freed; a floor under 1 MiB is clamped to 1 MiB, so a
// block under that is never kept; and the default comes back.
TEST_CASE("memory: the large-allocation log keeps blocks down to the floor a host sets") {
  std::vector<mem::LargeAllocation> seen(mem::k_large_allocation_slots);
  CHECK(mem::large_allocation_floor() == mem::k_large_allocation_bytes);
  mem::set_large_allocation_floor(1024);
  CHECK(mem::large_allocation_floor() == mem::k_large_allocation_min_bytes);
  mem::set_large_allocation_log(true);
  constexpr usize k_mid = usize{3} << 20;
  void* mid = mem::allocate(k_mid, 64);
  void* tiny = mem::allocate(mem::k_large_allocation_min_bytes - 1, 64);
  u32 n = mem::large_allocations(seen.data(), mem::k_large_allocation_slots);
  REQUIRE(n == 1);
  CHECK(seen[0].address == reinterpret_cast<u64>(mid));
  CHECK(seen[0].bytes == k_mid);
  mem::deallocate(mid, k_mid, 64);
  CHECK(mem::large_allocations(seen.data(), mem::k_large_allocation_slots) == 0);
  mem::deallocate(tiny, mem::k_large_allocation_min_bytes - 1, 64);
  mem::set_large_allocation_log(false);
  mem::set_large_allocation_floor(mem::k_large_allocation_bytes);
  CHECK(mem::large_allocation_floor() == mem::k_large_allocation_bytes);
}

// Sampling under the floor (W51-2): 64 MiB in 4 KiB blocks, sampled at a 1 MiB mean gap, is kept
// as about 64 entries of weight 1 MiB whose sum estimates the 64 MiB, and every one leaves when
// its block is freed. The gaps are in [0.5, 1.5) MiB, so the count is bounded either side.
TEST_CASE("memory: the sampler under the floor estimates small blocks by weight") {
  std::vector<mem::LargeAllocation> seen(mem::k_large_allocation_slots);
  constexpr usize k_block = 4096;
  constexpr usize k_blocks = 16384;  // 64 MiB
  constexpr usize k_interval = usize{1} << 20;
  mem::set_allocation_sampling(k_interval);
  CHECK(mem::allocation_sampling() == k_interval);
  mem::set_large_allocation_log(true);
  std::vector<void*> blocks(k_blocks);
  for (void*& b : blocks)
    b = mem::allocate(k_block, 16);
  const u32 n = mem::large_allocations(seen.data(), mem::k_large_allocation_slots);
  CHECK(n >= 40);
  CHECK(n <= 130);
  u64 weight = 0;
  for (u32 i = 0; i < n && i < mem::k_large_allocation_slots; ++i) {
    CHECK(seen[i].bytes == k_block);
    CHECK(seen[i].weight == k_interval);
    weight += seen[i].weight;
  }
  CHECK(weight == u64{n} * k_interval);
  for (void* b : blocks)
    mem::deallocate(b, k_block, 16);
  CHECK(mem::large_allocations(seen.data(), mem::k_large_allocation_slots) == 0);
  mem::set_large_allocation_log(false);
  mem::set_allocation_sampling(0);
  CHECK(mem::allocation_sampling() == 0);
}
