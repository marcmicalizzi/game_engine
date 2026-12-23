#include <core/base/assert.h>
#include <core/hash/hash.h>
#include <core/memory/large_allocations.h>
#include <core/memory/memory.h>

#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#if ENGINE_PLATFORM_WINDOWS
#include <malloc.h>
#endif

#if ENGINE_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <execinfo.h>
#endif

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif

#ifndef ENGINE_MEMORY_TRACKING
#define ENGINE_MEMORY_TRACKING 0
#endif

namespace engine::mem {

namespace {

// --- backend ------------------------------------------------------------------------------

void* backend_allocate(usize bytes, usize align) noexcept {
#if ENGINE_PLATFORM_WINDOWS
  return ::_aligned_malloc(bytes, align);
#else
  // C11 aligned_alloc requires the size to be a multiple of the alignment.
  const usize rounded = (bytes + align - 1) & ~(align - 1);
  return std::aligned_alloc(align, rounded);
#endif
}

void backend_free(void* p) noexcept {
#if ENGINE_PLATFORM_WINDOWS
  ::_aligned_free(p);
#else
  std::free(p);
#endif
}

// --- tags -----------------------------------------------------------------------------------

struct TagName {
  char text[48];
};

TagName g_tag_names[k_max_tags];
std::atomic<u16> g_tag_count{0};
std::mutex g_tag_mutex;
thread_local TagId t_current_tag{};

// Bounded copy with guaranteed termination; avoids the CRT's deprecated strncpy.
void copy_name(char* dst, usize dst_size, const char* src) noexcept {
  usize i = 0;
  for (; i + 1 < dst_size && src[i] != '\0'; ++i)
    dst[i] = src[i];
  dst[i] = '\0';
}

void ensure_untagged_registered() {
  // Called under g_tag_mutex.
  if (g_tag_count.load(std::memory_order_relaxed) == 0) {
    copy_name(g_tag_names[0].text, sizeof(TagName::text), "untagged");
    g_tag_count.store(1, std::memory_order_release);
  }
}

// --- statistics -----------------------------------------------------------------------------

// The bytes every thread shares: live and peak, on a line of their own. The peak needs the one
// live total at the moment it is passed, so these two stay a single shared word and its peak;
// the counts, which need no such moment, are the threads' own (below).
struct alignas(64) TotalBytes {
  std::atomic<u64> current{0};
  std::atomic<u64> peak{0};

