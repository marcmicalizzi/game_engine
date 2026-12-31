#include "device_waits.h"
#include "pipeline_recorder.h"
#include "validation.h"
#include "volk_instance.h"
#include "vulkan_list.h"

#include <core/base/assert.h>
#include <core/base/macros.h>
#include <core/containers/vector.h>
#include <core/hash/hash.h>
#include <core/log/log.h>
#include <core/memory/memory.h>
#include <core/time/time.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/device_memory.h>
#include <domain/gfx/image_chunks.h>
#include <domain/gfx/memory_refusal.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_keep.h>
#include <domain/gfx/resources.h>
#include <foundation/gpu_lock/device_hold.h>
#include <foundation/gpu_lock/hold_log.h>
#include <foundation/io/vfs.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

namespace engine::gfx {

namespace detail {

namespace {
std::atomic<VkInstance> g_device_instance{VK_NULL_HANDLE};
}  // namespace

void set_device_instance(VkInstance instance) noexcept { g_device_instance.store(instance); }
VkInstance device_instance() noexcept { return g_device_instance.load(); }
void reload_device_instance() noexcept {
  if (const VkInstance live = g_device_instance.load(); live != VK_NULL_HANDLE) {
    volkLoadInstanceOnly(live);
  }
}

}  // namespace detail

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_device, "gfx.device");
ENGINE_LOG_CATEGORY_DEFINE(log_validation, "gfx.validation");

struct ExtensionSet {
  Vector<VkExtensionProperties> available;
  Vector<const char*> enabled;

  bool has(const char* name) const noexcept {
    for (const VkExtensionProperties& e : available) {
      if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
  }
  // Enables the extension when available; reports whether it did.
  bool enable_if_available(const char* name) {
    if (!has(name)) return false;
    enabled.push_back(name);
    return true;
  }
};

// False when the layers could not be listed, with a warning that says so: validation is a wish, and
// a device is created without it.
bool has_layer(const char* name) {
  Vector<VkLayerProperties> layers;
  const VkResult layers_read =
      detail::read_list(layers, [](u32* count, VkLayerProperties* entries) {
        return vkEnumerateInstanceLayerProperties(count, entries);
      });
  if (layers_read != VK_SUCCESS) {
    ENGINE_LOG_WARN(log_device, "the instance's layers could not be listed",
                    log::field("call", "vkEnumerateInstanceLayerProperties"),
                    log::field("result", result_name(layers_read)));
  }
  for (const VkLayerProperties& l : layers) {
    if (std::strcmp(l.layerName, name) == 0) return true;
  }
  return false;
}

// Whether an installed layer brings the instance extension `extension` itself. The loader's own
// list (a null layer name) does not show what a layer brings. False, with a warning, when the
// layer's extensions could not be listed.
bool layer_offers(const char* layer, const char* extension) {
  Vector<VkExtensionProperties> offered;
  const VkResult offered_read =
      detail::read_list(offered, [&](u32* count, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(layer, count, entries);
      });
  if (offered_read != VK_SUCCESS) {
    ENGINE_LOG_WARN(log_device, "a layer's extensions could not be listed",
                    log::field("call", "vkEnumerateInstanceExtensionProperties"),
                    log::field("layer", layer), log::field("result", result_name(offered_read)));
  }
  for (const VkExtensionProperties& e : offered) {
    if (std::strcmp(e.extensionName, extension) == 0) return true;
  }
  return false;
}

detail::MessageSeverity severity_of(VkDebugUtilsMessageSeverityFlagBitsEXT severity) noexcept {
  if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0)
    return detail::MessageSeverity::error;
  if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0)
    return detail::MessageSeverity::warning;
  return detail::MessageSeverity::other;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                              VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* data,
                                              void* user) {
  const std::string_view message = data->pMessage != nullptr ? data->pMessage : "";
  const std::string_view id = data->pMessageIdName != nullptr ? data->pMessageIdName : "";
  // The device's count (R536), handed over only where the validation layer is active.
  if (user != nullptr) {
    static_cast<detail::ValidationCounter*>(user)->note(severity_of(severity), id);
  }
  if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
    ENGINE_LOG_ERROR(log_validation, "validation error", log::field("id", id),
                     log::field("message", message));
  } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0 &&
             id != detail::k_loader_message) {
    ENGINE_LOG_WARN(log_validation, "validation warning", log::field("id", id),
                    log::field("message", message));
  } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
    // Loader policy notes about third-party layers installed on the machine (overlays) are
    // not about this engine; keep them visible at debug only.
    ENGINE_LOG_DEBUG(log_validation, "loader message", log::field("message", message));
  } else {
    ENGINE_LOG_DEBUG(log_validation, "validation info", log::field("id", id),
                     log::field("message", message));
  }
  return VK_FALSE;
}

void set_error(std::string* error, const char* what, VkResult result) {
  if (error == nullptr) return;
  error->assign(what);
  error->append(": ");
  error->append(result_name(result));
}

// ENGINE_PIPELINE_CACHE's value (pipeline_cache.h, `effective_pipeline_cache_dir`): `0` turns the
// cache off for one process, an absolute path is a run's one directory (T269); empty when unset.
std::string pipeline_cache_switch() {
#if ENGINE_COMPILER_MSVC
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, k_pipeline_cache_env) != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(k_pipeline_cache_env);
  return value != nullptr ? std::string(value) : std::string();
#endif
}

// ENGINE_SHADER_SALT's value (R377; `salt_spirv`, pipeline.h; gfx.md, "A salted compile"): every
// module this process's devices make is salted with it; empty when unset, and nothing is salted.
std::string shader_salt_switch() {
#if ENGINE_COMPILER_MSVC
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, "ENGINE_SHADER_SALT") != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv("ENGINE_SHADER_SALT");
  return value != nullptr ? std::string(value) : std::string();
#endif
}

// ENGINE_PIPELINE_RECORD's value (T417; pipeline_record.h): the directory this run records its
// pipeline requests in; empty when unset, and nothing is recorded.
std::string pipeline_record_switch() {
#if ENGINE_COMPILER_MSVC
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, k_pipeline_record_env) != 0 || value == nullptr) return {};
  std::string out(value);
  std::free(value);
  return out;
#else
  const char* value = std::getenv(k_pipeline_record_env);
  return value != nullptr ? std::string(value) : std::string();
#endif
}

PipelineCacheIdentity pipeline_cache_identity(VkPhysicalDevice physical) {
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(physical, &props);
  PipelineCacheIdentity identity;
  identity.vendor_id = props.vendorID;
  identity.device_id = props.deviceID;
  identity.driver_version = props.driverVersion;
  std::memcpy(identity.uuid, props.pipelineCacheUUID, sizeof(identity.uuid));
  return identity;
}

// **What another device published since this one loaded** (T269; gfx.md, "The pipeline cache"):
// merged into this device's cache before its write, so a device that loaded the file before
// another's write and writes after it keeps the other's pipelines rather than dropping them. A
// run's directory is one file for every test process of every suite; the GPU lock orders their
// devices, but a case's own two devices, or a test and the host it started, overlap. A file that is
// not this device's, or one the driver refuses, is left out, as at the open. Returns the bytes
// merged, zero when there was nothing to merge.
u64 merge_pipeline_cache_bytes(const Handles& h, const std::string& bytes) {
  if (!pipeline_cache_header_matches(
          std::span<const u8>(reinterpret_cast<const u8*>(bytes.data()), bytes.size()),
          pipeline_cache_identity(h.physical)))
    return 0;
  VkPipelineCacheCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  info.initialDataSize = bytes.size();
  info.pInitialData = bytes.data();
  VkPipelineCache published = VK_NULL_HANDLE;
  if (vkCreatePipelineCache(h.device, &info, nullptr, &published) != VK_SUCCESS) return 0;
  const VkResult merged = vkMergePipelineCaches(h.device, h.pipeline_cache, 1, &published);
  vkDestroyPipelineCache(h.device, published, nullptr);
  return merged == VK_SUCCESS ? bytes.size() : 0;
}

u64 merge_published_pipeline_cache(const Handles& h, const std::string& path) {
  std::string bytes;
  if (!io::exists(path) || io::read_file(path, bytes) != io::Status::Ok) return 0;
  return merge_pipeline_cache_bytes(h, bytes);
}

// ---- a run's cache, written once a process (T272; gfx.md, "The pipeline cache") ----------------
//
// Under a run's directory (`ENGINE_PIPELINE_CACHE` an absolute path, T269) every test case opens a
// device of its own, and a device that wrote its file whole at its end made a first suite write an
// executable's file once for every case that added a pipeline: 1.29 GB for the renderer's and the
// water's parts to leave 128 MB (docs/ci/a-runs-pipeline-cache.md, "Measured under a whole suite").
// So in a run's directory a device's end keeps its cache in this process instead, the next device
// of the process opens from what was kept, and the file is written once, when the process ends
// (`flush_pipeline_cache_keep`, from the keep's destructor). A merge needs a device, so the end
// merges the file as published, and what another device of this process kept, before it keeps; and
// at the process's end a file that changed since that merge (another process published meanwhile)
// is not overwritten: what this process kept goes to a part file beside it, which the next device
// to open the file merges, and the process that next writes the file removes. The file's stamp is
// compared before the write, so a publish that lands during the write itself is still replaced: a
// lost update (a later compile), never a wrong pipeline.
struct FileStamp {
  bool exists = false;
  u64 size = 0;
  i64 modified_ms = 0;
  bool operator==(const FileStamp&) const = default;
};

FileStamp file_stamp(const std::string& path) {
  FileStamp stamp;
  io::FileInfo info;
  if (io::stat_file(path, info) == io::Status::Ok && !info.is_directory) {
    stamp.exists = true;
    stamp.size = info.size;
    stamp.modified_ms = info.modified_unix_ms;
  }
  return stamp;
}

struct KeptFile {
  std::string path;
  std::string bytes;          // the process's cache for the file, or empty before a device kept one
  u64 generation = 0;         // which device end kept `bytes`; a device opened from an older one
                              // merges them before it keeps its own
  FileStamp published;        // the file as it stood when it was last read or merged
  bool unwritten = false;     // `bytes` hold what the file does not
  Vector<std::string> parts;  // part files merged into `bytes`, removed once the file is written
};

struct Keep;
u32 flush_keep(Keep& keep) noexcept;

struct Keep {
  std::mutex mutex;
  Vector<KeptFile> files;
  PipelineCacheKeepStats stats;
  ~Keep() { (void)flush_keep(*this); }
};

Keep& process_keep() {
  static Keep keep;
  return keep;
}

KeptFile* kept_file(Keep& keep, const std::string& path) {
  for (KeptFile& f : keep.files)
    if (f.path == path) return &f;
  return nullptr;
}

// A part's name: the keep's own address and the time in microseconds, as hexadecimal. The address
// tells two executables apart, not two processes of one (Windows places an image at one address for
// every process of a boot), so between parts of one executable the time is what differs. Exactly
// `k_pipeline_cache_part_digits` digits, which is what `pipeline_cache_parts` lists as a part and
// nothing else (T292: a part's own temporary copy is never one).
std::string part_file_name(const std::string& path, const Keep& keep) {
  const u64 now = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count());
  const u64 token =
      static_cast<u64>(reinterpret_cast<std::uintptr_t>(&keep)) * 0x9e3779b97f4a7c15ull;
  char hex[40];
  std::snprintf(hex, sizeof(hex), "%016llx%011llx", static_cast<unsigned long long>(token),
                static_cast<unsigned long long>(now & 0xfffffffffffull));
  std::string out = path;
  out.append(k_pipeline_cache_part_infix);
  out.append(hex);
  return out;
}

u32 flush_keep(Keep& keep) noexcept {
  std::lock_guard<std::mutex> lock(keep.mutex);
  u32 written = 0;
  for (KeptFile& f : keep.files) {
    if (!f.unwritten || f.bytes.empty()) continue;
    const i64 start = time::monotonic_ns();
    const auto timed = [&keep, start] {
      keep.stats.write_ns += static_cast<u64>(time::monotonic_ns() - start);
    };
    if (file_stamp(f.path) == f.published && write_pipeline_cache_file(f.path, f.bytes)) {
      timed();
      ++keep.stats.written;
      keep.stats.written_bytes += f.bytes.size();
      ++written;
      for (const std::string& part : f.parts) {
        if (io::remove_file(part) == io::Status::Ok) ++keep.stats.parts_folded;
      }
    } else {
      // Another process published since this one last merged, or a reader held the file through
      // the rename's retries (pipeline_cache.h): the file stays, and this process's cache goes
      // beside it for the next device to merge, since it is the whole process's and not one case's.
      const bool part_written = write_pipeline_cache_file(part_file_name(f.path, keep), f.bytes);
      timed();
      if (!part_written) {
        ++keep.stats.lost;
        continue;
      }
      ++keep.stats.parts_written;
      keep.stats.written_bytes += f.bytes.size();
      ++written;
    }
  }
  keep.files.clear();
  return written;
}

// Whether `dir` is a run's directory: the switch's absolute path (effective_pipeline_cache_dir).
bool run_directory(const std::string& dir, const std::string& switch_value) {
  return !dir.empty() && dir == switch_value;
}

}  // namespace

PipelineCacheKeepStats pipeline_cache_keep_stats() noexcept {
  Keep& keep = process_keep();
  std::lock_guard<std::mutex> lock(keep.mutex);
  return keep.stats;
}

u32 flush_pipeline_cache_keep() noexcept { return flush_keep(process_keep()); }

