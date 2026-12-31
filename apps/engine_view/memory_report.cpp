// `--memory-report` (memory_report.h; docs/subsystems/apps.md, "--memory-report: where the commit
// is"; the numbers it found are docs/experiments/memory-commit-accounting.md).
#include "memory_report.h"

#include <core/containers/vector.h>
#include <core/log/log.h>
#include <core/memory/large_allocations.h>
#include <core/memory/memory.h>
#include <core/platform/address_space.h>
#include <core/time/time.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <systems/renderer/gpu_scene.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace engine::view {

ENGINE_LOG_CATEGORY_DEFINE(log_view_memory, "view.memory");

namespace {

// Resident samples per large allocation: a 1 GiB block is 262,144 pages, so 512 samples give its
// touched share to about a fifth of a percent of the block.
constexpr u32 k_samples_per_block = 512;
// The sites (distinct call stacks) the report lists, largest untouched first.
// Every site at the default 16 MiB floor, and at a 1 MiB floor (`--memory-report-floor-mib`, W51-2)
// enough that a fully resident site, which sorts last by untouched bytes, is still listed.
constexpr u32 k_sites_listed = 400;

f64 mib(u64 bytes) { return std::round(static_cast<f64>(bytes) / (1024.0 * 1024.0) * 10.0) / 10.0; }

// A return address as `module+0xoffset`: symbolized afterwards against the module's debug
// information (cdb `ln`, addr2line), because loading symbols in the process would move the very
// numbers the report is about.
std::string frame_name(void* address) {
  char text[320];
#if defined(_WIN32)
  HMODULE module = nullptr;
  if (::GetModuleHandleExA(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          static_cast<LPCSTR>(address), &module) &&
      module != nullptr) {
    char path[MAX_PATH] = {};
    ::GetModuleFileNameA(module, path, MAX_PATH);
    const char* base = std::strrchr(path, '\\');
    base = base != nullptr ? base + 1 : path;
    std::snprintf(text, sizeof(text), "%s+0x%llx", base,
                  static_cast<unsigned long long>(reinterpret_cast<usize>(address) -
                                                  reinterpret_cast<usize>(module)));
    return text;
  }
#else
  Dl_info info{};
  if (::dladdr(address, &info) != 0 && info.dli_fname != nullptr) {
    const char* base = std::strrchr(info.dli_fname, '/');
    base = base != nullptr ? base + 1 : info.dli_fname;
    std::snprintf(text, sizeof(text), "%s+0x%llx", base,
                  static_cast<unsigned long long>(reinterpret_cast<usize>(address) -
                                                  reinterpret_cast<usize>(info.dli_fbase)));
    return text;
  }
#endif
  std::snprintf(text, sizeof(text), "0x%llx",
                static_cast<unsigned long long>(reinterpret_cast<usize>(address)));
  return text;
}

JsonValue stack_json(const mem::LargeAllocation& a) {
  JsonValue out = JsonValue::array();
  for (u32 i = 0; i < a.depth; ++i)
    out.push_back(frame_name(a.stack[i]));
  return out;
}

bool same_stack(const mem::LargeAllocation& a, const mem::LargeAllocation& b) {
  return a.depth == b.depth && std::memcmp(a.stack, b.stack, sizeof(void*) * a.depth) == 0;
}

struct Site {
  u32 first = 0;  // an allocation with this stack, in the copied table
  u32 count = 0;
  u64 bytes = 0;
  u64 resident = 0;
};

JsonValue kind_json(const platform::RegionKindTotals& k) {
  JsonValue out = JsonValue::object();
  out.set("committed_mib", mib(k.committed));
  out.set("resident_mib", mib(k.resident));
  out.set("untouched_mib", mib(k.committed > k.resident ? k.committed - k.resident : 0));
  out.set("reserved_only_mib", mib(k.reserved_only));
  out.set("allocations", k.allocations);
  return out;
}

JsonValue owner_json(const char* name, u64 committed, u64 used, const char* note) {
  JsonValue out = JsonValue::object();
  out.set("name", name);
  out.set("committed_mib", mib(committed));
  out.set("used_mib", mib(used));
  out.set("note", note);
  return out;
}

JsonValue snapshot(const char* when, const gfx::Device* device) {
  const i64 t0 = time::monotonic_ns();
  platform::AddressSpaceReport walk;
  (void)platform::walk_address_space(walk);
  platform::HeapTotals heaps;
  (void)platform::heap_totals(heaps);
  gfx::DeviceMemoryReport gpu;
  if (device != nullptr) (void)gfx::device_memory_report(*device, gpu);
  const mem::Stats heap = mem::total_stats();

  // The live large allocations, each with its resident estimate, summed by call stack.
  Vector<mem::LargeAllocation> large;
  large.resize(mem::k_large_allocation_slots);
  const u32 live = mem::large_allocations(large.data(), mem::k_large_allocation_slots);
  const u32 copied = live < mem::k_large_allocation_slots ? live : mem::k_large_allocation_slots;
  Vector<u64> resident;
  resident.resize(copied);
  u64 large_bytes = 0, large_resident = 0;
  Vector<Site> sites;
  for (u32 i = 0; i < copied; ++i) {
    const mem::LargeAllocation& a = large[i];
    resident[i] = platform::resident_estimate(reinterpret_cast<const void*>(a.address), a.bytes,
                                              k_samples_per_block);
    // A sampled block stands for `weight` bytes (`mem::set_allocation_sampling`): its resident
    // share is scaled to them.
    const u64 weight = a.weight != 0 ? a.weight : a.bytes;
    if (weight != a.bytes && a.bytes != 0)
      resident[i] = static_cast<u64>(static_cast<f64>(resident[i]) * static_cast<f64>(weight) /
                                     static_cast<f64>(a.bytes));
    large_bytes += weight;
    large_resident += resident[i];
    u32 s = 0;
    while (s < sites.size() && !same_stack(large[sites[s].first], a))
      ++s;
    if (s == sites.size()) sites.push_back(Site{i, 0, 0, 0});
    sites[s].count += 1;
    sites[s].bytes += weight;
    sites[s].resident += resident[i];
  }
  // Largest untouched first (a short list: an insertion sort is plenty).
  for (u32 i = 1; i < sites.size(); ++i) {
    for (u32 j = i;
         j > 0 && sites[j - 1].bytes - sites[j - 1].resident < sites[j].bytes - sites[j].resident;
         --j) {
      const Site t = sites[j];
      sites[j] = sites[j - 1];
      sites[j - 1] = t;
    }
  }

  JsonValue out = JsonValue::object();
  out.set("when", when);
  JsonValue process = JsonValue::object();
  process.set("commit_mib", mib(walk.process_commit));
  process.set("peak_commit_mib", mib(walk.peak_process_commit));
  process.set("working_set_mib", mib(walk.working_set));
  process.set("peak_working_set_mib", mib(walk.peak_working_set));
  out.set("process", std::move(process));
  JsonValue kinds = JsonValue::object();
  for (u32 k = 0; k < platform::k_region_kinds; ++k)
    kinds.set(platform::region_kind_name(static_cast<platform::RegionKind>(k)),
              kind_json(walk.kinds[k]));
  out.set("kinds", std::move(kinds));
  out.set("allocations", walk.allocations);
  out.set("sample_stride_pages", walk.sample_stride_pages);
  out.set("sampled_pages", walk.sampled_pages);

  const u64 private_committed =
      walk.kinds[static_cast<u32>(platform::RegionKind::private_memory)].committed;
  JsonValue owners = JsonValue::array();
  owners.push_back(owner_json("engine heap", heap.bytes_current, heap.bytes_current,
                              "mem::allocate, live bytes (the C runtime heap holds them)"));
  if (heaps.valid)
    owners.push_back(owner_json("c runtime heaps", heaps.committed, heaps.allocated,
                                "every heap of the process as it counts itself"));
  if (gpu.valid) {
    owners.push_back(owner_json("device host-visible blocks", gpu.host_block_bytes,
                                gpu.host_allocation_bytes,
                                "the allocator's blocks in system memory the driver maps"));
    owners.push_back(owner_json("device-local blocks", gpu.device_local_block_bytes,
                                gpu.device_local_allocation_bytes,
                                "on the GPU; listed to compare with the private total"));
  }
  owners.push_back(owner_json("large allocations (logged)", large_bytes, large_resident,
                              "live blocks of 16 MiB or more since the log was turned on; "
                              "used is the resident estimate"));
  // On Windows the driver backs every device-local byte with a byte of the process's private
  // commit that is never touched unless the memory is evicted (gfx's device_memory_tests: 512 MiB
  // uploaded, +513 MiB private, +1 MiB resident). Linux charges nothing for it.
#if defined(_WIN32)
  const u64 backing = gpu.valid ? gpu.device_local_block_bytes : 0;
  if (gpu.valid)
    owners.push_back(owner_json("driver backing for device-local blocks", backing, 0,
                                "the driver's system-memory backing, one byte per device-local "
                                "byte, untouched unless evicted"));
#else
  const u64 backing = 0;
#endif
  const u64 named = (heaps.valid ? heaps.committed : heap.bytes_current) +
                    (gpu.valid ? gpu.host_block_bytes : 0) + backing;
  owners.push_back(owner_json("private, no named owner",
                              private_committed > named ? private_committed - named : 0, 0,
                              "private commit outside the heaps, the allocator's host blocks and "
                              "the driver's backing: the driver's other allocations, thread "
                              "stacks, other libraries' VirtualAlloc"));
  out.set("owners", std::move(owners));
  // Said, not left to the row that is missing above (T535): the C runtime's blocks beyond the
  // engine heap's are then in "private, no named owner".
  if (!heaps.valid)
    out.set("crt_heaps_not_read", heaps.allocator_replaced
                                      ? "a sanitizer's allocator stands in for the C runtime's"
                                      : "this platform gave no summary of its heaps");
  if (gpu.valid) {
    JsonValue device_block = JsonValue::object();
    device_block.set("device_local_usage_mib", mib(gpu.device_local_usage_bytes));
    device_block.set("host_usage_mib", mib(gpu.host_usage_bytes));
    device_block.set("blocks", gpu.block_count);
    device_block.set("allocations", gpu.allocation_count);
    out.set("device", std::move(device_block));
  }

  // A region, matched to the logged large allocation that made it when there is one.
  const auto region_json = [&](const platform::AddressRegion& r) {
    JsonValue e = JsonValue::object();
    char text[32];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(r.base));
    e.set("address", text);
    e.set("committed_mib", mib(r.committed));
    e.set("resident_mib", mib(r.resident));
    e.set("reserved_mib", mib(r.reserved));
    std::snprintf(text, sizeof(text), "0x%x", r.protect);
    e.set("protect", text);
    for (u32 a = 0; a < copied; ++a) {
      if (large[a].address < r.base || large[a].address >= r.base + r.reserved) continue;
      e.set("owner", "engine heap");
      e.set("bytes_mib", mib(large[a].bytes));
      e.set("tag", mem::tag_name(large[a].tag));
      e.set("stack", stack_json(large[a]));
      break;
    }
    return e;
  };
  JsonValue largest = JsonValue::array();
  for (u32 i = 0; i < walk.largest_count; ++i)
    largest.push_back(region_json(walk.largest[i]));
  out.set("largest_private", std::move(largest));
  JsonValue untouched = JsonValue::array();
  for (u32 i = 0; i < walk.untouched_count; ++i)
    untouched.push_back(region_json(walk.untouched[i]));
  out.set("most_untouched_private", std::move(untouched));
  static constexpr const char* k_bucket_names[platform::k_address_space_size_buckets] = {
      "under_1mib",   "1_to_4mib",      "4_to_16mib", "16_to_64mib",
      "64_to_256mib", "256mib_to_1gib", "1gib_up"};
  JsonValue sizes = JsonValue::object();
  for (u32 b = 0; b < platform::k_address_space_size_buckets; ++b) {
    const platform::SizeBucket& s = walk.private_sizes[b];
    JsonValue e = JsonValue::object();
    e.set("allocations", s.allocations);
    e.set("committed_mib", mib(s.committed));
    e.set("resident_mib", mib(s.resident));
    e.set("untouched_mib", mib(s.committed > s.resident ? s.committed - s.resident : 0));
    sizes.set(k_bucket_names[b], std::move(e));
  }
  out.set("private_by_size", std::move(sizes));
  JsonValue protections = JsonValue::array();
  for (u32 p = 0; p < walk.protection_count; ++p) {
    const platform::SizeBucket& s = walk.private_protections[p];
    JsonValue e = JsonValue::object();
    char text[16];
    std::snprintf(text, sizeof(text), "0x%x", walk.protections[p]);
    e.set("protect", text);
    e.set("allocations", s.allocations);
    e.set("committed_mib", mib(s.committed));
    e.set("resident_mib", mib(s.resident));
    protections.push_back(std::move(e));
  }
  out.set("private_by_protect", std::move(protections));

