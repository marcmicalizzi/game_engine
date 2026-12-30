#include "raster_path.h"

#include <core/containers/vector.h>
#include <core/platform/address_space.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/resources.h>

#include <doctest/doctest.h>

#include <cstring>
#include <string>

using namespace engine;

// What the device holds (gfx.md, "What the device holds"), and the question the memory report
// exists for (docs/experiments/memory-commit-accounting.md): when the engine puts a known size on
// the GPU, how much does the *process* commit for it? A device-local buffer of 512 MiB is uploaded
// (through the staging buffer `upload_buffer` makes and frees) and a host-visible one of 256 MiB is
// made; the allocator's report must see both, and the process's commit charge and private memory
// before and after each are printed, because that is the driver's system-memory backing — the
// number the experiment page's table needs and no assertion can pin across drivers.

namespace {

constexpr u64 k_mib = 1024ull * 1024ull;

f64 mib_delta(u64 after, u64 before) {
  return (static_cast<f64>(after) - static_cast<f64>(before)) / static_cast<f64>(k_mib);
}

u64 private_committed(const platform::AddressSpaceReport& r) {
  return r.kinds[static_cast<u32>(platform::RegionKind::private_memory)].committed;
}
u64 private_resident(const platform::AddressSpaceReport& r) {
  return r.kinds[static_cast<u32>(platform::RegionKind::private_memory)].resident;
}

// The largest device-local heap as the driver and the allocator give it, past `Device`.
struct LargestHeap {
  u32 device_local_heaps = 0;
  u64 budget = 0;
  u64 used = 0;
  u64 free = 0;
  u64 host_budget = 0;  // every heap that is not device-local, summed (R550)
  u64 host_used = 0;
  bool operator==(const LargestHeap&) const = default;
};

LargestHeap largest_heap(const gfx::Device& device) {
  VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
  budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
  VkPhysicalDeviceMemoryProperties2 properties{};
  properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
  if (device.features().memory_budget) properties.pNext = &budget;
  vkGetPhysicalDeviceMemoryProperties2(device.handles().physical, &properties);
  VmaBudget held[VK_MAX_MEMORY_HEAPS] = {};
  vmaGetHeapBudgets(device.handles().allocator, held);
  const VkPhysicalDeviceMemoryProperties& memory = properties.memoryProperties;
  LargestHeap out;
  u64 size = 0;
  for (u32 i = 0; i < memory.memoryHeapCount; ++i) {
    if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
      out.host_budget += budget.heapBudget[i];  // zeros where the extension did not fill them
      out.host_used += budget.heapUsage[i];
      continue;
    }
    ++out.device_local_heaps;
    if (memory.memoryHeaps[i].size <= size) continue;
    size = memory.memoryHeaps[i].size;
    out.budget = budget.heapBudget[i];
    out.used = budget.heapUsage[i];
    out.free = held[i].statistics.blockBytes - held[i].statistics.allocationBytes;
  }
  return out;
}

}  // namespace