namespace {

// ENGINE_PIPELINE_STATISTICS=1 asks the driver for every pipeline's statistics (R205; gfx.md,
// "What the driver says a pipeline costs"): a debug switch for one process, off otherwise.
bool pipeline_statistics_switched_on() {
#if ENGINE_COMPILER_MSVC
  char* value = nullptr;
  size_t size = 0;
  if (_dupenv_s(&value, &size, "ENGINE_PIPELINE_STATISTICS") != 0 || value == nullptr) return false;
  const bool on = value[0] == '1' && value[1] == '\0';
  std::free(value);
  return on;
#else
  const char* value = std::getenv("ENGINE_PIPELINE_STATISTICS");
  return value != nullptr && value[0] == '1' && value[1] == '\0';
#endif
}

// The device's cache, filled from its file when the file is this device's (pipeline_cache.h).
// Nothing here can fail creation: a cache that cannot be made leaves every pipeline uncached.
// A device's part in its process's keep (T272): whether its directory is a run's, which kept
// cache it opened from, and the part files it merged, which its end hands to the keep.
struct DeviceKeep {
  bool on = false;
  bool must_keep = false;  // parts were merged: kept at the end even with nothing new
  u64 generation = 0;
  Vector<std::string> parts;
};

// The keep's half of a device's open: true when the process kept this file's cache and the device
// was made from it (no file read); otherwise the caller reads the file as before.
bool open_from_keep(Handles& h, PipelineCacheReport& report, DeviceKeep& keep_state) {
  Keep& keep = process_keep();
  std::lock_guard<std::mutex> lock(keep.mutex);
  const KeptFile* f = kept_file(keep, report.path);
  if (f == nullptr || f->bytes.empty()) return false;
  VkPipelineCacheCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  info.initialDataSize = f->bytes.size();
  info.pInitialData = f->bytes.data();
  VkPipelineCache cache = VK_NULL_HANDLE;
  if (vkCreatePipelineCache(h.device, &info, nullptr, &cache) != VK_SUCCESS) {
    h.pipeline_cache = VK_NULL_HANDLE;
    return false;
  }
  h.pipeline_cache = cache;
  keep_state.generation = f->generation;
  report.loaded = true;
  report.loaded_bytes = f->bytes.size();
  return true;
}

// The keep's half after a device read the file: the part files other processes left are merged
// in, and the file's entry made with the stamp read before the file was. The bytes read are kept
// as the entry's when it has none yet, so the process's later devices open from memory and read
// the file once (the renderer's fourth part opened 183 devices, 34 of them from the file before
// one device kept anything); they are what the file holds, so nothing is unwritten.
void note_opened(Handles& h, const PipelineCacheReport& report, const FileStamp& stamp,
                 DeviceKeep& keep_state, std::string&& bytes) {
  for (const std::string& part : pipeline_cache_parts(report.path)) {
    if (merge_published_pipeline_cache(h, part) != 0) keep_state.parts.push_back(part);
  }
  keep_state.must_keep = !keep_state.parts.empty();
  Keep& keep = process_keep();
  std::lock_guard<std::mutex> lock(keep.mutex);
  KeptFile* f = kept_file(keep, report.path);
  if (f == nullptr) {
    keep.files.push_back(KeptFile{});
    f = &keep.files[keep.files.size() - 1];
    f->path = report.path;
    f->published = stamp;
  }
  if (f->bytes.empty() && keep_state.parts.empty() && stamp == f->published)
    f->bytes = std::move(bytes);
  keep_state.generation = f->generation;
}

// A temporary copy a crash left in `dir` between the write and its rename (pipeline_cache.h).
void sweep_stale_cache_temps(std::string_view dir) {
  const i64 now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
  if (const u32 swept = sweep_pipeline_cache_temps(dir, now_ms); swept != 0)
    ENGINE_LOG_INFO(log_device, "pipeline cache: stale temporary files removed",
                    log::field("count", static_cast<u64>(swept)));
}

// A cache made from `report.path` when that file is this device's, and an empty one otherwise,
// `report` saying which; `bytes` is what was read and used. VK_NULL_HANDLE, with the report turned
// off, when the driver makes none at all.
VkPipelineCache cache_from_file(const Handles& h, const PipelineCacheIdentity& identity,
                                PipelineCacheReport& report, std::string& bytes) {
  bytes.clear();
  if (io::exists(report.path)) {
    if (io::read_file(report.path, bytes) != io::Status::Ok) {
      report.ignored = "unreadable";
      bytes.clear();
    } else if (!pipeline_cache_header_matches(
                   std::span<const u8>(reinterpret_cast<const u8*>(bytes.data()), bytes.size()),
                   identity)) {
      report.ignored = bytes.size() < k_pipeline_cache_header_bytes
                           ? "shorter than a header"
                           : "another device's or driver's header";
      bytes.clear();
    }
  }
  VkPipelineCacheCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  info.initialDataSize = bytes.size();
  info.pInitialData = bytes.empty() ? nullptr : bytes.data();
  VkPipelineCache cache = VK_NULL_HANDLE;
  VkResult r = vkCreatePipelineCache(h.device, &info, nullptr, &cache);
  if (r != VK_SUCCESS && !bytes.empty()) {
    // The driver refused what the header promised: start empty, as with any other bad file.
    report.ignored = "refused by the driver";
    bytes.clear();
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    r = vkCreatePipelineCache(h.device, &info, nullptr, &cache);
  }
  if (r != VK_SUCCESS) {
    report.enabled = false;
    ENGINE_LOG_WARN(log_device, "pipeline cache not made", log::field("error", result_name(r)));
    return VK_NULL_HANDLE;
  }
  report.loaded = !bytes.empty();
  report.loaded_bytes = bytes.size();
  return cache;
}

// **A cache a list** (R381; device.h, `open_pipeline_list`; gfx.md, "A file a list"). Each opened
// list has a `VkPipelineCache` of its own rather than a share of one: the entries of a cache can be
// neither listed nor dropped, so a cache two lists were merged into would write both lists' files
// as their union, which is the growth this is for ending. All stay until the device goes, because a
// creation on another thread may still be in the one it read, and so a list loaded again is not
// read again. The open list's report and size are the device's own (`Impl::pipeline_cache`,
// `cache_bytes`); `use_list` puts them back here when another is opened.
struct ListCache {
  u64 list = 0;
  VkPipelineCache cache = VK_NULL_HANDLE;
  PipelineCacheReport report;
  u64 cache_bytes = 0;
};

struct ListCaches {
  bool on = false;
  std::string dir;
  Vector<ListCache> opened;
  u32 current = 0;  // of `opened`, when that is not empty
};

void open_pipeline_cache(const DeviceOptions& options, Handles& h, PipelineCacheReport& report,
                         u64& cache_bytes, DeviceKeep& keep_state, ListCaches& lists) {
  const std::string switch_value = pipeline_cache_switch();
  const std::string dir = effective_pipeline_cache_dir(options.pipeline_cache_dir, switch_value);
  if (dir.empty()) return;
  keep_state.on = run_directory(dir, switch_value);
  if (options.pipeline_cache_by_list && !keep_state.on) {
    // No file and no cache until a list is named.
    lists.on = true;
    lists.dir = dir;
    return;
  }
  const PipelineCacheIdentity identity = pipeline_cache_identity(h.physical);
  report.enabled = true;
  report.path = pipeline_cache_file(dir, identity);
  if (keep_state.on && open_from_keep(h, report, keep_state)) {
    size_t size = 0;
    if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, nullptr) == VK_SUCCESS)
      cache_bytes = size;
    ENGINE_LOG_INFO(log_device, "pipeline cache", log::field("path", report.path),
                    log::field("loaded", report.loaded), log::field("bytes", report.loaded_bytes),
                    log::field("from_process", true));
    return;
  }
  const FileStamp stamp = keep_state.on ? file_stamp(report.path) : FileStamp{};
  sweep_stale_cache_temps(dir);
  std::string bytes;
  h.pipeline_cache = cache_from_file(h, identity, report, bytes);
  if (h.pipeline_cache == VK_NULL_HANDLE) return;
  if (keep_state.on) note_opened(h, report, stamp, keep_state, std::move(bytes));
  size_t size = 0;
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, nullptr) == VK_SUCCESS)
    cache_bytes = size;
  ENGINE_LOG_INFO(log_device, "pipeline cache", log::field("path", report.path),
                  log::field("loaded", report.loaded), log::field("bytes", report.loaded_bytes),
                  log::field("ignored", report.ignored),
                  log::field("parts", static_cast<u64>(keep_state.parts.size())));
}

// The keep's half of a device's end (T272): what other devices of this process kept and what the
// file gained since it was read are merged into this device's cache, which is then kept for the
// process's end in place of a write. False when the driver gave no data.
bool keep_at_end(const Handles& h, PipelineCacheReport& report, DeviceKeep& keep_state,
                 u64& cache_bytes) {
  Keep& keep = process_keep();
  std::lock_guard<std::mutex> lock(keep.mutex);
  KeptFile* f = kept_file(keep, report.path);
  if (f == nullptr) {
    // The keep was flushed while this device lived: start the file's entry again from the file.
    keep.files.push_back(KeptFile{});
    f = &keep.files[keep.files.size() - 1];
    f->path = report.path;
  }
  const i64 merge_start = time::monotonic_ns();
  if (f->generation != keep_state.generation && !f->bytes.empty())
    (void)merge_pipeline_cache_bytes(h, f->bytes);
  const FileStamp now = file_stamp(report.path);
  if (now != f->published) {
    (void)merge_published_pipeline_cache(h, report.path);
    f->published = now;
  }
  const u64 merge_ns = static_cast<u64>(time::monotonic_ns() - merge_start);
  keep.stats.end_merge_ns += merge_ns;
  size_t size = 0;
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, nullptr) != VK_SUCCESS)
    return false;
  f->bytes.resize(size);
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, f->bytes.data()) != VK_SUCCESS) {
    f->bytes.clear();
    f->unwritten = false;
    return false;
  }
  f->bytes.resize(size);
  f->generation += 1;
  f->unwritten = true;
  for (const std::string& part : keep_state.parts) {
    if (std::find(f->parts.begin(), f->parts.end(), part) == f->parts.end())
      f->parts.push_back(part);
  }
  keep_state.generation = f->generation;
  keep_state.must_keep = false;
  keep.stats.kept += 1;
  cache_bytes = size;
  ENGINE_LOG_INFO(log_device, "pipeline cache kept for the process's end",
                  log::field("path", report.path), log::field("bytes", static_cast<u64>(size)),
                  log::field("merge_ms", static_cast<f64>(merge_ns) / 1e6));
  return true;
}

}  // namespace

const char* result_name(VkResult result) noexcept {
  switch (result) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_NOT_READY: return "VK_NOT_READY";
    case VK_TIMEOUT: return "VK_TIMEOUT";
    case VK_INCOMPLETE: return "VK_INCOMPLETE";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    // A surface's and a swapchain's own (roadmap T542).
    case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
    case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
    case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
    case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
    default: return "VkResult(other)";
  }
}

// ---- Device ----------------------------------------------------------------------------------

struct Device::Impl {
  Handles handles;
  AdapterInfo adapter;
  DeviceFeatures features;
  u32 graphics_family = 0;
  u32 compute_family = 0;
  u32 transfer_family = 0;
  // This device's share of the process's hold on the machine-wide GPU lock, taken just before
  // vkCreateDevice and let go just after the device is destroyed — when the test environment's
  // switch is on, and not otherwise (foundation/gpu_lock/device_hold.h, ADR-0049).
  gpu_lock::DeviceHold gpu_hold;
  // The pipeline cache's file and what happened to it (pipeline_cache.h); `cache_bytes` is the
  // driver's size of the cache as it was loaded or last saved, which a save compares against.
  PipelineCacheReport pipeline_cache;
  u64 cache_bytes = 0;
  // Under a run's directory, the device's part in its process's keep (T272).
  DeviceKeep keep;
  // R381: the opened lists' caches, when the device keeps one a list.
  ListCaches lists;
  // Makes `lists.opened[index]` the device's cache. A list being left keeps what its saves compare
  // against; `current` may be the list itself, whose report then goes back and comes out again.
  void use_list(u32 index) {
    if (handles.pipeline_cache != VK_NULL_HANDLE) {
      lists.opened[lists.current].report = pipeline_cache;
      lists.opened[lists.current].cache_bytes = cache_bytes;
    }
    lists.current = index;
    const ListCache& now = lists.opened[index];
    pipeline_cache = now.report;
    cache_bytes = now.cache_bytes;
    handles.pipeline_cache = now.cache;
  }
  // Every pipeline creation's time and the open batch (pipeline_batch.h); `handles.pipelines`.
  std::unique_ptr<detail::PipelineRecorder> pipelines;
  // The host's turn on a lost device (device_lost.h, T212), and whether a loss was reported.
  DeviceLostHandler lost_handler = nullptr;
  void* lost_context = nullptr;
  std::atomic<bool> lost{false};
  // The validation layer's messages (R536). The messenger holds its address, and the instance,
  // which may still speak while it is destroyed, goes before this does.
  detail::ValidationCounter validation_messages;
};

Device::~Device() { destroy(); }

const AdapterInfo& Device::adapter() const noexcept {
  ENGINE_ASSERT(impl_ != nullptr, "Device::adapter: no device");
  return impl_->adapter;
}
const DeviceFeatures& Device::features() const noexcept {
  ENGINE_ASSERT(impl_ != nullptr, "Device::features: no device");
  return impl_->features;
}
const DeviceCaps& Device::caps() const noexcept { return caps_; }
std::span<const DeviceRequirement> Device::requirements() const noexcept {
  return {requirements_.data(), requirements_.size()};
}
const DeviceVerdict& Device::verdict() const noexcept { return verdict_; }
u32 Device::graphics_family() const noexcept {
  return impl_ != nullptr ? impl_->graphics_family : 0;
}
u32 Device::compute_family() const noexcept { return impl_ != nullptr ? impl_->compute_family : 0; }
u32 Device::transfer_family() const noexcept {
  return impl_ != nullptr ? impl_->transfer_family : 0;
}
const Handles& Device::handles() const noexcept {
  ENGINE_ASSERT(impl_ != nullptr, "Device::handles: no device");
  return impl_->handles;
}

bool Device::memory_budget(MemoryBudget& out) const noexcept {
  if (impl_ == nullptr || impl_->handles.physical == VK_NULL_HANDLE) return false;
  VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{};
  budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
  VkPhysicalDeviceMemoryProperties2 properties{};
  properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
  if (impl_->features.memory_budget) properties.pNext = &budget;
  vkGetPhysicalDeviceMemoryProperties2(impl_->handles.physical, &properties);

  out = MemoryBudget{};
  out.valid = impl_->features.memory_budget;
  const VkPhysicalDeviceMemoryProperties& mem = properties.memoryProperties;
  // The device-local heaps in the totals, the host's apart from them (R550). On an integrated GPU
  // every heap is device-local and the totals are the shared pool, which is the honest answer
  // there.
  u32 largest = VK_MAX_MEMORY_HEAPS;
  for (u32 i = 0; i < mem.memoryHeapCount; ++i) {
    if ((mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0) {
      if (out.valid) {
        out.host_budget_bytes += budget.heapBudget[i];
        out.host_used_bytes += budget.heapUsage[i];
      }
      continue;
    }
    out.device_local_bytes += mem.memoryHeaps[i].size;
    if (out.valid) {
      out.budget_bytes += budget.heapBudget[i];
      out.used_bytes += budget.heapUsage[i];
    }
    if (largest == VK_MAX_MEMORY_HEAPS || mem.memoryHeaps[i].size > mem.memoryHeaps[largest].size)
      largest = i;
  }
  if (largest == VK_MAX_MEMORY_HEAPS) return true;
  if (out.valid) {
    out.heap_budget_bytes = budget.heapBudget[largest];
    out.heap_used_bytes = budget.heapUsage[largest];
  }
  if (impl_->handles.allocator != nullptr) {
    VmaBudget heaps[VK_MAX_MEMORY_HEAPS] = {};
    vmaGetHeapBudgets(impl_->handles.allocator, heaps);
    // Two counts read one after the other, while a worker may be making or freeing a buffer: the
    // second can be the larger, and then nothing is known to be free.
    const VmaStatistics& held = heaps[largest].statistics;
    if (held.blockBytes > held.allocationBytes)
      out.heap_free_bytes = held.blockBytes - held.allocationBytes;
  }
  return true;
}

const PipelineCacheReport& Device::pipeline_cache() const noexcept {
  static const PipelineCacheReport k_none;
  return impl_ != nullptr ? impl_->pipeline_cache : k_none;
}

// Written only when the driver's cache is larger than what was loaded or last saved: a cache
// only grows, so an equal size is the same pipelines, and a launch that compiled nothing new
// writes nothing. Atomic, so a second process reading it meanwhile sees the old file or the new.
bool Device::pipeline_cache_data(std::string& bytes) noexcept {
  bytes.clear();
  if (impl_ == nullptr || impl_->handles.pipeline_cache == VK_NULL_HANDLE) return false;
  Handles& h = impl_->handles;
  size_t size = 0;
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, nullptr) != VK_SUCCESS)
    return false;
  if (size <= impl_->cache_bytes) return false;
  bytes.resize(size);
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, bytes.data()) != VK_SUCCESS) {
    bytes.clear();
    return false;
  }
  bytes.resize(size);
  return true;
}