  JsonValue site_list = JsonValue::array();
  for (u32 s = 0; s < sites.size() && s < k_sites_listed; ++s) {
    const Site& site = sites[s];
    JsonValue e = JsonValue::object();
    e.set("count", site.count);
    e.set("bytes_mib", mib(site.bytes));
    e.set("resident_mib", mib(site.resident));
    e.set("untouched_mib", mib(site.bytes - site.resident));
    e.set("tag", mem::tag_name(large[site.first].tag));
    e.set("stack", stack_json(large[site.first]));
    site_list.push_back(std::move(e));
  }
  JsonValue large_block = JsonValue::object();
  large_block.set("live", live);
  large_block.set("dropped", mem::large_allocations_dropped());
  large_block.set("bytes_mib", mib(large_bytes));
  large_block.set("resident_mib", mib(large_resident));
  large_block.set("sites", static_cast<u32>(sites.size()));
  large_block.set("by_site", std::move(site_list));
  out.set("large_allocations", std::move(large_block));

  // The device's large buffers by call stack (gfx::set_large_buffer_log): what sized what the GPU
  // holds, and so — on Windows, where the driver backs every device-local byte with a byte of the
  // process's commit — what sized that commit too.
  Vector<gfx::LargeBuffer> buffers;
  buffers.resize(gfx::k_large_buffer_slots);
  const u32 live_buffers = gfx::large_buffers(buffers.data(), gfx::k_large_buffer_slots);
  const u32 buffer_count =
      live_buffers < gfx::k_large_buffer_slots ? live_buffers : gfx::k_large_buffer_slots;
  struct BufferSite {
    u32 first = 0;
    u32 count = 0;
    u64 bytes = 0;
    u64 largest = 0;
  };
  Vector<BufferSite> buffer_sites;
  u64 device_local_bytes = 0, host_visible_bytes = 0;
  for (u32 i = 0; i < buffer_count; ++i) {
    const gfx::LargeBuffer& b = buffers[i];
    (b.host_visible ? host_visible_bytes : device_local_bytes) += b.bytes;
    u32 s = 0;
    while (s < buffer_sites.size()) {
      const gfx::LargeBuffer& f = buffers[buffer_sites[s].first];
      if (f.host_visible == b.host_visible && f.depth == b.depth &&
          std::memcmp(f.stack, b.stack, sizeof(void*) * b.depth) == 0)
        break;
      ++s;
    }
    if (s == buffer_sites.size()) buffer_sites.push_back(BufferSite{i, 0, 0, 0});
    buffer_sites[s].count += 1;
    buffer_sites[s].bytes += b.bytes;
    if (b.bytes > buffer_sites[s].largest) buffer_sites[s].largest = b.bytes;
  }
  for (u32 i = 1; i < buffer_sites.size(); ++i) {
    for (u32 j = i; j > 0 && buffer_sites[j - 1].bytes < buffer_sites[j].bytes; --j) {
      const BufferSite t = buffer_sites[j];
      buffer_sites[j] = buffer_sites[j - 1];
      buffer_sites[j - 1] = t;
    }
  }
  JsonValue buffer_list = JsonValue::array();
  for (u32 s = 0; s < buffer_sites.size() && s < k_sites_listed; ++s) {
    const BufferSite& site = buffer_sites[s];
    const gfx::LargeBuffer& b = buffers[site.first];
    JsonValue e = JsonValue::object();
    e.set("count", site.count);
    e.set("bytes_mib", mib(site.bytes));
    e.set("largest_mib", mib(site.largest));
    e.set("host_visible", b.host_visible);
    JsonValue stack = JsonValue::array();
    for (u32 f = 0; f < b.depth; ++f)
      stack.push_back(frame_name(b.stack[f]));
    e.set("stack", std::move(stack));
    buffer_list.push_back(std::move(e));
  }
  JsonValue buffer_block = JsonValue::object();
  buffer_block.set("live", live_buffers);
  buffer_block.set("dropped", gfx::large_buffers_dropped());
  buffer_block.set("device_local_mib", mib(device_local_bytes));
  buffer_block.set("host_visible_mib", mib(host_visible_bytes));
  buffer_block.set("sites", static_cast<u32>(buffer_sites.size()));
  buffer_block.set("by_site", std::move(buffer_list));
  // **The device's blocks in order** (W51-6; apps.md, "--memory-report: where the commit is"): at
  // exit, every make and free of a logged buffer since the log was on, its time in seconds from
  // then, its size (a free negative), the logged device-local bytes live after it, and the stack's
  // first frames — what was held twice, and when, which a snapshot cannot say.
  if (std::strcmp(when, "exit") == 0) {
    Vector<gfx::LargeBufferEvent> events;
    events.resize(gfx::k_large_buffer_events);
    const u32 kept = gfx::large_buffer_events(events.data(), gfx::k_large_buffer_events);
    const i64 origin = gfx::large_buffer_log_started_ns();
    JsonValue list = JsonValue::array();
    i64 live_bytes = 0;
    for (u32 i = 0; i < kept && i < gfx::k_large_buffer_events; ++i) {
      const gfx::LargeBufferEvent& ev = events[i];
      const i64 signed_bytes = ev.made ? static_cast<i64>(ev.bytes) : -static_cast<i64>(ev.bytes);
      if (!ev.host_visible) live_bytes += signed_bytes;
      JsonValue e = JsonValue::object();
      e.set("t_s", static_cast<f64>(ev.ns - origin) / 1e9);
      e.set("mib", static_cast<f64>(signed_bytes) / (1024.0 * 1024.0));
      e.set("live_mib", static_cast<f64>(live_bytes) / (1024.0 * 1024.0));
      if (ev.host_visible) e.set("host_visible", true);
      JsonValue stack = JsonValue::array();
      for (u32 f = 0; f < ev.depth && f < 8; ++f)
        stack.push_back(frame_name(ev.stack[f]));
      e.set("stack", std::move(stack));
      list.push_back(std::move(e));
    }
    buffer_block.set("events", std::move(list));
    buffer_block.set("events_dropped", gfx::large_buffer_events_dropped());
  }
  out.set("device_buffers", std::move(buffer_block));
  const f64 walk_ms = static_cast<f64>(time::monotonic_ns() - t0) / 1e6;
  out.set("walk_ms", walk_ms);

