#pragma once

// The device's pipeline cache on disk (docs/subsystems/gfx.md, "The pipeline cache"; roadmap
// W75). Every pipeline the device makes goes through one `VkPipelineCache` the device owns, filled
// at creation from `<dir>/<vendor>-<device>-<driver>.bin` and written back when the device is
// destroyed if it grew, so the second launch of a build finds the driver's compiled pipelines
// where the first left them — 9.1 s of the forest's renderer stage on the first launch after a
// rebuild, 0.2 s after (docs/experiments/startup-trace-forest-2026-10-24.md).
//
// A file is used only when its header is this device's: `VkPipelineCacheHeaderVersionOne`'s
// header size, version, vendor, device and `pipelineCacheUUID`, checked here before the driver is
// shown a byte of it. A file that is someone else's (another driver, another card) or is not a
// cache at all is ignored with a log line and the device starts empty; the driver checks again
// and may still refuse, which is the same. **Nothing decides from a timestamp**: the UUID is the
// driver's statement of what it can read.
//
// API-neutral: the header's fields are plain integers here so a test can make and break one
// without a device.

#include <core/base/types.h>
#include <core/containers/vector.h>

#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace engine::gfx {

// What a cache file must say to be read: the physical device's identity as the driver reports it.
struct PipelineCacheIdentity {
  u32 vendor_id = 0;
  u32 device_id = 0;
  u32 driver_version = 0;
  u8 uuid[16] = {};
};

// The 32-byte `VkPipelineCacheHeaderVersionOne` every cache begins with.
inline constexpr u32 k_pipeline_cache_header_bytes = 32;

// Whether `bytes` begins with a version-one header naming this device: false for anything shorter
// than the header, a header size other than 32, another version, vendor, device or UUID.
bool pipeline_cache_header_matches(std::span<const u8> bytes,
                                   const PipelineCacheIdentity& identity) noexcept;

// The file a device with `identity` reads and writes in `dir`: `<vendor>-<device>-<driver>.bin`,
// each in lower-case hexadecimal, so two drivers on one machine keep two files.
std::string pipeline_cache_file(std::string_view dir, const PipelineCacheIdentity& identity);

// **A cache a pipeline list** (roadmap R381; gfx.md, "A file a list"): where a device made with
// `DeviceOptions::pipeline_cache_by_list` keeps the cache of the list named `list` (a hash its
// owner makes; `renderer::scene_pipeline_list_key`), which it reads when that list is opened
// (`Device::open_pipeline_list`) and nothing else of the folder:
//   <dir>/lists/<vendor>-<device>-<driver>/<list, sixteen hexadecimal digits>.bin
// A folder a device and driver, so a driver's files leave together, and beside the one file above,
// which such a device neither reads, writes nor removes.
std::string pipeline_list_cache_file(std::string_view dir, const PipelineCacheIdentity& identity,
                                     u64 list);

// The directory every host gives `DeviceOptions::pipeline_cache_dir`: `<ddc>/pipeline-cache`
// beside the derived data the load reads, so engine-view, engine-host and engine-editor on one
// root share one file (gfx.md, "The pipeline cache"; T239), unless a host's device keeps a cache a
// list, whose files are beside it. Empty for an empty root: no cache.
std::string pipeline_cache_dir(std::string_view ddc_root);

// **The switch and a run's directory** (gfx.md, "The pipeline cache"; T269): the directory a device
// keeps its cache in, from the one its options name and `ENGINE_PIPELINE_CACHE`'s value. `0` is
// none (the cache off for the process); **an absolute path is that directory, in place of the
// options' and also where they name none** — how a test run that names one directory for every
// suite it starts shares one compile of a heavy pipeline between them, since the test main sets it
// for every test process and every process a test starts (tests/support/test_environment.h,
// `pipeline_cache_switch`); anything else, unset included, is the options' directory.
inline constexpr const char* k_pipeline_cache_env = "ENGINE_PIPELINE_CACHE";
std::string effective_pipeline_cache_dir(std::string_view options_dir,
                                         std::string_view switch_value);