void Device::pipeline_cache_saved(u64 bytes) noexcept {
  if (impl_ == nullptr || bytes <= impl_->cache_bytes) return;
  impl_->cache_bytes = bytes;
  impl_->pipeline_cache.saved_bytes = bytes;
  ENGINE_LOG_INFO(log_device, "pipeline cache saved",
                  log::field("path", impl_->pipeline_cache.path), log::field("bytes", bytes));
}

bool Device::save_pipeline_cache() noexcept {
  if (impl_ == nullptr || impl_->handles.pipeline_cache == VK_NULL_HANDLE) return true;
  Handles& h = impl_->handles;
  size_t size = 0;
  if (vkGetPipelineCacheData(h.device, h.pipeline_cache, &size, nullptr) != VK_SUCCESS)
    return false;
  if (impl_->keep.on) {
    // A run's directory: kept for the process's end, written once (T272).
    if (size <= impl_->cache_bytes && !impl_->keep.must_keep) return true;
    return keep_at_end(h, impl_->pipeline_cache, impl_->keep, impl_->cache_bytes);
  }
  if (size <= impl_->cache_bytes) return true;
  // What other devices published since this one loaded joins it before it writes (T269). Timed
  // for the log (T292: engine-view's end merges its file, 119 to 460 MB on the forest).
  const i64 merge_start = time::monotonic_ns();
  if (const u64 merged = merge_published_pipeline_cache(h, impl_->pipeline_cache.path); merged != 0)
    ENGINE_LOG_INFO(log_device, "pipeline cache: the published file merged before the write",
                    log::field("path", impl_->pipeline_cache.path), log::field("bytes", merged),
                    log::field("ms", static_cast<f64>(time::monotonic_ns() - merge_start) / 1e6));
  std::string bytes;
  if (!pipeline_cache_data(bytes)) return false;
  const i64 write_start = time::monotonic_ns();
  if (!write_pipeline_cache_file(impl_->pipeline_cache.path, bytes)) {
    ENGINE_LOG_WARN(log_device, "pipeline cache not saved",
                    log::field("path", impl_->pipeline_cache.path));
    return false;
  }
  ENGINE_LOG_INFO(log_device, "pipeline cache written",
                  log::field("bytes", static_cast<u64>(bytes.size())),
                  log::field("ms", static_cast<f64>(time::monotonic_ns() - write_start) / 1e6));
  pipeline_cache_saved(bytes.size());
  return true;
}

bool Device::pipeline_cache_by_list() const noexcept { return impl_ != nullptr && impl_->lists.on; }

bool Device::open_pipeline_list(u64 list) noexcept {
  if (!pipeline_cache_by_list()) return false;
  ListCaches& lists = impl_->lists;
  for (u32 i = 0; i < lists.opened.size(); ++i) {
    if (lists.opened[i].list != list) continue;
    if (i != lists.current) impl_->use_list(i);
    return impl_->handles.pipeline_cache != VK_NULL_HANDLE;
  }
  const Handles& h = impl_->handles;
  const PipelineCacheIdentity identity = pipeline_cache_identity(h.physical);
  ListCache opened;
  opened.list = list;
  opened.report.enabled = true;
  opened.report.path = pipeline_list_cache_file(lists.dir, identity, list);
  sweep_stale_cache_temps(io::parent_path(opened.report.path));
  std::string bytes;
  opened.cache = cache_from_file(h, identity, opened.report, bytes);
  size_t size = 0;
  if (opened.cache != VK_NULL_HANDLE &&
      vkGetPipelineCacheData(h.device, opened.cache, &size, nullptr) == VK_SUCCESS)
    opened.cache_bytes = size;
  ENGINE_LOG_INFO(log_device, "pipeline cache of a list", log::field("path", opened.report.path),
                  log::field("loaded", opened.report.loaded),
                  log::field("bytes", opened.report.loaded_bytes),
                  log::field("ignored", opened.report.ignored));
  lists.opened.push_back(std::move(opened));
  impl_->use_list(lists.opened.size() - 1);
  return impl_->handles.pipeline_cache != VK_NULL_HANDLE;
}

void Device::wait_idle() noexcept {
  if (impl_ != nullptr && impl_->handles.device != VK_NULL_HANDLE)
    vkDeviceWaitIdle(impl_->handles.device);
}

// ---- a lost device (device_lost.h, T212) ------------------------------------------------------

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_lost, "gfx.device_lost");

std::string hex_of(u64 value) {
  char text[24];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(value));
  return text;
}

#if defined(VK_EXT_device_fault)
FaultAddressKind fault_kind_of(VkDeviceFaultAddressTypeEXT type) noexcept {
  switch (type) {
    case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return FaultAddressKind::none;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return FaultAddressKind::read_invalid;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return FaultAddressKind::write_invalid;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return FaultAddressKind::execute_invalid;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT:
      return FaultAddressKind::instruction_pointer_unknown;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT:
      return FaultAddressKind::instruction_pointer_invalid;
    case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT:
      return FaultAddressKind::instruction_pointer_fault;
    default: return FaultAddressKind::other;
  }
}
#endif

// The device's account of the fault, read once: the counts, then the records into storage of
// their size. Every allocation is here, on the loss, never on a frame.
DeviceFault read_fault(const Handles& h) {
  DeviceFault out;
#if defined(VK_EXT_device_fault)
  if (!h.device_fault || vkGetDeviceFaultInfoEXT == nullptr) {
    out.unavailable = "no VK_EXT_device_fault on this device";
    return out;
  }
  VkDeviceFaultCountsEXT counts{};
  counts.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
  if (const VkResult r = vkGetDeviceFaultInfoEXT(h.device, &counts, nullptr);
      r != VK_SUCCESS && r != VK_INCOMPLETE) {
    out.unavailable = std::string("vkGetDeviceFaultInfoEXT(counts): ") + result_name(r);
    return out;
  }
  if (!h.device_fault_vendor_binary) counts.vendorBinarySize = 0;
  Vector<VkDeviceFaultAddressInfoEXT> addresses;
  Vector<VkDeviceFaultVendorInfoEXT> vendors;
  addresses.resize(counts.addressInfoCount);
  vendors.resize(counts.vendorInfoCount);
  out.vendor_binary.resize(static_cast<u32>(counts.vendorBinarySize));
  VkDeviceFaultInfoEXT info{};
  info.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT;
  info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
  info.pVendorInfos = vendors.empty() ? nullptr : vendors.data();
  info.pVendorBinaryData = out.vendor_binary.empty() ? nullptr : out.vendor_binary.data();
  if (const VkResult r = vkGetDeviceFaultInfoEXT(h.device, &counts, &info);
      r != VK_SUCCESS && r != VK_INCOMPLETE) {
    out.vendor_binary.clear();
    out.unavailable = std::string("vkGetDeviceFaultInfoEXT: ") + result_name(r);
    return out;
  }
  out.read = true;
  out.description = info.description;
  // The second call may have written fewer than the first counted (VK_INCOMPLETE's meaning).
  for (u32 i = 0; i < counts.addressInfoCount && i < addresses.size(); ++i) {
    out.addresses.push_back(FaultAddress{fault_kind_of(addresses[i].addressType),
                                         addresses[i].reportedAddress,
                                         addresses[i].addressPrecision});
  }
  for (u32 i = 0; i < counts.vendorInfoCount && i < vendors.size(); ++i) {
    out.vendors.push_back(FaultVendorRecord{vendors[i].description, vendors[i].vendorFaultCode,
                                            vendors[i].vendorFaultData});
  }
  out.vendor_binary.resize(
      static_cast<u32>(std::min<u64>(counts.vendorBinarySize, out.vendor_binary.size())));
#else
  (void)h;
  out.unavailable = "this build's Vulkan headers have no VK_EXT_device_fault";
#endif
  return out;
}

}  // namespace

void Device::set_lost_handler(DeviceLostHandler handler, void* context) noexcept {
  if (impl_ == nullptr) return;
  impl_->lost_handler = handler;
  impl_->lost_context = context;
}

bool Device::lost() const noexcept {
  return impl_ != nullptr && impl_->lost.load(std::memory_order_acquire);
}

// The messenger is what counts: a layer with no messenger (DeviceOptions::debug_messenger off, or a
// loader without debug utils) is active and unheard.
ValidationMessages Device::validation_messages() const noexcept {
  if (impl_ == nullptr) return {};
  ValidationMessages out = impl_->validation_messages.read();
  out.counted = impl_->features.validation && impl_->handles.messenger != VK_NULL_HANDLE;
  return out;
}

ValidationMessages Device::take_validation_messages() noexcept {
  if (impl_ == nullptr) return {};
  ValidationMessages out = impl_->validation_messages.take();
  out.counted = impl_->features.validation && impl_->handles.messenger != VK_NULL_HANDLE;
  return out;
}