  const platform::RegionKindTotals& priv =
      walk.kinds[static_cast<u32>(platform::RegionKind::private_memory)];
  ENGINE_LOG_INFO(
      log_view_memory, "memory report", log::field("when", when),
      log::field("commit_mib", mib(walk.process_commit)),
      log::field("working_set_mib", mib(walk.working_set)),
      log::field("private_mib", mib(priv.committed)),
      log::field("private_resident_mib", mib(priv.resident)),
      log::field("mapped_mib",
                 mib(walk.kinds[static_cast<u32>(platform::RegionKind::mapped_file)].committed)),
      log::field("image_mib",
                 mib(walk.kinds[static_cast<u32>(platform::RegionKind::image)].committed)),
      log::field("engine_heap_mib", mib(heap.bytes_current)),
      log::field("crt_heaps_mib", mib(heaps.committed)),
      log::field("crt_heaps_read", heaps.valid),  // false: the 0 before it is no figure (T535)
      log::field("device_host_mib", mib(gpu.host_block_bytes)),
      log::field("device_local_mib", mib(gpu.device_local_block_bytes)),
      log::field("large_mib", mib(large_bytes)),
      log::field("large_resident_mib", mib(large_resident)), log::field("walk_ms", walk_ms));
  return out;
}

}  // namespace