TEST_CASE("gfx: the device memory report counts what is put on the device and in host memory") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  std::string error;

  gfx::DeviceMemoryReport r0;
  REQUIRE(gfx::device_memory_report(device, r0));
  CHECK(r0.valid);
  platform::AddressSpaceReport a0;
  REQUIRE(platform::walk_address_space(a0));

  constexpr u64 k_device = 512 * k_mib;
  gfx::BufferResource local;
  {
    Vector<u8> data;
    data.resize(static_cast<u32>(k_device));
    std::memset(data.data(), 0x5a, k_device);
    REQUIRE_MESSAGE(
        gfx::upload_buffer(device, data.data(), k_device, gfx::BufferUsage::Storage, local, &error),
        error);
  }
  device.wait_idle();
  gfx::DeviceMemoryReport r1;
  REQUIRE(gfx::device_memory_report(device, r1));
  platform::AddressSpaceReport a1;
  REQUIRE(platform::walk_address_space(a1));
  CHECK(r1.device_local_block_bytes >= r0.device_local_block_bytes + k_device);
  CHECK(r1.device_local_allocation_bytes >= r0.device_local_allocation_bytes + k_device);
  MESSAGE("512 MiB uploaded to a device-local buffer: process commit "
          << mib_delta(a1.process_commit, a0.process_commit) << " MiB, private "
          << mib_delta(private_committed(a1), private_committed(a0)) << " MiB (resident "
          << mib_delta(private_resident(a1), private_resident(a0)) << " MiB), device-local blocks "
          << mib_delta(r1.device_local_block_bytes, r0.device_local_block_bytes)
          << " MiB, driver usage "
          << mib_delta(r1.device_local_usage_bytes, r0.device_local_usage_bytes) << " MiB");

  constexpr u64 k_host = 256 * k_mib;
  gfx::BufferResource host;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, k_host, gfx::BufferUsage::TransferSrc, true, host, &error), error);
  gfx::DeviceMemoryReport r2;
  REQUIRE(gfx::device_memory_report(device, r2));
  platform::AddressSpaceReport a2;
  REQUIRE(platform::walk_address_space(a2));
  CHECK(r2.host_block_bytes >= r1.host_block_bytes + k_host);
  CHECK(r2.host_allocation_bytes >= r1.host_allocation_bytes + k_host);
  MESSAGE("a 256 MiB host-visible buffer made and not written: process commit "
          << mib_delta(a2.process_commit, a1.process_commit) << " MiB, private "
          << mib_delta(private_committed(a2), private_committed(a1)) << " MiB, mapped "
          << mib_delta(a2.kinds[static_cast<u32>(platform::RegionKind::mapped_file)].committed,
                       a1.kinds[static_cast<u32>(platform::RegionKind::mapped_file)].committed)
          << " MiB (resident " << mib_delta(private_resident(a2), private_resident(a1))
          << " MiB private)");

  gfx::destroy_buffer(device, host);
  gfx::destroy_buffer(device, local);
}

// R495: the largest device-local heap's own figures beside the sums, which is what an image the
// size of the target is asked of. Red with another heap's figures read, or on a card with more than
// one device-local heap the sums'. The driver's estimate may move between two reads, so `Device`'s
// is held to a second reading only between two of those that agree. How far the usage moves is the
// driver's to say, so it is printed.
TEST_CASE("gfx: the memory budget gives the largest device-local heap alone") {
  gfx::Device device;
  if (!gfx_test::open_device(device)) return;
  std::string error;
  gfx::BufferResource small;  // a block with room left in it, where the allocator makes one
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, 64 * 1024, gfx::BufferUsage::Storage, false, small, &error),
      error);
  gfx::MemoryBudget before;
  LargestHeap read;
  bool steady = false;
  for (u32 i = 0; i < 16 && !steady; ++i) {
    read = largest_heap(device);
    REQUIRE(device.memory_budget(before));
    steady = read == largest_heap(device);
  }
  REQUIRE(read.device_local_heaps > 0);
  MESSAGE(read.device_local_heaps << " device-local heaps; the largest has "
                                  << before.heap_free_bytes / k_mib << " MiB free in its blocks");
  CHECK(before.heap_free_bytes == read.free);
  if (steady) {
    CHECK(before.heap_budget_bytes == read.budget);
    CHECK(before.heap_used_bytes == read.used);
    CHECK(before.host_budget_bytes == read.host_budget);
    CHECK(before.host_used_bytes == read.host_used);
  } else {
    MESSAGE("part skipped: the driver's figures: they moved between every two reads");
  }
  CHECK(before.valid == device.features().memory_budget);
  CHECK(before.heap_budget_bytes <= before.budget_bytes);
  CHECK(before.heap_used_bytes <= before.used_bytes);
  CHECK((before.heap_budget_bytes > 0) == before.valid);
  constexpr u64 k_bytes = 300 * k_mib;
  gfx::BufferResource made;
  REQUIRE_MESSAGE(
      gfx::create_buffer(device, k_bytes, gfx::BufferUsage::Storage, false, made, &error), error);
  gfx::MemoryBudget after;
  REQUIRE(device.memory_budget(after));
  gfx::DeviceMemoryReport report;
  REQUIRE(gfx::device_memory_report(device, report));
  // Every byte in a block and in no allocation, of all device-local heaps, is at least this one's.
  CHECK(after.heap_free_bytes <=
        report.device_local_block_bytes - report.device_local_allocation_bytes);
  if (before.valid) {
    MESSAGE("300 MiB made: the largest heap's usage moved "
            << mib_delta(after.heap_used_bytes, before.heap_used_bytes) << " MiB of a budget of "
            << after.heap_budget_bytes / k_mib << " MiB");
  } else {
    MESSAGE("no memory budget on this device: only the heaps' size is known");
  }
  gfx::destroy_buffer(device, made);
  gfx::destroy_buffer(device, small);
}