void Device::report_lost(DeviceLostAt at, u64 value, u64 last_submitted, u64 last_completed,
                         bool simulated) const noexcept {
  if (impl_ == nullptr) return;
  if (impl_->lost.exchange(true, std::memory_order_acq_rel)) {
    // Another thread reported it first. With a handler it is ending the process (and bounding
    // itself); wait for that rather than run a second handler or race it to the exit.
    if (impl_->lost_handler != nullptr) {
      for (;;)
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return;
  }
  DeviceLost lost;
  lost.at = at;
  lost.value = value;
  lost.last_submitted = last_submitted;
  lost.last_completed = last_completed;
  lost.simulated = simulated;
  if (simulated) {
    lost.fault.unavailable = "a simulated loss (the test seam): the device has no fault to read";
  } else {
    lost.fault = read_fault(impl_->handles);
  }
  const DeviceFault& f = lost.fault;
  ENGINE_LOG_ERROR(log_lost, "the device was lost", log::field("at", device_lost_at_name(at)),
                   log::field("value", value), log::field("last_submitted", last_submitted),
                   log::field("last_completed", last_completed), log::field("simulated", simulated),
                   log::field("fault_read", f.read),
                   log::field("description", f.read ? f.description : f.unavailable),
                   log::field("addresses", static_cast<u64>(f.addresses.size())),
                   log::field("vendor_records", static_cast<u64>(f.vendors.size())),
                   log::field("vendor_binary_bytes", static_cast<u64>(f.vendor_binary.size())));
  for (const FaultAddress& a : f.addresses) {
    ENGINE_LOG_ERROR(log_lost, "fault address", log::field("kind", fault_address_kind_name(a.kind)),
                     log::field("address", hex_of(a.address)),
                     log::field("precision", a.precision));
  }
  for (const FaultVendorRecord& v : f.vendors) {
    ENGINE_LOG_ERROR(log_lost, "fault vendor record", log::field("description", v.description),
                     log::field("code", hex_of(v.code)), log::field("data", hex_of(v.data)));
  }
  if (impl_->lost_handler == nullptr) return;
  impl_->lost_handler(impl_->lost_context, lost);
  ENGINE_VERIFY(false, "Device::report_lost: the host's lost-device handler returned");
}

bool Device::create(const DeviceOptions& options, std::string* error) {
  ENGINE_VERIFY(impl_ == nullptr, "Device::create: already created");
  // A test's label against its devices, before anything can fail for want of a driver (roadmap
  // T170, foundation/gpu_lock/device_hold.h): outside CTest it does nothing.
  gpu_lock::note_device_open();
  caps_ = DeviceCaps{};
  requirements_.clear();
  verdict_ = DeviceVerdict{};

  Vector<AdapterInfo> adapters;
  if (!enumerate_adapters(adapters, error)) return false;
  if (options.adapter_index >= adapters.size()) {
    if (error != nullptr) *error = "no adapter at index " + std::to_string(options.adapter_index);
    return false;
  }

  auto* impl = static_cast<Impl*>(mem::allocate(sizeof(Impl), alignof(Impl)));
  std::construct_at(impl);
  impl->adapter = adapters[options.adapter_index];
  Handles& h = impl->handles;
  auto fail = [&](const char* what, VkResult result) {
    set_error(error, what, result);
    impl_ = impl;
    destroy();
    return false;
  };

  // ---- instance ----
  // Nothing is asked of the loader about the layer unless validation is on, nor about what the
  // layer brings unless its synchronization checks are (validation.h, R536).
  detail::ValidationOffer offer;
  if (options.validation) {
    offer.layer = has_layer(detail::k_validation_layer);
    if (offer.layer && options.synchronization_validation) {
      offer.validation_features =
          layer_offers(detail::k_validation_layer, detail::k_validation_features_extension);
    }
  }
  const detail::ValidationPlan validation =
      detail::plan_validation(options.validation, options.synchronization_validation, offer);
  const Vector<const char*>& layers = validation.layers;
  impl->features.validation = !layers.empty();
  if (options.validation && layers.empty()) {
    ENGINE_LOG_WARN(log_device,
                    "validation requested but VK_LAYER_KHRONOS_validation was not found");
  }
  if (validation.sync == detail::SyncChecks::not_offered) {
    ENGINE_LOG_WARN(log_device,
                    "synchronization validation requested but the layer does not offer it");
  }
  ExtensionSet instance_extensions;
  const VkResult instance_extensions_read = detail::read_list(
      instance_extensions.available, [](u32* room, VkExtensionProperties* entries) {
        return vkEnumerateInstanceExtensionProperties(nullptr, room, entries);
      });
  if (instance_extensions_read != VK_SUCCESS) {
    ENGINE_LOG_ERROR(log_device, "device refused: the instance's extensions could not be listed",
                     log::field("adapter", std::string_view(impl->adapter.name)),
                     log::field("result", result_name(instance_extensions_read)));
    return fail("vkEnumerateInstanceExtensionProperties", instance_extensions_read);
  }
  const bool debug_utils =
      options.debug_messenger && instance_extensions.enable_if_available("VK_EXT_debug_utils");
  for (u32 i = 0; i < options.instance_extension_count; ++i) {
    const char* name = options.instance_extensions[i];
    if (!instance_extensions.enable_if_available(name)) {
      if (error != nullptr) *error = std::string("instance extension not available: ") + name;
      impl_ = impl;
      destroy();
      return false;
    }
  }
  // Present ids, waits and display timing (below) need the surface-capabilities query's second
  // form on the instance. Asked for only by a caller that brought surface extensions — one that
  // presents — and only where it exists; nothing fails without it.
  const bool surface_capabilities2 =
      options.instance_extension_count > 0 &&
      instance_extensions.enable_if_available("VK_KHR_get_surface_capabilities2");
  // The colour spaces past sRGB non-linear — HDR10's PQ, scRGB's extended linear — are not even
  // listed by a surface unless the instance enables this (E39; docs/subsystems/gfx.md, "The HDR
  // branches"). Same rule: a presenting caller, only where the loader has it, and an
  // instance without it presents exactly as before, sRGB non-linear only.
  h.swapchain_colorspace = options.instance_extension_count > 0 &&
                           instance_extensions.enable_if_available("VK_EXT_swapchain_colorspace");
  // The layer's own, so not looked for in the loader's list; empty unless its checks are asked for.
  for (const char* name : validation.extensions) {
    instance_extensions.enabled.push_back(name);
  }

  VkApplicationInfo app{};
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "game_engine";
  app.pEngineName = "game_engine";
  app.apiVersion = VK_API_VERSION_1_3;
  VkDebugUtilsMessengerCreateInfoEXT messenger_info{};
  messenger_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
  messenger_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                   VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
  messenger_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
  messenger_info.pfnUserCallback = &debug_callback;
  // With no layer there is nothing to count, and the messenger is made exactly as it always was.
  if (impl->features.validation) messenger_info.pUserData = &impl->validation_messages;
  VkInstanceCreateInfo instance_info{};
  instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  instance_info.pApplicationInfo = &app;
  instance_info.enabledLayerCount = layers.size();
  instance_info.ppEnabledLayerNames = layers.data();
  instance_info.enabledExtensionCount = instance_extensions.enabled.size();
  instance_info.ppEnabledExtensionNames = instance_extensions.enabled.data();
  if (debug_utils) instance_info.pNext = &messenger_info;  // covers create/destroy too
  // The layer's synchronization checks, asked for in the instance's own chain.
  const VkValidationFeatureEnableEXT sync_checks =
      VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
  VkValidationFeaturesEXT validation_features{};
  if (validation.sync == detail::SyncChecks::enable) {
    validation_features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    validation_features.pNext = instance_info.pNext;
    validation_features.enabledValidationFeatureCount = 1;
    validation_features.pEnabledValidationFeatures = &sync_checks;
    instance_info.pNext = &validation_features;
  }
  if (const VkResult r = vkCreateInstance(&instance_info, nullptr, &h.instance); r != VK_SUCCESS) {
    return fail("vkCreateInstance", r);
  }
  impl->features.synchronization_validation = validation.sync == detail::SyncChecks::enable;
  volkLoadInstanceOnly(h.instance);
  detail::set_device_instance(h.instance);
  if (debug_utils) {
    vkCreateDebugUtilsMessengerEXT(h.instance, &messenger_info, nullptr, &h.messenger);
  }
  impl->features.debug_labels = debug_utils && vkCmdBeginDebugUtilsLabelEXT != nullptr &&
                                vkCmdEndDebugUtilsLabelEXT != nullptr;

  // ---- physical device: match the chosen adapter by ids and name ----
  // Listed again, because a handle belongs to its instance and `enumerate_adapters` destroyed the
  // one it listed them on. Both results are read (roadmap T527): an element the second call did not
  // write is a null handle, and Vulkan does not define a query of one. VK_INCOMPLETE is an answer
  // and not a failure: a device came between the two calls, and the `count` written are valid.
  u32 count = 0;
  VkResult listed = vkEnumeratePhysicalDevices(h.instance, &count, nullptr);
  Vector<VkPhysicalDevice> physicals(listed == VK_SUCCESS ? count : 0u);
  if (!physicals.empty()) {
    listed = vkEnumeratePhysicalDevices(h.instance, &count, physicals.data());
  }
  if (listed != VK_SUCCESS && listed != VK_INCOMPLETE) {
    ENGINE_LOG_ERROR(log_device, "device refused: the physical devices could not be listed",
                     log::field("adapter", std::string_view(impl->adapter.name)),
                     log::field("result", result_name(listed)));
    return fail("vkEnumeratePhysicalDevices", listed);
  }
  for (u32 i = 0; i < count && i < physicals.size(); ++i) {
    const VkPhysicalDevice p = physicals[i];
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(p, &props);
    if (props.vendorID == impl->adapter.vendor_id && props.deviceID == impl->adapter.device_id &&
        impl->adapter.name == props.deviceName) {
      h.physical = p;
      break;
    }
  }
  if (h.physical == VK_NULL_HANDLE) {
    ENGINE_LOG_ERROR(log_device, "device refused: the chosen adapter is not among the devices",
                     log::field("adapter", std::string_view(impl->adapter.name)),
                     log::field("devices", count),
                     log::field("incomplete", listed == VK_INCOMPLETE));
    return fail("adapter disappeared between enumeration and creation",
                VK_ERROR_INITIALIZATION_FAILED);
  }

  // ---- queues ----
  u32 family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(h.physical, &family_count, nullptr);
  Vector<VkQueueFamilyProperties> families(family_count);
  vkGetPhysicalDeviceQueueFamilyProperties(h.physical, &family_count, families.data());
  u32 graphics = UINT32_MAX;
  u32 compute = UINT32_MAX;
  u32 transfer = UINT32_MAX;
  for (u32 i = 0; i < family_count; ++i) {
    const VkQueueFlags flags = families[i].queueFlags;
    const bool g = (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
    const bool c = (flags & VK_QUEUE_COMPUTE_BIT) != 0;
    const bool t = (flags & VK_QUEUE_TRANSFER_BIT) != 0;
    if (g && c && graphics == UINT32_MAX) graphics = i;
    if (c && !g && compute == UINT32_MAX) compute = i;
    if (t && !g && !c && transfer == UINT32_MAX) transfer = i;
  }
  if (graphics == UINT32_MAX)
    return fail("no graphics+compute queue family", VK_ERROR_INITIALIZATION_FAILED);
  if (compute == UINT32_MAX) compute = graphics;
  if (transfer == UINT32_MAX) transfer = compute;
  impl->graphics_family = graphics;
  impl->compute_family = compute;
  impl->transfer_family = transfer;

  const float priority = 1.0f;
  Vector<VkDeviceQueueCreateInfo> queue_infos;
  for (const u32 family : {graphics, compute, transfer}) {
    bool seen = false;
    for (const VkDeviceQueueCreateInfo& q : queue_infos)
      seen = seen || q.queueFamilyIndex == family;
    if (seen) continue;
    VkDeviceQueueCreateInfo q{};
    q.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    queue_infos.push_back(q);
  }

  // ---- the requirements table decides whether this device is usable at all ----
  //
  // Read once, override, check, and then build the enabled chain from the *same* caps, so that
  // a profile which pretends a feature is absent creates a device that really lacks it and the
  // report cannot describe a device other than the one that was made.
  //
  // The extensions come first and are listed once, for the table here and for the names enabled
  // below (roadmap T533). Listed twice, a first answer that failed and a second that did not made a
  // device with no presentation, no mesh shaders and no ray tracing out of a card that has them. A
  // list that failed refuses the device whatever the table says, so the log has it here; the
  // refusal waits for the table, so that a device short of a Required row is told its rows.
  ExtensionSet device_extensions;
  bool device_extensions_cut = false;
  const VkResult device_extensions_read = detail::read_list(
      device_extensions.available,
      [&](u32* room, VkExtensionProperties* entries) {
        return vkEnumerateDeviceExtensionProperties(h.physical, nullptr, room, entries);
      },
      &device_extensions_cut);
  if (device_extensions_read != VK_SUCCESS) {
    ENGINE_LOG_ERROR(log_device, "device refused: its extensions could not be listed",
                     log::field("call", "vkEnumerateDeviceExtensionProperties"),
                     log::field("adapter", std::string_view(impl->adapter.name)),
                     log::field("result", result_name(device_extensions_read)));
  }
  if (device_extensions_cut) {
    // An answer and no refusal (roadmap T543): what is enabled below was all written by the driver.
    // What it left out is taken as absent, and neither a picture nor a timing says so.
    ENGINE_LOG_WARN(log_device,
                    "the device's extensions were cut short; one it has may be left out",
                    log::field("call", "vkEnumerateDeviceExtensionProperties"),
                    log::field("adapter", std::string_view(impl->adapter.name)),
                    log::field("result", result_name(VK_INCOMPLETE)),
                    log::field("listed", device_extensions.available.size()));
  }
  read_device_caps(h.physical,
                   {device_extensions.available.data(), device_extensions.available.size()}, caps_);
  std::string override_error;
  if (!apply_overrides(caps_, options.overrides, &override_error)) {
    if (error != nullptr) *error = "DeviceOptions::overrides: " + override_error;
    impl_ = impl;
    destroy();
    return false;
  }
  evaluate_requirements(caps_, requirements_);
  device_verdict(caps_, requirements(), verdict_);
  if (!verdict_.usable) {
    if (error != nullptr) {
      *error = "this device cannot run the renderer (" + std::to_string(verdict_.blocking.size()) +
               " requirement" + (verdict_.blocking.size() == 1 ? "" : "s") + " unmet): ";
      for (u32 i = 0; i < verdict_.blocking.size(); ++i) {
        if (i != 0) error->append("; ");
        error->append(verdict_.blocking[i]);
      }
    }
    impl_ = impl;
    destroy();
    return false;
  }

  // ---- extensions ----
  if (device_extensions_read != VK_SUCCESS) {
    // The table passed, and what it says is missing was read off no list: the verdict this leaves
    // behind is the adapters' report's, not usable and why.
    device_verdict(caps_, requirements(), verdict_, result_name(device_extensions_read));
    return fail("vkEnumerateDeviceExtensionProperties", device_extensions_read);
  }
  auto enable_ext = [&](const char* name, u32 wanted) {
    return wanted != 0 && device_extensions.enable_if_available(name);
  };
  impl->features.presentation = enable_ext("VK_KHR_swapchain", caps_.swapchain);
  // ---- presentation extras: when a frame reached the display ----
  //
  // Not rows of the requirements table: nothing the renderer draws depends on them, only a
  // presenting app's measurement and pacing (docs/subsystems/gfx.md, "Presentation";
  // docs/subsystems/apps.md, "Pacing"), and a device without them presents exactly as before.
  // So they are queried here, for this device, only when presentation is enabled and the
  // instance has the second surface-capabilities query — the one feature query outside
  // `read_device_caps`, kept to these three structs.
  VkPhysicalDevicePresentId2FeaturesKHR present_id2{};
  present_id2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR;
  VkPhysicalDevicePresentWait2FeaturesKHR present_wait2{};
  present_wait2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR;
  VkPhysicalDevicePresentTimingFeaturesEXT present_timing{};
  present_timing.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_TIMING_FEATURES_EXT;
  bool ext_present_id2 = false;
  bool ext_present_wait2 = false;
  bool ext_present_timing = false;
  if (impl->features.presentation && surface_capabilities2 &&
      device_extensions.has("VK_KHR_present_id2")) {
    present_id2.pNext = &present_wait2;
    present_wait2.pNext = &present_timing;
    VkPhysicalDeviceFeatures2 query{};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    query.pNext = &present_id2;
    vkGetPhysicalDeviceFeatures2(h.physical, &query);
    present_id2.pNext = nullptr;
    present_wait2.pNext = nullptr;
    present_timing.pNext = nullptr;
    ext_present_id2 = present_id2.presentId2 == VK_TRUE &&
                      device_extensions.enable_if_available("VK_KHR_present_id2");
    ext_present_wait2 = ext_present_id2 && present_wait2.presentWait2 == VK_TRUE &&
                        device_extensions.enable_if_available("VK_KHR_present_wait2");
    const bool calibrated = device_extensions.has("VK_KHR_calibrated_timestamps");
    ext_present_timing = ext_present_id2 && calibrated && present_timing.presentTiming == VK_TRUE &&
                         device_extensions.enable_if_available("VK_EXT_present_timing");
    if (ext_present_timing) device_extensions.enable_if_available("VK_KHR_calibrated_timestamps");
    present_wait2.presentWait2 = ext_present_wait2 ? VK_TRUE : VK_FALSE;
    present_timing.presentAtAbsoluteTime = VK_FALSE;  // nothing here schedules presents yet
    present_timing.presentAtRelativeTime = VK_FALSE;
  }
  h.present_id2 = ext_present_id2;
  h.present_wait2 = ext_present_wait2;
  h.present_timing = ext_present_timing;
  // The host's clock against the device's for the frame timer (W155; gpu_timer.h, "The frame's own
  // span"): not a row of the requirements table either, since nothing drawn depends on it, and a
  // device without it times its frames as before. Present timing enabled it already when it is on.
  h.calibrated_timestamps =
      ext_present_timing || device_extensions.enable_if_available("VK_KHR_calibrated_timestamps");
  // HDR10's static metadata (E39): the mastering display and the content's light levels an HDR
  // swapchain hands the display (Swapchain::set_hdr_metadata). A presentation extra like the three
  // above — no feature struct, nothing drawn depends on it — enabled with presentation where the
  // driver offers it, and a device without it presents an HDR chain with no metadata.
  h.hdr_metadata =
      impl->features.presentation && device_extensions.enable_if_available("VK_EXT_hdr_metadata");
  // The device's account of a fault (T212; device_lost.h): read once, on the first device loss.
  // Not a row of the requirements table — nothing drawn depends on it, and a device without it
  // reports a loss with no fault — so like the presentation extras it is queried here, its one
  // feature struct alone, and enabled wherever the driver offers it.
#if defined(VK_EXT_device_fault)
  VkPhysicalDeviceFaultFeaturesEXT fault{};
  fault.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT;
  if (device_extensions.has("VK_EXT_device_fault")) {
    VkPhysicalDeviceFeatures2 query{};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    query.pNext = &fault;
    vkGetPhysicalDeviceFeatures2(h.physical, &query);
    fault.pNext = nullptr;
    h.device_fault = fault.deviceFault == VK_TRUE &&
                     device_extensions.enable_if_available("VK_EXT_device_fault");
    h.device_fault_vendor_binary = h.device_fault && fault.deviceFaultVendorBinary == VK_TRUE;
    fault.deviceFaultVendorBinary = h.device_fault_vendor_binary ? VK_TRUE : VK_FALSE;
  }
#endif
  // The driver's own statistics of each pipeline it makes (R205; gfx.md, "What the driver says a
  // pipeline costs"): a debug switch, because asking for them is a creation flag the pipeline
  // cache keys on, so a run with it compiles cold whatever the cache holds.
#if defined(VK_KHR_pipeline_executable_properties)
  VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executable{};
  executable.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
  if (pipeline_statistics_switched_on() &&
      device_extensions.has("VK_KHR_pipeline_executable_properties")) {
    VkPhysicalDeviceFeatures2 query{};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    query.pNext = &executable;
    vkGetPhysicalDeviceFeatures2(h.physical, &query);
    executable.pNext = nullptr;
    h.pipeline_statistics =
        executable.pipelineExecutableInfo == VK_TRUE &&
        device_extensions.enable_if_available("VK_KHR_pipeline_executable_properties");
  }
#endif
  const bool ext_mesh = enable_ext("VK_EXT_mesh_shader", caps_.mesh_shader);
  const bool ext_deferred =
      enable_ext("VK_KHR_deferred_host_operations", caps_.deferred_host_operations);
  const bool ext_as =
      ext_deferred && enable_ext("VK_KHR_acceleration_structure", caps_.acceleration_structure);
  const bool ext_rt =
      ext_as && enable_ext("VK_KHR_ray_tracing_pipeline", caps_.ray_tracing_pipeline);
  const bool ext_rq = ext_as && enable_ext("VK_KHR_ray_query", caps_.ray_query);
  if (ext_as) {
    device_extensions.enable_if_available("VK_KHR_ray_tracing_maintenance1");
    device_extensions.enable_if_available("VK_KHR_ray_tracing_position_fetch");
  }
  const bool ext_cluster = ext_as && enable_ext("VK_NV_cluster_acceleration_structure",
                                                caps_.cluster_acceleration_structure);
  // Opacity micromaps (R120) only beside the cluster extension: the cluster records are the only
  // structures the renderer attaches them to.
  const bool ext_micromap =
      ext_cluster && enable_ext("VK_EXT_opacity_micromap", caps_.opacity_micromap);
  const bool ext_descriptor_buffer =
      enable_ext("VK_EXT_descriptor_buffer", caps_.descriptor_buffer);
  const bool ext_decompression =
      enable_ext("VK_EXT_memory_decompression", caps_.memory_decompression);
  // No feature struct and no device functions of its own: enabling it is what makes
  // vkGetPhysicalDeviceMemoryProperties2 fill VkPhysicalDeviceMemoryBudgetPropertiesEXT.
  impl->features.memory_budget = enable_ext("VK_EXT_memory_budget", caps_.memory_budget);

  // ---- features: enable exactly what `caps_` says, and nothing else ----
  //
  // There is no second vkGetPhysicalDeviceFeatures2 here. `read_device_caps` did the query, the
  // overrides edited the answer, and the chain below is built from that answer — which is what
  // makes an override real: `absent: ["VK_EXT_mesh_shader"]` does not merely hide a row from the
  // report, it creates a device on which `create_mesh_pipeline` fails exactly as it would on a
  // Maxwell card.
  auto on = [](u32 value) { return value != 0 ? VK_TRUE : VK_FALSE; };

  VkPhysicalDeviceFeatures base{};
  base.multiDrawIndirect = VK_TRUE;
  base.samplerAnisotropy = on(caps_.sampler_anisotropy);
  base.textureCompressionBC = on(caps_.texture_compression_bc);
  base.shaderInt64 = VK_TRUE;  // Required row: every push block carries uint64_t addresses.
  base.fillModeNonSolid = on(caps_.fill_mode_non_solid);
  base.shaderInt16 = on(caps_.shader_int16);
  base.fragmentStoresAndAtomics = on(caps_.fragment_stores_and_atomics);
  base.vertexPipelineStoresAndAtomics = on(caps_.vertex_pipeline_stores_and_atomics);
  base.geometryShader = on(caps_.geometry_shader);
  base.fullDrawIndexUint32 = on(caps_.full_draw_index_uint32);
  base.shaderStorageImageWriteWithoutFormat = on(caps_.shader_storage_image_write_without_format);
  base.shaderStorageImageReadWithoutFormat = on(caps_.shader_storage_image_read_without_format);
  impl->features.sampler_anisotropy = caps_.sampler_anisotropy != 0;
  impl->features.texture_compression_bc = caps_.texture_compression_bc != 0;
  impl->features.geometry_shader = caps_.geometry_shader != 0;
  impl->features.full_draw_index_uint32 = caps_.full_draw_index_uint32 != 0;
  impl->features.shader_int64 = true;

  VkPhysicalDeviceVulkan11Features e11{};
  e11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
  e11.shaderDrawParameters = on(caps_.shader_draw_parameters);
  e11.storageBuffer16BitAccess = on(caps_.storage_buffer_16bit_access);
  VkPhysicalDeviceVulkan12Features e12{};
  e12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  e12.bufferDeviceAddress = VK_TRUE;
  e12.descriptorIndexing = VK_TRUE;
  e12.runtimeDescriptorArray = VK_TRUE;
  e12.descriptorBindingPartiallyBound = VK_TRUE;
  e12.descriptorBindingVariableDescriptorCount =
      on(caps_.descriptor_binding_variable_descriptor_count);
  e12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
  e12.descriptorBindingStorageBufferUpdateAfterBind =
      on(caps_.descriptor_binding_storage_buffer_update_after_bind);
  e12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
  e12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
  e12.shaderStorageBufferArrayNonUniformIndexing =
      on(caps_.shader_storage_buffer_array_non_uniform_indexing);
  e12.timelineSemaphore = VK_TRUE;
  e12.scalarBlockLayout = VK_TRUE;
  e12.hostQueryReset = VK_TRUE;
  e12.drawIndirectCount = VK_TRUE;
  e12.shaderInt8 = on(caps_.shader_int8);
  e12.storageBuffer8BitAccess = on(caps_.storage_buffer_8bit_access);
  e12.shaderFloat16 = on(caps_.shader_float16);
  e12.samplerFilterMinmax = on(caps_.sampler_filter_minmax);
  e12.shaderBufferInt64Atomics = on(caps_.shader_buffer_int64_atomics);
  impl->features.buffer_int64_atomics = caps_.shader_buffer_int64_atomics != 0;
  VkPhysicalDeviceVulkan13Features e13{};
  e13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  e13.dynamicRendering = VK_TRUE;
  e13.synchronization2 = VK_TRUE;
  e13.maintenance4 = VK_TRUE;
  e13.shaderDemoteToHelperInvocation = on(caps_.shader_demote_to_helper_invocation);
  e13.subgroupSizeControl = on(caps_.subgroup_size_control);
  e13.computeFullSubgroups = on(caps_.compute_full_subgroups);
  // R402: the pipeline queue's cache-only ask (pipeline_batch.h, `PipelineJobScope`).
  e13.pipelineCreationCacheControl = on(caps_.pipeline_creation_cache_control);
  impl->features.pipeline_cache_control = caps_.pipeline_creation_cache_control != 0;

  VkPhysicalDeviceMeshShaderFeaturesEXT mesh{};
  mesh.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
  mesh.meshShader = VK_TRUE;
  mesh.taskShader = on(caps_.task_shader);
  VkPhysicalDeviceAccelerationStructureFeaturesKHR as{};
  as.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
  as.accelerationStructure = VK_TRUE;
  VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt{};
  rt.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
  rt.rayTracingPipeline = VK_TRUE;
  VkPhysicalDeviceRayQueryFeaturesKHR rq{};
  rq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
  rq.rayQuery = VK_TRUE;
  VkPhysicalDeviceDescriptorBufferFeaturesEXT db{};
  db.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT;
  db.descriptorBuffer = VK_TRUE;
#if defined(VK_NV_cluster_acceleration_structure)
  VkPhysicalDeviceClusterAccelerationStructureFeaturesNV cluster{};
  cluster.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV;
  cluster.clusterAccelerationStructure = VK_TRUE;
#endif
#if defined(VK_EXT_opacity_micromap)
  VkPhysicalDeviceOpacityMicromapFeaturesEXT micromap{};
  micromap.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
  micromap.micromap = VK_TRUE;
#endif
#if defined(VK_EXT_memory_decompression)
  VkPhysicalDeviceMemoryDecompressionFeaturesEXT decompression{};
  decompression.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_DECOMPRESSION_FEATURES_EXT;
  decompression.memoryDecompression = VK_TRUE;
#endif

  VkPhysicalDeviceFeatures2 enable{};
  enable.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  enable.features = base;
  // Every feature struct starts with sType and pNext, so a VkBaseOutStructure view links them.
  void** tail = &enable.pNext;
  auto link = [&](VkBaseOutStructure* node) {
    *tail = node;
    tail = reinterpret_cast<void**>(&node->pNext);
  };
  link(reinterpret_cast<VkBaseOutStructure*>(&e11));
  link(reinterpret_cast<VkBaseOutStructure*>(&e12));
  link(reinterpret_cast<VkBaseOutStructure*>(&e13));
  if (ext_mesh) {
    link(reinterpret_cast<VkBaseOutStructure*>(&mesh));
    impl->features.mesh_shader = true;
  }
  if (ext_as) {
    link(reinterpret_cast<VkBaseOutStructure*>(&as));
    impl->features.acceleration_structure = true;
  }
  if (ext_rt) {
    link(reinterpret_cast<VkBaseOutStructure*>(&rt));
    impl->features.ray_tracing_pipeline = true;
  }
  if (ext_rq) {
    link(reinterpret_cast<VkBaseOutStructure*>(&rq));
    impl->features.ray_query = true;
  }
  if (ext_descriptor_buffer) {
    link(reinterpret_cast<VkBaseOutStructure*>(&db));
    impl->features.descriptor_buffer = true;
  }
#if defined(VK_NV_cluster_acceleration_structure)
  if (ext_cluster) {
    link(reinterpret_cast<VkBaseOutStructure*>(&cluster));
    impl->features.cluster_acceleration_structure = true;
    // The one cluster limit a *scene* can exceed (DeviceFeatures::cluster_max_geometry_index).
    VkPhysicalDeviceClusterAccelerationStructurePropertiesNV limits{};
    limits.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_PROPERTIES_NV;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &limits;
    vkGetPhysicalDeviceProperties2(h.physical, &properties);
    impl->features.cluster_max_geometry_index = limits.maxClusterGeometryIndex;
  }
#endif
#if defined(VK_EXT_opacity_micromap)
  if (ext_micromap) {
    link(reinterpret_cast<VkBaseOutStructure*>(&micromap));
    impl->features.opacity_micromap = true;
  }
#else
  (void)ext_micromap;
#endif
#if defined(VK_EXT_memory_decompression)
  if (ext_decompression) {
    link(reinterpret_cast<VkBaseOutStructure*>(&decompression));
    impl->features.memory_decompression = true;
  }
#endif
  if (ext_present_id2) link(reinterpret_cast<VkBaseOutStructure*>(&present_id2));
  if (ext_present_wait2) link(reinterpret_cast<VkBaseOutStructure*>(&present_wait2));
  if (ext_present_timing) link(reinterpret_cast<VkBaseOutStructure*>(&present_timing));
#if defined(VK_EXT_device_fault)
  if (h.device_fault) link(reinterpret_cast<VkBaseOutStructure*>(&fault));
#endif
#if defined(VK_KHR_pipeline_executable_properties)
  if (h.pipeline_statistics) link(reinterpret_cast<VkBaseOutStructure*>(&executable));
#endif
  *tail = nullptr;

  VkDeviceCreateInfo device_info{};
  device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  device_info.pNext = &enable;
  device_info.queueCreateInfoCount = queue_infos.size();
  device_info.pQueueCreateInfos = queue_infos.data();
  device_info.enabledExtensionCount = device_extensions.enabled.size();
  device_info.ppEnabledExtensionNames = device_extensions.enabled.data();
  // The machine-wide GPU lock, where the test environment asks for it: every process that opens
  // a device opens it here, so this is the one place a test's GPU use is gated, and a test that
  // never gets this far never touches the lock. It may wait, and a wait that runs out ends the
  // process with 75 before anything reached the GPU (foundation/gpu_lock/device_hold.h).
  (void)impl->gpu_hold.acquire();
  if (const VkResult r = vkCreateDevice(h.physical, &device_info, nullptr, &h.device);
      r != VK_SUCCESS) {
    return fail("vkCreateDevice", r);
  }
  volkLoadDevice(h.device);
  vkGetDeviceQueue(h.device, graphics, 0, &h.graphics_queue);
  vkGetDeviceQueue(h.device, compute, 0, &h.compute_queue);
  vkGetDeviceQueue(h.device, transfer, 0, &h.transfer_queue);

  // ---- allocator ----
  VmaVulkanFunctions functions{};
  functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
  functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
  VmaAllocatorCreateInfo allocator_info{};
  allocator_info.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
  allocator_info.physicalDevice = h.physical;
  allocator_info.device = h.device;
  allocator_info.instance = h.instance;
  allocator_info.vulkanApiVersion = VK_API_VERSION_1_3;
  allocator_info.pVulkanFunctions = &functions;
  if (const VkResult r = vmaCreateAllocator(&allocator_info, &h.allocator); r != VK_SUCCESS) {
    return fail("vmaCreateAllocator", r);
  }

  // ---- immediate command pool ----
  VkCommandPoolCreateInfo pool_info{};
  pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pool_info.flags =
      VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pool_info.queueFamilyIndex = graphics;
  if (const VkResult r = vkCreateCommandPool(h.device, &pool_info, nullptr, &h.immediate_pool);
      r != VK_SUCCESS) {
    return fail("vkCreateCommandPool", r);
  }

  // ---- pipeline cache (pipeline_cache.h): never a reason to fail ----
  open_pipeline_cache(options, h, impl->pipeline_cache, impl->cache_bytes, impl->keep, impl->lists);
  impl->pipelines = std::make_unique<detail::PipelineRecorder>();
  impl->pipelines->shader_salt = shader_salt_switch();  // R377: set once, read by every module
  if (!impl->pipelines->shader_salt.empty()) {
    ENGINE_LOG_INFO(log_device, "shader salt",
                    log::field("salt", std::string_view(impl->pipelines->shader_salt)));
  }
  // T417 (pipeline_batch.h, "The record of slow creations"): what every key of this device carries,
  // and the record's file, from the one environment read this costs a run that keeps none.
  if (impl->features.opacity_micromap) impl->pipelines->key_bits |= detail::k_key_micromaps;
  if (h.pipeline_statistics) impl->pipelines->key_bits |= detail::k_key_statistics;
  impl->pipelines->slow_record = gpu_lock::log_beside(gpu_lock::hold_log_path(), "pipelines");
  // T417 (pipeline_record.h): the run's record of requests, one more read of the environment and a
  // null pointer without it. A salted device records nothing: its shaders are no build's.
  if (impl->pipelines->shader_salt.empty())
    impl->pipelines->record = detail::pipeline_record_file(pipeline_record_switch());
  h.pipelines = impl->pipelines.get();

  impl_ = impl;
  ENGINE_LOG_INFO(log_device, "device created",
                  log::field("adapter", std::string_view(impl->adapter.name)),
                  log::field("api", std::string_view(impl->adapter.api_version)),
                  log::field("mesh_shader", impl->features.mesh_shader),
                  log::field("ray_tracing", impl->features.ray_tracing_pipeline),
                  // Beside the pipeline flag, because the pipeline alone is what made a Pascal
                  // card that cannot trace one of this engine's rays read as a ray tracing one.
                  log::field("ray_query", impl->features.ray_query),
                  log::field("cluster_as", impl->features.cluster_acceleration_structure),
                  log::field("descriptor_buffer", impl->features.descriptor_buffer),
                  log::field("validation", impl->features.validation),
                  // Whether a loss will say what faulted (device_lost.h, T212).
                  log::field("device_fault", h.device_fault),
                  log::field("device_fault_vendor_binary", h.device_fault_vendor_binary));
  return true;
}

void Device::destroy() noexcept {
  if (impl_ == nullptr) return;
  Handles& h = impl_->handles;
  if (h.device != VK_NULL_HANDLE) vkDeviceWaitIdle(h.device);
  // R381: every opened list's cache but the last, each into its own file; the last is the
  // device's one cache by then, and goes as that does.
  for (u32 i = 0; i < impl_->lists.opened.size(); ++i) {
    impl_->use_list(i);
    if (i + 1 == impl_->lists.opened.size() || h.pipeline_cache == VK_NULL_HANDLE) continue;
    (void)save_pipeline_cache();
    vkDestroyPipelineCache(h.device, h.pipeline_cache, nullptr);
  }
  if (h.pipeline_cache != VK_NULL_HANDLE) {
    (void)save_pipeline_cache();
    vkDestroyPipelineCache(h.device, h.pipeline_cache, nullptr);
    h.pipeline_cache = VK_NULL_HANDLE;
  }
  if (h.immediate_pool != VK_NULL_HANDLE) vkDestroyCommandPool(h.device, h.immediate_pool, nullptr);
  if (h.allocator != nullptr) vmaDestroyAllocator(h.allocator);
  if (h.device != VK_NULL_HANDLE) vkDestroyDevice(h.device, nullptr);
  // The GPU lock goes with the device: vkDestroyDevice has returned, so nothing of this process
  // is on the GPU any more, and the instance's teardown below touches no GPU. Released here rather
  // than after it so that a crash in that teardown does not leave the GPU spoken for until the
  // lease runs out — which is what engine-host did on every exit after `gpu.adapters` had run
  // beside an open device, until volk_instance.h (gfx.md, "One live device per process").
  impl_->gpu_hold.release();
  // volk's instance table is this instance's again even if something loaded another meanwhile
  // (volk_instance.h), and stops being named as live before the instance goes.
  if (h.instance != VK_NULL_HANDLE && detail::device_instance() == h.instance) {
    volkLoadInstanceOnly(h.instance);
  }
  if (h.messenger != VK_NULL_HANDLE)
    vkDestroyDebugUtilsMessengerEXT(h.instance, h.messenger, nullptr);
  if (detail::device_instance() == h.instance) detail::set_device_instance(VK_NULL_HANDLE);
  if (h.instance != VK_NULL_HANDLE) vkDestroyInstance(h.instance, nullptr);
  h.pipelines = nullptr;
  std::destroy_at(impl_);
  mem::deallocate(impl_, sizeof(Impl), alignof(Impl));
  impl_ = nullptr;
}

// ---- resources -------------------------------------------------------------------------------

namespace {
thread_local u64 t_buffers_created = 0;
thread_local u64 t_device_waits = 0;
}  // namespace

u64 buffers_created_on_thread() noexcept { return t_buffers_created; }

u64 device_waits_on_thread() noexcept { return t_device_waits; }

namespace detail {
void count_device_wait() noexcept { ++t_device_waits; }
}  // namespace detail

bool create_buffer(const Device& device, u64 size, BufferUsage usage, bool host_visible,
                   BufferResource& out, std::string* error) {
  ++t_buffers_created;
  MemoryAsk ask;
  ask.bytes = size;
  if (detail::memory_refused(ask)) {  // a test's scope (memory_refusal.h, R495); false without one
    set_error(error, "vmaCreateBuffer", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    return false;
  }
  const Handles& h = device.handles();
  VkBufferCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  info.size = size;
  info.usage = vk::native(usage);
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VmaAllocationCreateInfo alloc{};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  if (host_visible) {
    alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.requiredFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  }
  VmaAllocationInfo result_info{};
  VkBuffer buffer = VK_NULL_HANDLE;
  VmaAllocation allocation = nullptr;
  const VkResult r =
      vmaCreateBuffer(h.allocator, &info, &alloc, &buffer, &allocation, &result_info);
  if (r != VK_SUCCESS) {
    set_error(error, "vmaCreateBuffer", r);
    return false;
  }
  out.buffer = vk::wrap(buffer);
  out.allocation = vk::wrap(allocation);
  out.size = size;
  out.mapped = result_info.pMappedData;
  if (size >= k_large_buffer_min_bytes && detail::large_buffer_logged(size))  // device_memory.h
    detail::note_large_buffer(reinterpret_cast<u64>(allocation), size, host_visible);
  out.address = 0;
  if (any(usage & BufferUsage::ShaderDeviceAddress)) {
    VkBufferDeviceAddressInfo address_info{};
    address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    address_info.buffer = buffer;
    out.address = vkGetBufferDeviceAddress(h.device, &address_info);
  }
  return true;
}

void destroy_buffer(const Device& device, BufferResource& buffer) noexcept {
  if (!buffer.buffer) return;
  if (buffer.size >= k_large_buffer_min_bytes && detail::large_buffer_logged(buffer.size))
    detail::forget_large_buffer(reinterpret_cast<u64>(vk::native(buffer.allocation)));
  vmaDestroyBuffer(device.handles().allocator, vk::native(buffer.buffer),
                   vk::native(buffer.allocation));
  buffer = BufferResource{};
}

bool image_extent_fits(u32 width, u32 height, u32 max_dimension, std::string* error) {
  if (max_dimension == 0 || (width <= max_dimension && height <= max_dimension)) return true;
  if (error != nullptr) {
    *error = "a " + std::to_string(width) + " x " + std::to_string(height) +
             " image is past this device's largest 2D image side, " +
             std::to_string(max_dimension) + " (maxImageDimension2D)";
  }
  return false;
}

bool create_image_2d(const Device& device, u32 width, u32 height, Format format, ImageUsage usage,
                     ImageResource& out, std::string* error) {
  if (!image_extent_fits(width, height, device.caps().max_image_dimension_2d, error)) {
    out = ImageResource{};
    return false;
  }
  MemoryAsk ask;
  ask.width = width;
  ask.height = height;
  if (detail::memory_refused(ask)) {  // as `create_buffer`'s
    set_error(error, "vmaCreateImage", VK_ERROR_OUT_OF_DEVICE_MEMORY);
    return false;
  }
  const Handles& h = device.handles();
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = vk::native(format);
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = vk::native(usage);
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo alloc{};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  VmaAllocationInfo allocation_info{};
  VkImage image = VK_NULL_HANDLE;
  VmaAllocation allocation = nullptr;
  const VkResult r =
      vmaCreateImage(h.allocator, &info, &alloc, &image, &allocation, &allocation_info);
  if (r != VK_SUCCESS) {
    set_error(error, "vmaCreateImage", r);
    return false;
  }
  out.image = vk::wrap(image);
  out.allocation = vk::wrap(allocation);
  out.format = format;
  out.width = width;
  out.height = height;
  out.levels = 1;
  out.bytes = allocation_info.size;
  return true;
}

void destroy_image(const Device& device, ImageResource& image) noexcept {
  if (!image.image) return;
  vmaDestroyImage(device.handles().allocator, vk::native(image.image),
                  vk::native(image.allocation));
  image = ImageResource{};
}

// ---- commands --------------------------------------------------------------------------------

bool submit_immediate(const Device& device, RecordFn record, void* context, std::string* error) {
  detail::count_device_wait();
  const Handles& h = device.handles();
  VkCommandBufferAllocateInfo alloc{};
  alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  alloc.commandPool = h.immediate_pool;
  alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  alloc.commandBufferCount = 1;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  if (const VkResult r = vkAllocateCommandBuffers(h.device, &alloc, &commands); r != VK_SUCCESS) {
    set_error(error, "vkAllocateCommandBuffers", r);
    return false;
  }
  VkCommandBufferBeginInfo begin{};
  begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(commands, &begin);
  record(vk::command_list(commands), context);
  vkEndCommandBuffer(commands);

  VkFenceCreateInfo fence_info{};
  fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  VkFence fence = VK_NULL_HANDLE;
  vkCreateFence(h.device, &fence_info, nullptr, &fence);
  VkCommandBufferSubmitInfo command_info{};
  command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
  command_info.commandBuffer = commands;
  VkSubmitInfo2 submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
  submit.commandBufferInfoCount = 1;
  submit.pCommandBufferInfos = &command_info;
  VkResult r = vkQueueSubmit2(h.graphics_queue, 1, &submit, fence);
  if (r == VK_SUCCESS) r = vkWaitForFences(h.device, 1, &fence, VK_TRUE, UINT64_MAX);
  vkDestroyFence(h.device, fence, nullptr);
  vkFreeCommandBuffers(h.device, h.immediate_pool, 1, &commands);
  // The host's turn (device_lost.h); with no handler this returns and the error below stands.
  if (r == VK_ERROR_DEVICE_LOST) device.report_lost(DeviceLostAt::immediate, 0, 0, 0);
  if (r != VK_SUCCESS) {
    set_error(error, "submit_immediate", r);
    return false;
  }
  return true;
}

void image_barrier(VkCommandBuffer commands, VkImage image, VkImageLayout old_layout,
                   VkImageLayout new_layout, VkPipelineStageFlags2 src_stage,
                   VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
                   VkAccessFlags2 dst_access) noexcept {
  VkImageMemoryBarrier2 barrier{};
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  barrier.srcStageMask = src_stage;
  barrier.srcAccessMask = src_access;
  barrier.dstStageMask = dst_stage;
  barrier.dstAccessMask = dst_access;
  barrier.oldLayout = old_layout;
  barrier.newLayout = new_layout;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = image;
  barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo dependency{};
  dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dependency.imageMemoryBarrierCount = 1;
  dependency.pImageMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(commands, &dependency);
}

}  // namespace engine::gfx

// ---- shaders and pipelines -------------------------------------------------------------------

namespace engine::gfx {

ShaderModuleHandle create_shader_module(const Device& device, const unsigned char* spirv,
                                        usize bytes, std::string* error) {
  return detail::make_shader_module(device, spirv, bytes, hash_bytes(spirv, bytes), error);
}

ShaderModuleHandle detail::make_shader_module(const Device& device, const unsigned char* spirv,
                                              usize bytes, u64 spirv_hash, std::string* error) {
  if (bytes == 0 || (bytes % 4) != 0 || (reinterpret_cast<std::uintptr_t>(spirv) % 4) != 0) {
    if (error != nullptr) *error = "SPIR-V must be a non-empty, 4-byte-aligned multiple of 4 bytes";
    return {};
  }
  VkShaderModuleCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  info.codeSize = bytes;
  info.pCode = reinterpret_cast<const u32*>(spirv);
  // R377: under ENGINE_SHADER_SALT every module is new to every cache keyed by its bytes, and the
  // program the driver compiles is the same (`salt_spirv`).
  Vector<u32> salted;
  if (const detail::PipelineRecorder* recorder = device.handles().pipelines;
      recorder != nullptr && !recorder->shader_salt.empty()) {
    if (!salt_spirv(std::span<const u32>(reinterpret_cast<const u32*>(spirv), bytes / 4),
                    recorder->shader_salt, salted, error)) {
      return {};
    }
    info.codeSize = usize{salted.size()} * 4u;
    info.pCode = salted.data();
    // The salted bytes are a function of these two, so their hashes together are the module's.
    spirv_hash = hash_bytes(recorder->shader_salt.data(), recorder->shader_salt.size(), spirv_hash);
  }
  VkShaderModule module = VK_NULL_HANDLE;
  const VkResult r = vkCreateShaderModule(device.handles().device, &info, nullptr, &module);
  if (r != VK_SUCCESS) {
    set_error(error, "vkCreateShaderModule", r);
    return {};
  }
  // Known by its size, and by its name once the library names it, for the pipelines' timings.
  // The bytes' hash is kept beside them for its pipelines' keys (T417), taken once a module: a
  // creation reads no SPIR-V.
  if (detail::PipelineRecorder* recorder = device.handles().pipelines; recorder != nullptr)
    detail::register_module(*recorder, vk::wrap(module), info.codeSize, spirv_hash);
  return vk::wrap(module);
}

namespace {

// The instructions the debug section follows in a module's logical layout (the SPIR-V
// specification, 2.4): capabilities, extensions, imports, the memory model, the entry points and
// their execution modes.
bool before_debug_section(u32 opcode) noexcept {
  switch (opcode) {
    case 17u:   // OpCapability
    case 10u:   // OpExtension
    case 11u:   // OpExtInstImport
    case 14u:   // OpMemoryModel
    case 15u:   // OpEntryPoint
    case 16u:   // OpExecutionMode
    case 331u:  // OpExecutionModeId
      return true;
    default: return false;
  }
}

constexpr u32 k_op_source_extension = 4u;
constexpr u32 k_spirv_header_words = 5u;

}  // namespace

bool salt_spirv(std::span<const u32> words, std::string_view salt, Vector<u32>& out,
                std::string* error) {
  out.clear();
  if (words.size() < k_spirv_header_words || words[0] != 0x07230203u) {
    if (error != nullptr) *error = "salt_spirv: not a SPIR-V module";
    return false;
  }
  usize at = k_spirv_header_words;
  while (at < words.size()) {
    const usize count = words[at] >> 16;
    if (count == 0 || count > words.size() - at) {
      if (error != nullptr) *error = "salt_spirv: an instruction overruns the module";
      return false;
    }
    if (!before_debug_section(words[at] & 0xffffu)) break;
    at += count;
  }
  // A literal string: its bytes, a nul, zeros to the word's end (one word of zeros when the bytes
  // fill their last word exactly).
  std::string text = "engine-salt ";
  text.append(salt.data(), salt.size());
  const usize string_words = text.size() / 4u + 1u;
  const usize instruction_words = 1u + string_words;
  if (instruction_words > 0xffffu || words.size() + instruction_words > 0xffffffffu) {
    if (error != nullptr) *error = "salt_spirv: the salt is too long";
    return false;
  }
  out.reserve(static_cast<u32>(words.size() + instruction_words));
  for (usize i = 0; i < at; ++i)
    out.push_back(words[i]);
  out.push_back(static_cast<u32>(instruction_words << 16) | k_op_source_extension);
  for (usize w = 0; w < string_words; ++w) {
    u32 word = 0;
    for (usize b = 0; b < 4u; ++b) {
      const usize i = w * 4u + b;
      if (i < text.size()) word |= u32{static_cast<u8>(text[i])} << (8u * b);
    }
    out.push_back(word);
  }
  for (usize i = at; i < words.size(); ++i)
    out.push_back(words[i]);
  return true;
}

void destroy_shader_module(const Device& device, ShaderModuleHandle module) noexcept {
  if (!module) return;
  if (detail::PipelineRecorder* recorder = device.handles().pipelines; recorder != nullptr)
    detail::forget_module(*recorder, module);
  vkDestroyShaderModule(device.handles().device, vk::native(module), nullptr);
}

namespace {

// **The driver's shader cache does not know the micromaps** (R120b; renderer.md, "Opacity
// micromaps"). On the RTX 5090's driver 617.42 a pipeline the driver compiled on a device without
// VK_EXT_opacity_micromap — every run before R120, any run that removed the row — is found again in
// its own disk cache by a device with the extension, and its ray queries then trace every micromap
// as if it were not there: the same quad, fully transparent by its special index, was hit on 1,998
// of 1,998 pixels by the reused compile and on 0 by a fresh one (rt_cluster_tests.cpp, "a shader
// compiled without micromaps is not reused with them"). So every pipeline a device with micromaps
// makes carries one specialization constant no shader declares: the same behaviour (a map entry for
// an id the module does not use changes nothing, by the Vulkan spec) and a different key in the
// driver's cache and in ours (pipeline_cache.h), so the two devices never share a compile.
constexpr u32 k_micromap_key_id = 0x7e0a0120u;
constexpr u32 k_micromap_key_value = 0x314d4d4fu;  // "OMM1"

const VkSpecializationInfo* micromap_key(const Device& device) noexcept {
  static constexpr VkSpecializationMapEntry k_entry{k_micromap_key_id, 0, sizeof(u32)};
  static constexpr u32 k_value = k_micromap_key_value;
  static const VkSpecializationInfo k_info{1, &k_entry, sizeof(u32), &k_value};
  return device.features().opacity_micromap ? &k_info : nullptr;
}

// A pipeline's specialization constants (pipeline.h, `Specialization`; R177) and the micromap key
// beside them, in storage the caller keeps until its `vkCreate*Pipelines` returns. Null when the
// pipeline sets none and the device has no micromaps: the bytes every pipeline had before.
struct SpecializationStorage {
  VkSpecializationMapEntry entries[k_max_specialization + 1]{};
  u32 data[k_max_specialization + 1]{};
  VkSpecializationInfo info{};
};
const VkSpecializationInfo* specialization_info(const Device& device, const Specialization& spec,
                                                SpecializationStorage& storage) noexcept {
  if (spec.count == 0) return micromap_key(device);
  u32 n = 0;
  for (; n < spec.count && n < k_max_specialization; ++n) {
    storage.entries[n] = VkSpecializationMapEntry{spec.ids[n], n * u32{sizeof(u32)}, sizeof(u32)};
    storage.data[n] = spec.values[n];
  }
  if (device.features().opacity_micromap) {
    storage.entries[n] =
        VkSpecializationMapEntry{k_micromap_key_id, n * u32{sizeof(u32)}, sizeof(u32)};
    storage.data[n] = k_micromap_key_value;
    ++n;
  }
  storage.info = VkSpecializationInfo{n, storage.entries, n * sizeof(u32), storage.data};
  return &storage.info;
}

// Every create call ends here (pipeline_batch.h): recorded when the calling thread holds the
// device's open batch, made and timed now otherwise. Defined after the mesh pipelines.
bool create_or_record(const Device& device, detail::PipelineRequest& request, std::string* error);

}  // namespace

bool create_compute_pipeline(const Device& device, ShaderModuleHandle module, const char* entry,
                             std::span<const DescriptorSetLayoutHandle> set_layouts,
                             u32 push_constant_bytes, ComputePipeline& out, std::string* error) {
  return create_compute_pipeline(device, module, entry, set_layouts, push_constant_bytes,
                                 Specialization{}, out, error);
}

bool create_compute_pipeline(const Device& device, ShaderModuleHandle module, const char* entry,
                             std::span<const DescriptorSetLayoutHandle> set_layouts,
                             u32 push_constant_bytes, const Specialization& specialization,
                             ComputePipeline& out, std::string* error) {
  const Handles& h = device.handles();
  // The handles carry the set layouts' own bits; a pipeline takes a handful at most.
  VkDescriptorSetLayout layouts[8]{};
  ENGINE_VERIFY(set_layouts.size() <= 8, "create_compute_pipeline: at most 8 set layouts");
  for (usize i = 0; i < set_layouts.size(); ++i)
    layouts[i] = vk::native(set_layouts[i]);
  VkPushConstantRange range{};
  range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  range.offset = 0;
  range.size = push_constant_bytes;
  VkPipelineLayoutCreateInfo layout_info{};
  layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layout_info.setLayoutCount = static_cast<u32>(set_layouts.size());
  layout_info.pSetLayouts = set_layouts.empty() ? nullptr : layouts;
  layout_info.pushConstantRangeCount = push_constant_bytes > 0 ? 1 : 0;
  layout_info.pPushConstantRanges = push_constant_bytes > 0 ? &range : nullptr;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  if (const VkResult r = vkCreatePipelineLayout(h.device, &layout_info, nullptr, &layout);
      r != VK_SUCCESS) {
    set_error(error, "vkCreatePipelineLayout", r);
    return false;
  }
  out.layout = vk::wrap(layout);
  detail::PipelineRequest request;
  request.kind = PipelineKind::Compute;
  request.module = module;
  request.layout = out.layout;
  request.entries[0] = entry;
  request.specialization = specialization;
  if (h.pipelines != nullptr) {
    request.layout_hash =
        detail::set_layouts_hash(*h.pipelines, set_layouts, &request.layout_facts);
  }
  request.push_constant_bytes = push_constant_bytes;
  request.compute_out = &out;
  return create_or_record(device, request, error);
}

void destroy_compute_pipeline(const Device& device, ComputePipeline& pipeline) noexcept {
  const Handles& h = device.handles();
  if (pipeline.pipeline) vkDestroyPipeline(h.device, vk::native(pipeline.pipeline), nullptr);
  if (pipeline.layout) vkDestroyPipelineLayout(h.device, vk::native(pipeline.layout), nullptr);
  pipeline = ComputePipeline{};
}

}  // namespace engine::gfx

// ---- graphics pipelines ----------------------------------------------------------------------

namespace engine::gfx {

bool create_graphics_pipeline(const Device& device, const GraphicsPipelineDesc& desc,
                              PipelineHandle& out, std::string* error) {
  detail::PipelineRequest request;
  request.kind = PipelineKind::Graphics;
  request.graphics = desc;
  if (desc.vertex_entry != nullptr) request.entries[0] = desc.vertex_entry;
  if (desc.fragment_entry != nullptr) request.entries[1] = desc.fragment_entry;
  request.out = &out;
  return create_or_record(device, request, error);
}

namespace {

// The capture flag every pipeline is made with under ENGINE_PIPELINE_STATISTICS=1 (Handles::
// pipeline_statistics), none otherwise.
VkPipelineCreateFlags statistics_flags(const Device& device) noexcept {
#if defined(VK_KHR_pipeline_executable_properties)
  if (device.handles().pipeline_statistics) return VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
#endif
  (void)device;
  return 0;
}

// **The driver's creation feedback** (T239; gfx.md, "The pipeline cache"), chained into every
// create info: the pipeline's own flags come back in `pipeline`, and whether the driver found it in
// the device's pipeline cache is a bit of them, which is how a test holds a warm cache by a count.
// Core in Vulkan 1.3, which the device asks for; a stage's entry for each stage, since a compute
// pipeline must give its one.
struct CreationFeedback {
  VkPipelineCreationFeedback pipeline{};
  VkPipelineCreationFeedback stages[3]{};
  VkPipelineCreationFeedbackCreateInfo info{};
  CreationFeedback(const void* next, u32 stage_count) noexcept {
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO;
    info.pNext = next;
    info.pPipelineCreationFeedback = &pipeline;
    info.pipelineStageCreationFeedbackCount = stage_count;
    info.pPipelineStageCreationFeedbacks = stages;
  }
  ENGINE_NON_COPYABLE(CreationFeedback);
};

VkResult make_graphics_pipeline(const Device& device, const GraphicsPipelineDesc& desc,
                                VkPipeline& pipeline, u32& feedback_flags,
                                VkPipelineCreateFlags extra_flags) {
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vk::native(desc.vertex);
  stages[0].pName = desc.vertex_entry;
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = vk::native(desc.fragment);
  stages[1].pName = desc.fragment_entry;
  SpecializationStorage specialization;
  stages[0].pSpecializationInfo = specialization_info(device, desc.specialization, specialization);
  stages[1].pSpecializationInfo = stages[0].pSpecializationInfo;
  // No fragment module is a depth-only pipeline: rasterization writes depth, nothing is shaded.
  const u32 stage_count = desc.fragment ? 2u : 1u;
  const VkFormat color_format = vk::native(desc.color_format);

  VkPipelineVertexInputStateCreateInfo vertex_input{};
  vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  VkPipelineInputAssemblyStateCreateInfo assembly{};
  assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo viewport{};
  viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{};
  raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = vk::native(desc.cull);
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample{};
  multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo depth{};
  depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depth.depthTestEnable = desc.depth_test ? VK_TRUE : VK_FALSE;
  depth.depthWriteEnable = desc.depth_write ? VK_TRUE : VK_FALSE;
  depth.depthCompareOp = vk::native(desc.depth_compare);
  VkPipelineColorBlendAttachmentState blend_attachment{};
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{};
  blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  blend.attachmentCount = desc.color_format != Format::Undefined ? 1 : 0;
  blend.pAttachments = &blend_attachment;
  const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{};
  dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkPipelineRenderingCreateInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  rendering.colorAttachmentCount = blend.attachmentCount;
  rendering.pColorAttachmentFormats = &color_format;
  rendering.depthAttachmentFormat = vk::native(desc.depth_format);
  // Straight-alpha "over" (pipeline.h, `BlendMode`): the overlay's, and nothing else's.
  if (desc.blend == BlendMode::Alpha) {
    blend_attachment.blendEnable = VK_TRUE;
    blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
    blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
  }

  VkGraphicsPipelineCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  info.pNext = &rendering;
  info.stageCount = stage_count;
  info.pStages = stages;
  info.pVertexInputState = &vertex_input;
  info.pInputAssemblyState = &assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth;
  info.pColorBlendState = &blend;
  info.pDynamicState = &dynamic;
  info.layout = vk::native(desc.layout);
  info.flags = statistics_flags(device) | extra_flags;
  CreationFeedback feedback(rendering.pNext, stage_count);
  rendering.pNext = &feedback.info;
  const VkResult result = vkCreateGraphicsPipelines(
      device.handles().device, device.handles().pipeline_cache, 1, &info, nullptr, &pipeline);
  feedback_flags = feedback.pipeline.flags;
  return result;
}

}  // namespace

void destroy_pipeline(const Device& device, PipelineHandle pipeline) noexcept {
  if (pipeline) vkDestroyPipeline(device.handles().device, vk::native(pipeline), nullptr);
}

}  // namespace engine::gfx

// ---- mesh pipelines --------------------------------------------------------------------------

namespace engine::gfx {

bool create_mesh_pipeline(const Device& device, const MeshPipelineDesc& desc, PipelineHandle& out,
                          std::string* error) {
  if (!device.features().mesh_shader) {
    if (error != nullptr) *error = "create_mesh_pipeline: the device has no mesh shader support";
    out = {};
    return false;
  }
  detail::PipelineRequest request;
  request.kind = PipelineKind::Mesh;
  request.mesh = desc;
  if (desc.task_entry != nullptr) request.entries[0] = desc.task_entry;
  if (desc.mesh_entry != nullptr) request.entries[1] = desc.mesh_entry;
  if (desc.fragment_entry != nullptr) request.entries[2] = desc.fragment_entry;
  request.out = &out;
  return create_or_record(device, request, error);
}

namespace {

VkResult make_mesh_pipeline(const Device& device, const MeshPipelineDesc& desc,
                            VkPipeline& pipeline, u32& feedback_flags,
                            VkPipelineCreateFlags extra_flags) {
  VkPipelineShaderStageCreateInfo stages[3]{};
  u32 stage_count = 0;
  if (desc.task) {
    stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stage_count].stage = VK_SHADER_STAGE_TASK_BIT_EXT;
    stages[stage_count].module = vk::native(desc.task);
    stages[stage_count].pName = desc.task_entry;
    ++stage_count;
  }
  stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[stage_count].stage = VK_SHADER_STAGE_MESH_BIT_EXT;
  stages[stage_count].module = vk::native(desc.mesh);
  stages[stage_count].pName = desc.mesh_entry;
  ++stage_count;
  if (desc.fragment) {  // none: depth only
    stages[stage_count].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[stage_count].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[stage_count].module = vk::native(desc.fragment);
    stages[stage_count].pName = desc.fragment_entry;
    ++stage_count;
  }
  for (u32 s = 0; s < stage_count; ++s)
    stages[s].pSpecializationInfo = micromap_key(device);
  const VkFormat color_format = vk::native(desc.color_format);

  VkPipelineViewportStateCreateInfo viewport{};
  viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewport.viewportCount = 1;
  viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{};
  raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  raster.polygonMode = VK_POLYGON_MODE_FILL;
  raster.cullMode = vk::native(desc.cull);
  raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample{};
  multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo depth{};
  depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  depth.depthTestEnable = desc.depth_test ? VK_TRUE : VK_FALSE;
  depth.depthWriteEnable = desc.depth_write ? VK_TRUE : VK_FALSE;
  depth.depthCompareOp = vk::native(desc.depth_compare);
  VkPipelineColorBlendAttachmentState blend_attachment{};
  blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                    VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo blend{};
  blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  blend.attachmentCount = desc.color_format != Format::Undefined ? 1 : 0;
  blend.pAttachments = &blend_attachment;
  const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic{};
  dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamic.dynamicStateCount = 2;
  dynamic.pDynamicStates = dynamic_states;
  VkPipelineRenderingCreateInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  rendering.colorAttachmentCount = blend.attachmentCount;
  rendering.pColorAttachmentFormats = &color_format;
  rendering.depthAttachmentFormat = vk::native(desc.depth_format);

  VkGraphicsPipelineCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  info.pNext = &rendering;
  info.stageCount = stage_count;
  info.pStages = stages;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth;
  info.pColorBlendState = &blend;
  info.pDynamicState = &dynamic;
  info.layout = vk::native(desc.layout);
  info.flags = statistics_flags(device) | extra_flags;
  CreationFeedback feedback(rendering.pNext, stage_count);
  rendering.pNext = &feedback.info;
  const VkResult result = vkCreateGraphicsPipelines(
      device.handles().device, device.handles().pipeline_cache, 1, &info, nullptr, &pipeline);
  feedback_flags = feedback.pipeline.flags;
  return result;
}

VkResult make_compute_pipeline(const Device& device, ShaderModuleHandle module, const char* entry,
                               PipelineLayoutHandle layout, const Specialization& spec,
                               VkPipeline& pipeline, u32& feedback_flags,
                               VkPipelineCreateFlags extra_flags) {
  VkComputePipelineCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  info.stage.module = vk::native(module);
  info.stage.pName = entry;
  SpecializationStorage specialization;
  info.stage.pSpecializationInfo = specialization_info(device, spec, specialization);
  info.layout = vk::native(layout);
  info.flags = statistics_flags(device) | extra_flags;
  CreationFeedback feedback(info.pNext, 1);
  info.pNext = &feedback.info;
  const VkResult result = vkCreateComputePipelines(
      device.handles().device, device.handles().pipeline_cache, 1, &info, nullptr, &pipeline);
  feedback_flags = feedback.pipeline.flags;
  return result;
}

bool create_or_record(const Device& device, detail::PipelineRequest& request, std::string* error) {
  detail::PipelineRecorder* recorder = device.handles().pipelines;
  if (recorder != nullptr) {
    detail::describe_request(*recorder, request);
    // R402: a job's creation is made at once, never at the end of a batch its maker opened, so
    // its scope tallies it and a cache-only ask stays one.
    if (!request.queued && detail::record_if_batched(*recorder, request)) return true;
  }
  if (request.cache_only && !device.features().pipeline_cache_control) {
    // R402: a device without the flag cannot be asked. The ask is refused here, unmade, so the
    // queue takes the entry through the cold path, inside its memory allowance, and counts it
    // compiled cold; an ask let through would compile unbounded and count as from the cache.
    request.result = VK_PIPELINE_COMPILE_REQUIRED;
  } else {
    request.begin_ns = time::monotonic_ns();
    request.result = detail::make_pipeline(device, request);  // sets `end_ns`
  }
  // A cache-only ask the driver refused made nothing: it is the job's tally, not a creation.
  const bool refused = request.cache_only && request.result == VK_PIPELINE_COMPILE_REQUIRED;
  if (recorder != nullptr && !refused) detail::record_creation(*recorder, request, false);
  detail::tally_job_creation(request);
  return detail::finish_request(device, request, error);
}

}  // namespace

namespace {

VkResult make_request(const Device& device, detail::PipelineRequest& request) {
  // R402 (`PipelineJobScope`): a cache-only ask fails rather than compile.
  // (An assignment, as `statistics_flags` returns its bit: no conditional mixing an enumerator
  // with a plain 0, which GCC's -Wextra refuses.)
  VkPipelineCreateFlags extra = 0;
  if (request.cache_only) extra = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
  switch (request.kind) {
    case PipelineKind::Compute:
      return make_compute_pipeline(device, request.module, request.entries[0].c_str(),
                                   request.layout, request.specialization, request.pipeline,
                                   request.feedback_flags, extra);
    case PipelineKind::Graphics: {
      GraphicsPipelineDesc desc = request.graphics;
      desc.vertex_entry = request.entries[0].c_str();
      desc.fragment_entry = request.entries[1].c_str();
      return make_graphics_pipeline(device, desc, request.pipeline, request.feedback_flags, extra);
    }
    case PipelineKind::Mesh: {
      MeshPipelineDesc desc = request.mesh;
      desc.task_entry = request.entries[0].c_str();
      desc.mesh_entry = request.entries[1].c_str();
      desc.fragment_entry = request.entries[2].c_str();
      return make_mesh_pipeline(device, desc, request.pipeline, request.feedback_flags, extra);
    }
  }
  return VK_ERROR_UNKNOWN;
}

// What the driver reports for each executable of a pipeline made with the capture flag (R205;
// gfx.md, "What the driver says a pipeline costs"): every statistic, by its own name, as a number.
void read_statistics(const Device& device, detail::PipelineRequest& request) {
  request.statistics.clear();
#if defined(VK_KHR_pipeline_executable_properties)
  const VkDevice vk_device = device.handles().device;
  VkPipelineInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR;
  info.pipeline = request.pipeline;
  u32 count = 0;
  if (vkGetPipelineExecutablePropertiesKHR(vk_device, &info, &count, nullptr) != VK_SUCCESS) return;
  Vector<VkPipelineExecutablePropertiesKHR> executables(count);
  for (VkPipelineExecutablePropertiesKHR& e : executables)
    e.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR;
  if (vkGetPipelineExecutablePropertiesKHR(vk_device, &info, &count, executables.data()) !=
      VK_SUCCESS)
    return;
  for (u32 i = 0; i < count; ++i) {
    VkPipelineExecutableInfoKHR which{};
    which.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR;
    which.pipeline = request.pipeline;
    which.executableIndex = i;
    u32 n = 0;
    if (vkGetPipelineExecutableStatisticsKHR(vk_device, &which, &n, nullptr) != VK_SUCCESS)
      continue;
    Vector<VkPipelineExecutableStatisticKHR> stats(n);
    for (VkPipelineExecutableStatisticKHR& s : stats)
      s.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
    if (vkGetPipelineExecutableStatisticsKHR(vk_device, &which, &n, stats.data()) != VK_SUCCESS)
      continue;
    for (u32 k = 0; k < n; ++k) {
      PipelineStatistic out;
      out.executable = executables[i].name;
      out.name = stats[k].name;
      switch (stats[k].format) {
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
          out.value = stats[k].value.b32 ? 1.0 : 0.0;
          break;
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
          out.value = static_cast<f64>(stats[k].value.i64);
          break;
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
          out.value = static_cast<f64>(stats[k].value.u64);
          break;
        case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
          out.value = stats[k].value.f64;
          break;
        default: break;
      }
      request.statistics.push_back(std::move(out));
    }
  }
#else
  (void)device;
#endif
}

}  // namespace

// The entry points are the request's own copies, so a batch's descriptions outlive their callers'.
VkResult detail::make_pipeline(const Device& device, PipelineRequest& request) {
  request.pipeline = VK_NULL_HANDLE;
  const VkResult result = make_request(device, request);
  // The creation's end, before the statistics' readout: a creation's `ms` is the driver's compile
  // whether or not the switch is on (gfx.md, "What the driver says a pipeline costs").
  request.end_ns = time::monotonic_ns();
  if (result == VK_SUCCESS && device.handles().pipeline_statistics)
    read_statistics(device, request);
  return result;
}

bool detail::finish_request(const Device& device, PipelineRequest& request, std::string* error) {
  if (request.result == VK_SUCCESS) {
    if (request.compute_out != nullptr) request.compute_out->pipeline = vk::wrap(request.pipeline);
    if (request.out != nullptr) *request.out = vk::wrap(request.pipeline);
    return true;
  }
  switch (request.kind) {
    case PipelineKind::Compute: set_error(error, "vkCreateComputePipelines", request.result); break;
    case PipelineKind::Graphics:
      set_error(error, "vkCreateGraphicsPipelines", request.result);
      break;
    case PipelineKind::Mesh:
      set_error(error, "vkCreateGraphicsPipelines(mesh)", request.result);
      break;
  }
  if (request.compute_out != nullptr) {
    vkDestroyPipelineLayout(device.handles().device, vk::native(request.layout), nullptr);
    request.compute_out->layout = {};
    request.compute_out->pipeline = {};
  }
  if (request.out != nullptr) *request.out = {};
  return false;
}

}  // namespace engine::gfx

// ---- uploads ---------------------------------------------------------------------------------

namespace engine::gfx {

bool upload_buffer(const Device& device, const void* data, u64 bytes, BufferUsage usage,
                   BufferResource& out, std::string* error) {
  out = BufferResource{};
  if (data == nullptr || bytes == 0) {
    if (error != nullptr) *error = "upload_buffer: nothing to upload";
    return false;
  }
  if (!create_buffer(device, bytes,
                     usage | BufferUsage::TransferDst | BufferUsage::ShaderDeviceAddress, false,
                     out, error)) {
    return false;
  }
  BufferResource staging;
  if (!create_buffer(device, bytes, BufferUsage::TransferSrc, true, staging, error)) {
    destroy_buffer(device, out);
    return false;
  }
  std::memcpy(staging.mapped, data, static_cast<usize>(bytes));
  const bool ok = submit_immediate(
      device,
      [&](CommandList commands) {
        commands.copy_buffer(staging.buffer, out.buffer, BufferCopy{0, 0, bytes});
      },
      error);
  destroy_buffer(device, staging);
  if (!ok) destroy_buffer(device, out);
  return ok;
}

}  // namespace engine::gfx

namespace engine::gfx {

bool upload_image_2d(const Device& device, u32 width, u32 height, Format format, const void* pixels,
                     u64 bytes, ImageResource& out, std::string* error) {
  out = ImageResource{};
  if (pixels == nullptr || bytes == 0 || width == 0 || height == 0) {
    if (error != nullptr) *error = "upload_image_2d: nothing to upload";
    return false;
  }
  if (!create_image_2d(device, width, height, format, ImageUsage::Sampled | ImageUsage::TransferDst,
                       out, error)) {
    return false;
  }
  BufferResource staging;
  if (!create_buffer(device, bytes, BufferUsage::TransferSrc, true, staging, error)) {
    destroy_image(device, out);
    return false;
  }
  std::memcpy(staging.mapped, pixels, static_cast<usize>(bytes));
  const bool ok = submit_immediate(
      device,
      [&](CommandList list) {
        const VkCommandBuffer commands = vk::native(list);
        const VkImage image = vk::native(out.image);
        image_barrier(commands, image, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE,
                      VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width, height, 1};
        vkCmdCopyBufferToImage(commands, vk::native(staging.buffer), image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        image_barrier(commands, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                      VK_ACCESS_2_SHADER_READ_BIT);
      },
      error);
  destroy_buffer(device, staging);
  if (!ok) destroy_image(device, out);
  return ok;
}

bool create_sampled_image_levels(const Device& device, u32 width, u32 height, Format format,
                                 u32 levels, ImageResource& out, std::string* error) {
  out = ImageResource{};
  if (levels == 0 || levels > k_max_image_levels || width == 0 || height == 0) {
    if (error != nullptr) *error = "create_sampled_image_levels: no extent, or a chain past 16";
    return false;
  }
  if (!image_extent_fits(width, height, device.caps().max_image_dimension_2d, error)) return false;
  const Handles& h = device.handles();
  VkImageCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = vk::native(format);
  info.extent = {width, height, 1};
  info.mipLevels = levels;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo alloc{};
  alloc.usage = VMA_MEMORY_USAGE_AUTO;
  VmaAllocationInfo allocation_info{};
  VkImage image = VK_NULL_HANDLE;
  VmaAllocation allocation = nullptr;
  const VkResult r =
      vmaCreateImage(h.allocator, &info, &alloc, &image, &allocation, &allocation_info);
  if (r != VK_SUCCESS) {
    set_error(error, "vmaCreateImage", r);
    return false;
  }
  out.image = vk::wrap(image);
  out.allocation = vk::wrap(allocation);
  out.format = format;
  out.width = width;
  out.height = height;
  out.levels = levels;
  out.bytes = allocation_info.size;
  return true;
}

void record_image_levels_upload(CommandList list, const ImageResource& image, BufferHandle staging,
                                std::span<const u64> level_offsets) noexcept {
  const VkCommandBuffer commands = vk::native(list);
  const VkImage target = vk::native(image.image);
  const u32 level_count = image.levels < k_max_image_levels ? image.levels : k_max_image_levels;
  VkBufferImageCopy regions[k_max_image_levels];
  u32 count = 0;
  for (; count < level_count && count < level_offsets.size(); ++count) {
    const u32 w = (image.width >> count) == 0 ? 1u : (image.width >> count);
    const u32 hgt = (image.height >> count) == 0 ? 1u : (image.height >> count);
    VkBufferImageCopy region{};
    region.bufferOffset = level_offsets[count];
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, count, 0, 1};
    region.imageExtent = {w, hgt, 1};
    regions[count] = region;
  }
  // One barrier over every level each way: the whole chain goes from nothing to a copy target,
  // and then to what the shaders read.
  const auto transition = [&](VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage,
                              VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
                              VkAccessFlags2 dst_access) {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask = src_stage;
    barrier.srcAccessMask = src_access;
    barrier.dstStageMask = dst_stage;
    barrier.dstAccessMask = dst_access;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = target;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, image.levels, 0, 1};
    VkDependencyInfo dependency{};
    dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands, &dependency);
  };
  transition(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
             VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, VK_PIPELINE_STAGE_2_COPY_BIT,
             VK_ACCESS_2_TRANSFER_WRITE_BIT);
  vkCmdCopyBufferToImage(commands, vk::native(staging), target,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, count, regions);
  transition(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
             VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT);
}