void MemoryReport::enable(u64 floor_bytes) noexcept {
  on_ = true;
  if (floor_bytes != 0) {  // before the logs are on: setting a floor empties a log's table
    mem::set_large_allocation_floor(static_cast<usize>(floor_bytes));
    mem::set_allocation_sampling(static_cast<usize>(floor_bytes));  // and under it, one a floor
    gfx::set_large_buffer_floor(floor_bytes);
  }
  mem::set_large_allocation_log(true);
  gfx::set_large_buffer_log(true);
}

// **What the place holds, by kind** (T138; renderer.md, "What a place holds"): the scene's own
// count of the device bytes it holds where the eye stands, beside the walk's owners, so a budget's
// pools can be read off one snapshot.
static JsonValue place_block(const char* when, const renderer::GpuScene& scene) {
  const renderer::PlaceBytes p = scene.place_bytes();
  JsonValue out = JsonValue::object();
  out.set("geometry_mib", mib(p.geometry));
  out.set("companions_mib", mib(p.companions));
  out.set("micromaps_mib", mib(p.micromaps));
  out.set("materials_mib", mib(p.materials));
  out.set("textures_mib", mib(p.textures));
  out.set("structures_mib", mib(p.structures));
  // The traced chain by what sizes each part (R81; renderer.md, "The ray tracing chain's memory").
  JsonValue chain = JsonValue::object();
  chain.set("frame_sets_mib", mib(p.structure.frame_sets));
  chain.set("frame_tables_mib", mib(p.structure.frame_tables));
  chain.set("bottom_level_mib", mib(p.structure.bottom_level));
  chain.set("top_level_mib", mib(p.structure.top_level));
  chain.set("scratch_mib", mib(p.structure.scratch));
  chain.set("per_instance_mib", mib(p.structure.per_instance));
  chain.set("cache_mib", mib(p.structure.cache));
  chain.set("cache_slots_mib", mib(p.structure.cache_slots));
  // R268: the ceiling those slots stand under now, which a growth moves, and how many they are: a
  // cache that grew while the scene was drawn differs between `first_frame` and `exit`.
  chain.set("cache_ceiling_mib", scene.rt_cache_ceiling_mib());
  chain.set("cache_slot_count", scene.rt_cache_slots() + scene.rt_cache_small_slots());
  chain.set("static_forms_mib", mib(p.structure.static_forms));
  out.set("structures", std::move(chain));
  out.set("tiles_mib", mib(p.tiles));
  out.set("staging_ring_mib", mib(p.staging_ring));  // of `tiles` (W169)
  out.set("frame_mib", mib(p.frame));
  out.set("pages_mib", mib(p.pages));
  out.set("device_total_mib", mib(p.device_total()));
  out.set("host_geometry_mib", mib(p.host_geometry));
  out.set("host_vertex_colors_mib", mib(p.host_vertex_colors));  // of `host_geometry` (R244)
  ENGINE_LOG_INFO(
      log_view_memory, "what the place holds", log::field("when", when),
      log::field("geometry_mib", mib(p.geometry)), log::field("companions_mib", mib(p.companions)),
      log::field("micromaps_mib", mib(p.micromaps)), log::field("materials_mib", mib(p.materials)),
      log::field("textures_mib", mib(p.textures)), log::field("structures_mib", mib(p.structures)),
      log::field("tiles_mib", mib(p.tiles)), log::field("frame_mib", mib(p.frame)),
      log::field("pages_mib", mib(p.pages)), log::field("device_total_mib", mib(p.device_total())),
      log::field("host_geometry_mib", mib(p.host_geometry)));
  return out;
}