  void add(usize bytes) noexcept {
    const u64 now = current.fetch_add(bytes, std::memory_order_relaxed) + bytes;
    u64 seen = peak.load(std::memory_order_relaxed);
    while (now > seen && !peak.compare_exchange_weak(seen, now, std::memory_order_relaxed)) {
    }
  }
  void sub(usize bytes) noexcept { current.fetch_sub(bytes, std::memory_order_relaxed); }
};

TotalBytes g_total_bytes;

// The allocation and free counts, as a slot per thread summed by whoever reads them (T254): the
// global allocation counter and the totals' two counts were three locked adds per allocation on
// a line every allocating thread shared. A thread claims a free slot at its first allocation and
// gives it back when it ends; its counts stay in the slot, and the next thread to claim it adds
// on, so a slot's words only grow and the sum over the slots is every allocation and free ever
// made. A slot has one writer at a time: its owner writes with a relaxed load and store (no
// locked add), and the hand-over between owners is the `owned` flag's release and acquire, so the
// next owner's first load sees the last one's final count. A thread that finds every slot taken,
// or allocates after its slot was given back (another thread-local's destructor), counts in
// `g_shared_slot` with locked adds, which is what every thread paid before.
struct alignas(64) CountSlot {
  std::atomic<u64> allocations{0};
  std::atomic<u64> frees{0};
  std::atomic<bool> owned{false};
};

constexpr u32 k_count_slots = 256;
CountSlot g_count_slots[k_count_slots];
CountSlot g_shared_slot;
// One past the highest slot ever claimed: a reader sums [0, g_slots_used) and the shared slot, so
// a read costs the threads the process has had, not the 256 lines.
std::atomic<u32> g_slots_used{0};

// The calling thread's slot: null until its first allocation or free, `&g_shared_slot` for good
// once its lease has ended. Trivially destructible, so it may be read during any thread-local
// destructor, after the lease's.
thread_local CountSlot* t_slot = nullptr;

// Gives the calling thread's slot back when the thread ends. Armed by claim_count_slot (the
// assignment there is the first use that makes the thread register this destructor).
struct SlotLease {
  CountSlot* slot = nullptr;
  SlotLease() noexcept = default;
  SlotLease(const SlotLease&) = delete;
  SlotLease& operator=(const SlotLease&) = delete;
  ~SlotLease() {
    t_slot = &g_shared_slot;
    if (slot != nullptr) slot->owned.store(false, std::memory_order_release);
    slot = nullptr;
  }
};
thread_local SlotLease t_lease;

ENGINE_NO_INLINE CountSlot* claim_count_slot() noexcept {
  for (u32 i = 0; i < k_count_slots; ++i) {
    CountSlot& slot = g_count_slots[i];
    if (slot.owned.load(std::memory_order_relaxed)) continue;
    bool expected = false;
    if (slot.owned.compare_exchange_strong(expected, true, std::memory_order_acquire,
                                           std::memory_order_relaxed)) {
      // Raised before this thread's first count lands in the slot, so the thread's own next read
      // includes it; another thread's read may miss a count made since, as it may miss any.
      u32 used = g_slots_used.load(std::memory_order_relaxed);
      while (used < i + 1 &&
             !g_slots_used.compare_exchange_weak(used, i + 1, std::memory_order_relaxed)) {
      }
      t_lease.slot = &slot;
      t_slot = &slot;
      return &slot;
    }
  }
  t_slot = &g_shared_slot;
  return &g_shared_slot;
}

void bump_count(std::atomic<u64> CountSlot::* word) noexcept {
  CountSlot* slot = t_slot;
  if (slot == nullptr) [[unlikely]]
    slot = claim_count_slot();
  std::atomic<u64>& c = slot->*word;
  if (slot == &g_shared_slot) {
    c.fetch_add(1, std::memory_order_relaxed);
  } else {
    c.store(c.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
  }
}

struct Counts {
  u64 allocations = 0;
  u64 frees = 0;
};

// Each word read once, relaxed: not one instant across the threads, but every word only grows, so
// two reads by one thread never go backwards, and a thread's own allocations are in its next read.
Counts sum_counts() noexcept {
  Counts c;
  const u32 used = g_slots_used.load(std::memory_order_relaxed);
  for (u32 i = 0; i < used; ++i) {
    c.allocations += g_count_slots[i].allocations.load(std::memory_order_relaxed);
    c.frees += g_count_slots[i].frees.load(std::memory_order_relaxed);
  }
  c.allocations += g_shared_slot.allocations.load(std::memory_order_relaxed);
  c.frees += g_shared_slot.frees.load(std::memory_order_relaxed);
  return c;
}

// The calling thread's own count: a plain increment, no atomic, since only its thread writes it.
thread_local u64 t_allocations = 0;

#if ENGINE_DEBUG
thread_local AllocationSite* t_sites = nullptr;
thread_local u32 t_site_capacity = 0;
thread_local u64 t_sites_dropped = 0;
thread_local bool t_capture_paused = false;

void capture_allocation(usize bytes) noexcept {
  if (t_sites == nullptr || t_capture_paused) return;
  void* stack[16]{};
#if ENGINE_PLATFORM_WINDOWS
  const u32 depth = ::CaptureStackBackTrace(1, 16, stack, nullptr);
#else
  const u32 depth = static_cast<u32>(::backtrace(stack, 16));
#endif
  for (u32 i = 0; i < t_site_capacity; ++i) {
    AllocationSite& site = t_sites[i];
    if (site.count == 0) {
      std::memcpy(&site.stack, &stack, sizeof(stack));
      site.depth = depth;
    } else if (site.depth != depth || std::memcmp(&site.stack, &stack, sizeof(stack)) != 0) {
      continue;
    }
    ++site.count;
    site.bytes += bytes;
    return;
  }
  ++t_sites_dropped;
}
#endif

#if ENGINE_MEMORY_TRACKING

// The spin-wait hint, here rather than `platform::pause_cpu` because `platform` depends on this
// module: the same instruction (PAUSE on x86-64; a compiler barrier elsewhere, as platform's).
void spin_pause() noexcept {
#if defined(_M_X64) || defined(__x86_64__)
  _mm_pause();
#else
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

// A tag's totals, one cache line each (T254; memory.md, "What an allocation writes, and where"):
// two tags' counters on one line made every allocation under one invalidate the other's.
struct alignas(64) AtomicStats {
  std::atomic<u64> bytes_current{0};
  std::atomic<u64> bytes_peak{0};
  std::atomic<u64> allocation_count{0};
  std::atomic<u64> free_count{0};

  void record_allocation(usize bytes) noexcept {
    const u64 now = bytes_current.fetch_add(bytes, std::memory_order_relaxed) + bytes;
    allocation_count.fetch_add(1, std::memory_order_relaxed);
    u64 peak = bytes_peak.load(std::memory_order_relaxed);
    while (now > peak && !bytes_peak.compare_exchange_weak(peak, now, std::memory_order_relaxed)) {
    }
  }
  void record_free(usize bytes) noexcept {
    bytes_current.fetch_sub(bytes, std::memory_order_relaxed);
    free_count.fetch_add(1, std::memory_order_relaxed);
  }
  Stats snapshot() const noexcept {
    return Stats{bytes_current.load(std::memory_order_relaxed),
                 bytes_peak.load(std::memory_order_relaxed),
                 allocation_count.load(std::memory_order_relaxed),
                 free_count.load(std::memory_order_relaxed)};
  }
};

AtomicStats g_tag_stats[k_max_tags];

// Pointer -> (bytes, tag) table so a free can be attributed to the tag that allocated it,
// wherever it happens. Sharded open addressing with linear probing and backward-shift
// deletion. Its own storage comes straight from the backend and is never tracked.
struct TrackEntry {
  void* ptr = nullptr;
  usize bytes = 0;
  TagId tag;
};

// One cache line a shard (T254): two shards on a line made a lock taken in one invalidate the
// other's. The lock is a test-and-test-and-set with the spin hint: a waiter reads the flag, which
// shares the line, and tries the exchange only once it reads free, where a bare exchange loop
// took the line exclusive on every turn and slowed the holder's own unlock.
class alignas(64) Shard {
 public:
  void lock() noexcept {
    while (locked_.exchange(true, std::memory_order_acquire)) {
      while (locked_.load(std::memory_order_relaxed))
        spin_pause();
    }
  }
  void unlock() noexcept { locked_.store(false, std::memory_order_release); }

  void insert(void* p, usize bytes, TagId tag) noexcept {
    if ((count_ + 1) * 4 > capacity_ * 3) grow();
    u32 i = index_of(p);
    while (entries_[i].ptr != nullptr)
      i = (i + 1) & mask();
    entries_[i] = TrackEntry{p, bytes, tag};
    ++count_;
  }

  bool remove(void* p, TrackEntry& out) noexcept {
    if (capacity_ == 0) return false;
    u32 i = index_of(p);
    while (entries_[i].ptr != p) {
      if (entries_[i].ptr == nullptr) return false;
      i = (i + 1) & mask();
    }
    out = entries_[i];
    // Backward shift: pull later entries in the run back over the hole when their ideal
    // position allows it.
    u32 hole = i;
    u32 k = (i + 1) & mask();
    while (entries_[k].ptr != nullptr) {
      const u32 ideal = index_of(entries_[k].ptr);
      if (((k - ideal) & mask()) >= ((k - hole) & mask())) {
        entries_[hole] = entries_[k];
        hole = k;
      }
      k = (k + 1) & mask();
    }
    entries_[hole] = TrackEntry{};
    --count_;
    return true;
  }

 private:
  u32 mask() const noexcept { return capacity_ - 1; }
  u32 index_of(void* p) const noexcept {
    return static_cast<u32>(mix64(static_cast<u64>(reinterpret_cast<usize>(p)) >> 6) >> shift_);
  }
  void grow() noexcept {
    const u32 new_capacity = capacity_ == 0 ? 1024 : capacity_ * 2;
    auto* new_entries = static_cast<TrackEntry*>(
        backend_allocate(sizeof(TrackEntry) * new_capacity, alignof(TrackEntry)));
    ENGINE_VERIFY(new_entries != nullptr, "memory tracker allocation failed");
    std::memset(static_cast<void*>(new_entries), 0, sizeof(TrackEntry) * new_capacity);
    TrackEntry* old_entries = entries_;
    const u32 old_capacity = capacity_;
    entries_ = new_entries;
    capacity_ = new_capacity;
    shift_ = static_cast<u8>(64 - std::countr_zero(new_capacity));
    count_ = 0;
    for (u32 i = 0; i < old_capacity; ++i) {
      if (old_entries[i].ptr != nullptr)
        insert(old_entries[i].ptr, old_entries[i].bytes, old_entries[i].tag);
    }
    backend_free(old_entries);
  }

  std::atomic<bool> locked_{false};
  TrackEntry* entries_ = nullptr;
  u32 capacity_ = 0;
  u32 count_ = 0;
  u8 shift_ = 64;
};

constexpr usize k_shards = 64;
Shard g_shards[k_shards];

Shard& shard_for(void* p) noexcept {
  return g_shards[mix64(static_cast<u64>(reinterpret_cast<usize>(p))) & (k_shards - 1)];
}

#endif  // ENGINE_MEMORY_TRACKING

// --- the large-allocation log ---------------------------------------------------------------

std::atomic<bool> g_large_on{false};
std::atomic<usize> g_large_floor{k_large_allocation_bytes};
std::atomic<bool> g_large_lock{false};
LargeAllocation g_large[k_large_allocation_slots];
u32 g_large_count = 0;  // under g_large_lock; live entries are [0, count)
std::atomic<u64> g_large_dropped{0};

void large_lock() noexcept {
  while (g_large_lock.exchange(true, std::memory_order_acquire)) {
  }
}
void large_unlock() noexcept { g_large_lock.store(false, std::memory_order_release); }

// The sampler under the floor (large_allocations.h, `set_allocation_sampling`).
std::atomic<usize> g_sample_interval{0};
thread_local i64 t_sample_countdown = 0;
thread_local u64 t_sample_state = 0;
constexpr u32 k_sample_filter_bits = u32{1} << 24;  // 2 MiB of static bits, never allocated
std::atomic<u64> g_sample_filter[k_sample_filter_bits / 64];

u32 sample_filter_bit(const void* p) noexcept {
  const u64 a = static_cast<u64>(reinterpret_cast<usize>(p)) >> 4;
  return static_cast<u32>((a * 0x9E3779B97F4A7C15ull) >> 40);  // the top 24 bits
}

// A gap uniform in [interval/2, 3·interval/2): xorshift64, seeded once per thread.
i64 sample_gap(usize interval) noexcept {
  if (t_sample_state == 0)
    t_sample_state =
        0x2545F4914F6CDD1Dull ^ static_cast<u64>(reinterpret_cast<usize>(&t_sample_state));
  u64 x = t_sample_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  t_sample_state = x;
  return static_cast<i64>(interval / 2 + x % (interval > 0 ? interval : 1));
}

void record_large(void* p, usize bytes, u64 weight) noexcept {
  LargeAllocation entry{};
  entry.address = static_cast<u64>(reinterpret_cast<usize>(p));
  entry.bytes = bytes;
  entry.weight = weight;
  entry.tag = t_current_tag;
#if ENGINE_PLATFORM_WINDOWS
  entry.depth = ::CaptureStackBackTrace(2, k_large_allocation_frames, entry.stack, nullptr);
#else
  const int depth = ::backtrace(entry.stack, static_cast<int>(k_large_allocation_frames));
  entry.depth = static_cast<u16>(depth > 0 ? depth : 0);
#endif
  large_lock();
  if (g_large_count < k_large_allocation_slots) {
    g_large[g_large_count++] = entry;
  } else {
    g_large_dropped.fetch_add(1, std::memory_order_relaxed);
  }
  large_unlock();
}

bool forget_large(void* p) noexcept {
  const u64 address = static_cast<u64>(reinterpret_cast<usize>(p));
  bool found = false;
  large_lock();
  for (u32 i = 0; i < g_large_count; ++i) {
    if (g_large[i].address != address) continue;
    g_large[i] = g_large[--g_large_count];
    found = true;
    break;
  }
  large_unlock();
  return found;
}

void maybe_sample(void* p, usize bytes, usize interval) noexcept {
  t_sample_countdown -= static_cast<i64>(bytes);
  if (t_sample_countdown > 0) return;
  t_sample_countdown += sample_gap(interval);
  if (t_sample_countdown <= 0) t_sample_countdown = sample_gap(interval);
  const u32 bit = sample_filter_bit(p);
  g_sample_filter[bit / 64].fetch_or(u64{1} << (bit % 64), std::memory_order_relaxed);
  record_large(p, bytes, interval);
}

void forget_sampled(void* p) noexcept {
  const u32 bit = sample_filter_bit(p);
  const u64 mask = u64{1} << (bit % 64);
  if ((g_sample_filter[bit / 64].load(std::memory_order_relaxed) & mask) == 0) return;
  // A cleared bit another live sample shares leaves that sample in the table when it is freed:
  // with 16,384 entries over 2^24 bits a rare overcount, which the report's totals bound.
  if (forget_large(p)) g_sample_filter[bit / 64].fetch_and(~mask, std::memory_order_relaxed);
}

}  // namespace

void set_large_allocation_log(bool on) noexcept {
  g_large_on.store(on, std::memory_order_relaxed);
  if (on) return;
  large_lock();
  g_large_count = 0;
  large_unlock();
}

bool large_allocation_log() noexcept { return g_large_on.load(std::memory_order_relaxed); }

void set_large_allocation_floor(usize bytes) noexcept {
  large_lock();
  g_large_floor.store(bytes < k_large_allocation_min_bytes ? k_large_allocation_min_bytes : bytes,
                      std::memory_order_relaxed);
  g_large_count = 0;
  large_unlock();
}

usize large_allocation_floor() noexcept { return g_large_floor.load(std::memory_order_relaxed); }

void set_allocation_sampling(usize interval_bytes) noexcept {
  large_lock();
  g_sample_interval.store(interval_bytes, std::memory_order_relaxed);
  g_large_count = 0;
  for (std::atomic<u64>& word : g_sample_filter)
    word.store(0, std::memory_order_relaxed);
  large_unlock();
}

usize allocation_sampling() noexcept { return g_sample_interval.load(std::memory_order_relaxed); }

u32 large_allocations(LargeAllocation* out, u32 capacity) noexcept {
  large_lock();
  const u32 count = g_large_count;
  for (u32 i = 0; i < count && i < capacity; ++i)
    out[i] = g_large[i];
  large_unlock();
  return count;
}

u64 large_allocations_dropped() noexcept { return g_large_dropped.load(std::memory_order_relaxed); }

// --- tags -----------------------------------------------------------------------------------

TagId register_tag(const char* name) {
  ENGINE_VERIFY(name != nullptr, "register_tag: name must be non-empty");
  ENGINE_VERIFY(name[0] != '\0', "register_tag: name must be non-empty");
  const std::lock_guard<std::mutex> lock(g_tag_mutex);
  ensure_untagged_registered();
  const u16 count = g_tag_count.load(std::memory_order_relaxed);
  for (u16 i = 0; i < count; ++i) {
    if (std::strncmp(g_tag_names[i].text, name, sizeof(TagName::text) - 1) == 0) return TagId{i};
  }
  ENGINE_VERIFY(count < k_max_tags, "register_tag: k_max_tags exceeded; raise the budget");
  copy_name(g_tag_names[count].text, sizeof(TagName::text), name);
  g_tag_count.store(static_cast<u16>(count + 1), std::memory_order_release);
  return TagId{count};
}

const char* tag_name(TagId tag) noexcept {
  if (tag.value == 0) return "untagged";  // before any module registered a tag, too
  if (tag.value >= g_tag_count.load(std::memory_order_acquire)) return "<unregistered>";
  return g_tag_names[tag.value].text;
}

u16 tag_count() noexcept {
  const u16 count = g_tag_count.load(std::memory_order_acquire);
  return count == 0 ? 1 : count;  // the untagged tag always exists conceptually
}

TagId current_tag() noexcept { return t_current_tag; }

TagScope::TagScope(TagId tag) noexcept : previous_(t_current_tag) { t_current_tag = tag; }
TagScope::~TagScope() { t_current_tag = previous_; }

// --- statistics -----------------------------------------------------------------------------

Stats stats([[maybe_unused]] TagId tag) noexcept {
#if ENGINE_MEMORY_TRACKING
  if (tag.value >= k_max_tags) return Stats{};
  return g_tag_stats[tag.value].snapshot();
#else
  return Stats{};
#endif
}

Stats total_stats() noexcept {
  const Counts counts = sum_counts();
  return Stats{g_total_bytes.current.load(std::memory_order_relaxed),
               g_total_bytes.peak.load(std::memory_order_relaxed), counts.allocations,
               counts.frees};
}

bool tracking_enabled() noexcept { return ENGINE_MEMORY_TRACKING != 0; }

u64 allocation_counter() noexcept { return sum_counts().allocations; }

u64 allocations_on_thread() noexcept { return t_allocations; }

#if ENGINE_DEBUG
void begin_allocation_capture(AllocationSite* sites, u32 capacity) noexcept {
  ENGINE_ASSERT(t_sites == nullptr, "allocation captures cannot nest");
  for (u32 i = 0; i < capacity; ++i)
    sites[i] = AllocationSite{};
  t_sites = sites;
  t_site_capacity = capacity;
  t_sites_dropped = 0;
  t_capture_paused = false;
}

bool pause_allocation_capture(bool paused) noexcept {
  const bool previous = t_capture_paused;
  t_capture_paused = paused;
  return previous;
}

void print_allocation_capture() noexcept {
#if ENGINE_PLATFORM_WINDOWS
  std::fprintf(stderr, "allocation image base=%p\n",
               static_cast<void*>(::GetModuleHandleW(nullptr)));
#endif
  for (u32 i = 0; i < t_site_capacity && t_sites[i].count != 0; ++i) {
    const AllocationSite& site = t_sites[i];
    std::fprintf(stderr, "allocation site count=%llu bytes=%llu stack=",
                 static_cast<unsigned long long>(site.count),
                 static_cast<unsigned long long>(site.bytes));
    for (u32 s = 0; s < site.depth; ++s)
      std::fprintf(stderr, "%s%p", s == 0 ? "" : ",", site.stack[s]);
    std::fprintf(stderr, "\n");
#if ENGINE_PLATFORM_LINUX
    // Also print module-relative offsets for PIE executables, usable after the process exits.
    ::backtrace_symbols_fd(site.stack, static_cast<int>(site.depth), 2);
#endif
  }
  if (t_sites_dropped != 0)
    std::fprintf(stderr, "allocation sites truncated: %llu allocations\n",
                 static_cast<unsigned long long>(t_sites_dropped));
}

u64 end_allocation_capture() noexcept {
  t_sites = nullptr;
  return t_sites_dropped;
}
#endif

// --- allocation -----------------------------------------------------------------------------

void* try_allocate(usize bytes, usize align) noexcept {
  ENGINE_ASSERT(std::has_single_bit(align), "allocate: alignment must be a power of two");
  if (bytes == 0) bytes = 1;
  void* p = backend_allocate(bytes, align);
  if (p == nullptr) return nullptr;

  bump_count(&CountSlot::allocations);
  ++t_allocations;
#if ENGINE_DEBUG
  capture_allocation(bytes);
#endif
  g_total_bytes.add(bytes);
#if ENGINE_MEMORY_TRACKING
  const TagId tag = t_current_tag;
  g_tag_stats[tag.value].record_allocation(bytes);
  Shard& shard = shard_for(p);
  shard.lock();
  shard.insert(p, bytes, tag);
  shard.unlock();
#endif
  if (bytes >= k_large_allocation_min_bytes && g_large_on.load(std::memory_order_relaxed) &&
      bytes >= g_large_floor.load(std::memory_order_relaxed))
    record_large(p, bytes, bytes);
  else if (const usize interval = g_sample_interval.load(std::memory_order_relaxed);
           interval != 0 && g_large_on.load(std::memory_order_relaxed))
    maybe_sample(p, bytes, interval);
  return p;
}

void* allocate(usize bytes, usize align) {
  void* p = try_allocate(bytes, align);
  ENGINE_VERIFY(p != nullptr, "out of memory");
  return p;
}

void deallocate(void* p, usize bytes, [[maybe_unused]] usize align) noexcept {
  if (p == nullptr) return;
  if (bytes == 0) bytes = 1;
#if ENGINE_MEMORY_TRACKING
  TrackEntry entry{};
  Shard& shard = shard_for(p);
  shard.lock();
  const bool found = shard.remove(p, entry);
  shard.unlock();
  ENGINE_ASSERT(found, "deallocate: pointer was not allocated through mem::allocate");
  if (found) {
    ENGINE_ASSERT(entry.bytes == bytes, "deallocate: size does not match the allocation");
    g_tag_stats[entry.tag.value].record_free(entry.bytes);
    bytes = entry.bytes;
  }
#endif
  if (bytes >= k_large_allocation_min_bytes && g_large_on.load(std::memory_order_relaxed) &&
      bytes >= g_large_floor.load(std::memory_order_relaxed))
    (void)forget_large(p);
  else if (g_sample_interval.load(std::memory_order_relaxed) != 0)
    forget_sampled(p);
  g_total_bytes.sub(bytes);
  bump_count(&CountSlot::frees);
  backend_free(p);
}

}  // namespace engine::mem