bool upload_image_2d_levels(const Device& device, u32 width, u32 height, Format format,
                            std::span<const ImageLevelData> levels, ImageResource& out,
                            std::string* error, ImageChunks* chunks) {
  out = ImageResource{};
  if (levels.empty() || width == 0 || height == 0) {
    if (error != nullptr) *error = "upload_image_2d_levels: nothing to upload";
    return false;
  }
  if (levels.size() > k_max_image_levels) {
    if (error != nullptr) *error = "upload_image_2d_levels: a chain past 16 levels";
    return false;
  }
  // Each level's copy source is aligned to 16 bytes, which covers every block size (8 or 16)
  // and the 4-byte texel of an uncompressed format — vkCmdCopyBufferToImage requires the offset
  // to be a multiple of the texel block size.
  u64 offsets[k_max_image_levels];
  u64 total = 0;
  for (u32 i = 0; i < levels.size(); ++i) {
    if (levels[i].data == nullptr || levels[i].bytes == 0) {
      if (error != nullptr) *error = "upload_image_2d_levels: a level has no bytes";
      return false;
    }
    total = (total + 15) / 16 * 16;
    offsets[i] = total;
    total += levels[i].bytes;
  }
  // W167: in a chunk of the caller's pool when it names one (image_chunks.h).
  const auto unmake = [&] {
    if (chunks != nullptr) {
      chunks->destroy_image(out);
    } else {
      destroy_image(device, out);
    }
  };
  if (!(chunks != nullptr
            ? chunks->create_sampled_image_levels(width, height, format,
                                                  static_cast<u32>(levels.size()), out, error)
            : create_sampled_image_levels(device, width, height, format,
                                          static_cast<u32>(levels.size()), out, error)))
    return false;
  BufferResource staging;
  if (!create_buffer(device, total, BufferUsage::TransferSrc, true, staging, error)) {
    unmake();
    return false;
  }
  for (u32 i = 0; i < levels.size(); ++i) {
    std::memcpy(static_cast<u8*>(staging.mapped) + offsets[i], levels[i].data,
                static_cast<usize>(levels[i].bytes));
  }
  const ImageResource image = out;
  const bool ok = submit_immediate(
      device,
      [&](CommandList list) {
        record_image_levels_upload(list, image, staging.buffer,
                                   std::span<const u64>(offsets, levels.size()));
      },
      error);
  destroy_buffer(device, staging);
  if (!ok) unmake();
  return ok;
}
}  // namespace engine::gfx