i64 MemoryReport::take(const char* when, const gfx::Device* device,
                       const renderer::GpuScene* scene) {
  if (!on_) return 0;
  JsonValue& slot = std::strcmp(when, "first_frame") == 0 ? first_frame_
                    : std::strcmp(when, "uploaded") == 0  ? uploaded_
                                                          : exit_;
  if (!slot.is_null()) return 0;
  const i64 started = time::monotonic_ns();
  slot = snapshot(when, device);
  if (scene != nullptr) slot.set("place", place_block(when, *scene));
  const i64 spent = time::monotonic_ns() - started;
  // What the walk cost, in the block, so a reader can see the frames were not charged for it.
  slot.set("taken_ms", static_cast<f64>(spent) / 1.0e6);
  return spent;
}

JsonValue MemoryReport::block() const {
  if (!on_) return JsonValue::null();
  JsonValue out = JsonValue::object();
  out.set("uploaded", uploaded_);
  out.set("first_frame", first_frame_);
  out.set("exit", exit_);
  out.set("floor_mib", mib(mem::large_allocation_floor()));
  out.set("sample_mib", mib(mem::allocation_sampling()));
  return out;
}

MemoryReport& memory_report() {
  static MemoryReport report;
  return report;
}

JsonValue with_micromaps(JsonValue load, const renderer::GpuScene& scene) {
  const renderer::MicromapCacheReport& r = scene.micromap_cache();
  char generation[24];
  std::snprintf(generation, sizeof(generation), "%016llx",
                static_cast<unsigned long long>(r.generation));
  JsonValue out = JsonValue::object();
  // R208: counted in parts (a mesh's masked clusters), read from the packs a store holds or baked.
  out.set("parts", JsonValue(r.parts));
  out.set("baked", JsonValue(r.baked));
  out.set("read", JsonValue(r.read));
  out.set("packs", JsonValue(r.packs));
  out.set("packs_read", JsonValue(r.packs_read));
  out.set("packs_refused", JsonValue(r.packs_refused));
  out.set("read_bytes", JsonValue(r.read_bytes));
  // R211: the packs' whole length beside what was read of them, the most the read held, the caps
  // passed over by headers or tables, the packs others hold every part of, and what was merged.
  out.set("whole_bytes", JsonValue(r.whole_bytes));
  out.set("header_bytes", JsonValue(r.header_bytes));
  out.set("held_bytes", JsonValue(r.held_bytes));
  out.set("caps_from_headers", JsonValue(r.caps_from_headers));
  out.set("caps_from_tables", JsonValue(r.caps_from_tables));
  out.set("superseded_packs", JsonValue(r.superseded_packs));
  out.set("merged_packs", JsonValue(r.merged_packs));
  out.set("merged_bytes", JsonValue(r.merged_bytes));
  out.set("merge_ms", JsonValue(r.merge_ms));
  out.set("stored", JsonValue(r.stored));
  out.set("stored_bytes", JsonValue(r.stored_bytes));
  out.set("generation", JsonValue(r.generation != 0 ? std::string(generation) : std::string()));
  out.set("path", JsonValue(r.path));
  out.set("levels_dropped", JsonValue(r.levels_dropped));
  out.set("swept", JsonValue(r.swept));
  out.set("pruned_packs", JsonValue(r.pruned_packs));
  out.set("pruned_generations", JsonValue(r.pruned_generations));
  out.set("ms", JsonValue(r.ms));
  out.set("key_ms", JsonValue(r.key_ms));
  out.set("resident_bytes", JsonValue(scene.micromap_bytes()));
  out.set("unkeyed", JsonValue(r.unkeyed));
  out.set("refused", JsonValue(r.refused));
  if (load.is_object()) load.set("micromaps", std::move(out));
  return load;
}

}  // namespace engine::view