// Writes a cache's bytes to `path`, its directory made first, atomically through `io::publish_file`
// (F53): a second process reading the file meanwhile sees the old file or the new one. Over a file
// held open without its deletion shared (Windows), the same bytes there are a success and other
// bytes are tried `io::k_publish_tries` renames in all and then false, the file left as it was —
// which a device's end answers with a part file beside it (T292).
bool write_pipeline_cache_file(std::string_view path, std::string_view bytes) noexcept;

// **A write a crash left behind** (T239): `io::publish_file` writes `<file>.<pid>.<n>.tmp`
// beside the file and renames it, so a process that ended between the two leaves the temporary
// file. Removes every `*.bin.<digits>.<digits>.tmp` in `dir`, and every part file's copy
// (`*.bin.part-<27 hex>.<digits>.<digits>.tmp`, T292), last written more than
// `k_pipeline_cache_temp_age_ms` before `now_unix_ms` — by age rather than by its pid, since a pid
// is reused and a write in flight lasts well under a second — and returns how many it removed.
// The device calls it when it opens its cache; nothing else in `dir` is touched.
inline constexpr i64 k_pipeline_cache_temp_age_ms = 10 * 60 * 1000;
u32 sweep_pipeline_cache_temps(std::string_view dir, i64 now_unix_ms) noexcept;

// **A part file** (T272, T292; pipeline_keep.h): `<file name>.part-` and then exactly the 27
// lower-case hexadecimal digits a part's name is given, and nothing after them. A name that only
// begins so is not a part: `<part>.<pid>.<n>.tmp` is a part's own temporary copy, another process's
// write in flight or a killed one's remains, and a part listed with it would be merged half-written
// past a header check and removed under its writer before the rename. `name` is a bare file name.
inline constexpr std::string_view k_pipeline_cache_part_infix = ".part-";
inline constexpr usize k_pipeline_cache_part_digits = 27;
bool is_pipeline_cache_part(std::string_view file_name, std::string_view name) noexcept;
// The part files of the cache file `path` in its directory, sorted; empty when there are none or
// the directory cannot be listed.
Vector<std::string> pipeline_cache_parts(std::string_view path);

// **The cache written off a call's path** (T239; gfx.md, "The pipeline cache"). A host whose
// calls make pipelines takes the driver's bytes on its own thread (`Device::pipeline_cache_data`),
// hands them here and replies; one thread of the writer's own writes the file. At most one write
// is in flight: `start` refuses a second while the first runs, and the caller tries again on a
// later call or leaves the rest to the device's end. The caller records a write that landed
// (`take_finished`, then `Device::pipeline_cache_saved`) on its own thread, so the device's report
// is only ever written there. The destructor waits for the write in flight.
class PipelineCacheWriter {
 public:
  using WriteFn = bool (*)(void* context, std::string_view path, std::string_view bytes) noexcept;
  PipelineCacheWriter() noexcept;  // writes with `write_pipeline_cache_file`
  PipelineCacheWriter(WriteFn write, void* context) noexcept;
  ~PipelineCacheWriter();
  PipelineCacheWriter(const PipelineCacheWriter&) = delete;
  PipelineCacheWriter& operator=(const PipelineCacheWriter&) = delete;

  // Starts writing `bytes` to `path` and returns at once; false, and nothing started, while the
  // last write is still in flight.
  bool start(std::string path, std::string bytes) noexcept;
  bool busy() const noexcept;
  // Waits for the write in flight, if there is one.
  void finish() noexcept;
  // The last write that ended, once: its size and whether it landed. False when none has ended
  // since the last take (or one is still in flight).
  struct Finished {
    u64 bytes = 0;
    bool ok = false;
  };
  bool take_finished(Finished& out) noexcept;
  // Counts: writes started, landed and failed, for a case and the log.
  u64 started() const noexcept;
  u64 written() const noexcept;
  u64 failed() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

// What the device did with its cache, for the log and a summary.
struct PipelineCacheReport {
  bool enabled = false;  // a directory was given (or the switch named one) and it is not 0
  std::string path;      // the file, when enabled
  bool loaded = false;   // the file was there, matched and was handed to the driver
  u64 loaded_bytes = 0;  // its size
  std::string ignored;   // why a file that was there was not used; empty otherwise
  u64 saved_bytes = 0;   // what the last save wrote; 0 when it wrote nothing
};

}  // namespace engine::gfx