// W51-6 (gfx.md, "What the device holds"): the log's events are every make and free in order, a
// free carrying its make's size and stack, and turning the log on empties them. No device: the
// log's own entry points, with keys no allocation has.
TEST_CASE("gfx: the large-buffer log keeps its makes and frees in order") {
  gfx::set_large_buffer_floor(gfx::k_large_buffer_bytes);
  gfx::set_large_buffer_log(true);
  REQUIRE(gfx::large_buffer_log_started_ns() != 0);
  constexpr u64 k_a = 0x1000, k_b = 0x2000;
  gfx::detail::note_large_buffer(k_a, 32 * k_mib, false);
  gfx::detail::note_large_buffer(k_b, 48 * k_mib, true);
  gfx::detail::forget_large_buffer(k_a);
  gfx::detail::forget_large_buffer(0x3000);  // never made: no event
  Vector<gfx::LargeBufferEvent> events;
  events.resize(8);
  const u32 kept = gfx::large_buffer_events(events.data(), 8);
  REQUIRE(kept == 3);
  CHECK(events[0].made);
  CHECK(events[0].bytes == 32 * k_mib);
  CHECK_FALSE(events[0].host_visible);
  CHECK(events[1].made);
  CHECK(events[1].host_visible);
  CHECK_FALSE(events[2].made);
  CHECK(events[2].bytes == 32 * k_mib);
  CHECK(events[2].depth == events[0].depth);
  CHECK(std::memcmp(events[2].stack, events[0].stack, sizeof(void*) * events[0].depth) == 0);
  CHECK(events[0].ns >= gfx::large_buffer_log_started_ns());
  CHECK(events[1].ns >= events[0].ns);
  CHECK(events[2].ns >= events[1].ns);
  CHECK(gfx::large_buffer_events_dropped() == 0);
  gfx::detail::forget_large_buffer(k_b);
  gfx::set_large_buffer_log(true);  // on again: a new log
  CHECK(gfx::large_buffer_events(events.data(), 8) == 0);
  gfx::set_large_buffer_log(false);
  CHECK(gfx::large_buffer_log_started_ns() == 0);
}

// W51-5b: a make past the full table is in no event, so every make the events hold has the free
// that ends it. Until W51-5b the make was recorded and its free, which the table could not find,
// was not, and the events' live bytes rose without end past the table's buffers.
TEST_CASE("gfx: the large-buffer log records no make whose free it cannot record") {
  gfx::set_large_buffer_floor(gfx::k_large_buffer_bytes);
  gfx::set_large_buffer_log(true);
  constexpr u32 k_made = gfx::k_large_buffer_slots + 2;
  constexpr u64 k_key = 0x100000;
  for (u32 i = 0; i < k_made; ++i)
    gfx::detail::note_large_buffer(k_key + i, 4 * k_mib, false);
  for (u32 i = 0; i < k_made; ++i)
    gfx::detail::forget_large_buffer(k_key + i);
  Vector<gfx::LargeBufferEvent> events;
  events.resize(gfx::k_large_buffer_events);
  const u32 kept = gfx::large_buffer_events(events.data(), gfx::k_large_buffer_events);
  i64 live = 0;
  u32 made = 0;
  for (u32 i = 0; i < kept; ++i) {
    live += events[i].made ? static_cast<i64>(events[i].bytes) : -static_cast<i64>(events[i].bytes);
    made += events[i].made ? 1u : 0u;
  }
  CHECK(made == gfx::k_large_buffer_slots);
  CHECK(kept == 2 * gfx::k_large_buffer_slots);
  CHECK(live == 0);
  CHECK(gfx::large_buffer_events_dropped() == 0);
  gfx::set_large_buffer_log(false);
}
