#pragma once

// The graphics device (docs/plan/04-renderer.md §4.2, ADR-0006): one Vulkan instance, one
// physical device chosen from enumerate_adapters(), one logical device with the feature chain
// the renderer relies on, its queues, and a memory allocator. This header is API-neutral:
// nothing above the RHI sees a Vulkan handle. gfx internals, the RHI's own tests and a module
// that presents reach the handles through the backend set, domain/gfx/backend/vulkan/vulkan.h
// (docs/subsystems/gfx.md, "The RHI surface and the backend surface").
//
// What creation requires, and what it merely enables, is **one table** in
// domain/gfx/requirements.h: API version, core features, extensions, and the limits the renderer
// depends on, each with the reason it is there. `create()` walks that table and refuses a device
// whose Required rows fail, naming them; `enumerate_adapters()` walks the same table and puts
// the result in `AdapterInfo::requirements` and `AdapterInfo::verdict`, so a report from a
// machine nobody here owns says exactly what creation would have said. Optional rows are enabled
// when the device offers them and reported in `DeviceFeatures` so systems choose a path once
// rather than probing.

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/adapter.h>
#include <domain/gfx/device_lost.h>
#include <domain/gfx/pipeline_cache.h>
#include <domain/gfx/requirements.h>

#include <span>
#include <string>

namespace engine::gfx {

struct DeviceOptions {
  // Index into the sorted enumerate_adapters() list.
  u32 adapter_index = 0;
  // VK_LAYER_KHRONOS_validation when it is installed (Vulkan SDK); ignored otherwise with a
  // warning in the log.
  bool validation = false;
  // Route validation and driver messages through the log when VK_EXT_debug_utils exists.
  bool debug_messenger = true;
  // Ask the validation layer for its synchronization checks as well (roadmap R536; gfx.md, "The
  // validation layer's checks and its count"): a missing or too narrow barrier between two uses of
  // a buffer or an image is a message then, and is none under `validation` alone. Without effect
  // unless `validation` is on; ignored with a warning in the log where the layer is not installed
  // or does not offer them. `DeviceFeatures::synchronization_validation` says whether they are on.
  // For tests: the layer follows every access, so nothing is measured under it.
  bool synchronization_validation = false;
  // Instance extensions a window system needs for its surface
  // (window::vulkan::instance_extensions(), foundation/window/backend/vulkan/surface.h); creation
  // fails when one is missing.
  const char* const* instance_extensions = nullptr;
  u32 instance_extension_count = 0;
  // Report this device as a weaker one (domain/gfx/requirements.h). The overridden caps are what
  // the requirements are checked against, what the bindless set is clamped to, *and* what the
  // enabled feature chain is built from — so a profile that removes mesh shaders creates a
  // device that really has none. This is how a machine with an RTX 5090 in it exercises the
  // refusal a 2014 Kepler laptop would get and the clamping a Surface Pro would get; nothing in
  // the engine sets it.
  DeviceOverrides overrides;
  // Where the pipeline cache lives (pipeline_cache.h): a directory, `<ddc>/pipeline-cache` for the
  // hosts, whose `<vendor>-<device>-<driver>.bin` is read at creation and written back at
  // `destroy` when the driver's cache grew. Empty, or ENGINE_PIPELINE_CACHE=0 in the environment,
  // makes every pipeline without one, as before; an absolute path there is used in place of this
  // (a test run's one directory, `effective_pipeline_cache_dir`). Never a reason for creation to
  // fail.
  std::string pipeline_cache_dir;
  // **A cache a pipeline list** (roadmap R381; gfx.md, "A file a list"): the device keeps one cache
  // and one file in `pipeline_cache_dir` for each list its owner names with
  // `Device::open_pipeline_list`, in place of the one file above, which it then neither reads nor
  // writes. Off is the one file. Without effect with no directory, and in a run's directory (an
  // absolute ENGINE_PIPELINE_CACHE), whose one file is written once a process (T272).
  bool pipeline_cache_by_list = false;
};

// What the created device has enabled, beyond the required core features.
struct DeviceFeatures {
  bool mesh_shader = false;
  bool acceleration_structure = false;
  bool ray_tracing_pipeline = false;
  bool ray_query = false;
  bool cluster_acceleration_structure = false;
  // VK_EXT_opacity_micromap (opacity_micromap.h, R120): enabled only beside the cluster extension,
  // whose structures are the only ones the renderer attaches micromaps to.
  bool opacity_micromap = false;
  bool descriptor_buffer = false;
  bool memory_decompression = false;
  bool shader_int64 = false;
  bool buffer_int64_atomics = false;  // 64-bit atomics on storage buffers (visibility buffer)
  bool sampler_anisotropy = false;
  bool texture_compression_bc = false;  // BC1-BC7 formats: the content build's built textures
  bool geometry_shader = false;  // SV_PrimitiveID in a vertex pipeline: the indexed vertex path
  bool full_draw_index_uint32 = false;  // index values past 2^24 - 1: the indexed vertex path
  // `pipelineCreationCacheControl` (Vulkan 1.3): a creation may be asked to fail rather than
  // compile, which the pipeline queue's cache-only ask is (R402; pipeline_batch.h,
  // `PipelineJobScope`).
  bool pipeline_cache_control = false;
  bool presentation = false;  // VK_KHR_swapchain is enabled
  bool validation = false;    // the validation layer is active
  // The instance was created with the layer's synchronization checks on
  // (DeviceOptions::synchronization_validation). False, and no failure, where the layer is not
  // installed or does not offer them: a case that rests on them asks this first.
  bool synchronization_validation = false;
  // VK_EXT_debug_utils is enabled on the instance (DeviceOptions::debug_messenger, where the loader
  // has it): command-buffer labels can be recorded (RenderGraph::set_labels, R219).
  bool debug_labels = false;
  bool memory_budget = false;  // VK_EXT_memory_budget: Device::memory_budget() reports real
                               // numbers rather than heap sizes alone
  // The largest geometry index a cluster acceleration structure may carry
  // (VkPhysicalDeviceClusterAccelerationStructurePropertiesNV::maxClusterGeometryIndex; 16,777,215
  // on the RTX 5090 at driver 610, the record's 24 bits). 0 without cluster acceleration
  // structures, and in a hand-made DeviceFeatures, where it means "not reported" and bounds
  // nothing. It is a feature rather than a `cluster_acceleration.h` property because it is the
  // one cluster limit a *scene* can exceed: the renderer names every cluster by its visible
  // index, whose range is the scene's pairs times its views, and `renderer::resolve_settings`
  // drops what does not fit rather than refusing to start (docs/subsystems/renderer.md, "The
  // ray tracing chain's index space").
  u32 cluster_max_geometry_index = 0;
};

// How much of the device-local memory this process may have, and how much of it it is using
// (VK_EXT_memory_budget). The development machine shares its GPU with other work — a diffusion
// job can hold most of a 32 GB card — and a frame time measured while another process owns the
// memory is a measurement of the contention, not of the renderer. Reported so a summary can say
// so instead of leaving the reader to guess.
//
// `budget_bytes` is what the *Vulkan* driver will let this process allocate given what it knows
// about, so `device_local_bytes - budget_bytes` is the share it believes the rest of the machine
// holds and `used_bytes` is this process's own. Both are estimates, and the first one is a
// **lower bound**: measured on an RTX 5090 with 17.1 GB of the card held by a CUDA workload, the
// Vulkan budget still reported 31,614 of 32,404 MiB free. Trust it when it is large and read
// nvidia-smi's figure — the machine_state block beside this one — for "is somebody else on this
// GPU". See docs/subsystems/gfx.md.
struct MemoryBudget {
  bool valid = false;          // false without VK_EXT_memory_budget: only device_local_bytes
  u64 budget_bytes = 0;        // what this process may use of the device-local heaps
  u64 used_bytes = 0;          // what this process has allocated of them
  u64 device_local_bytes = 0;  // the heaps' own size, known either way
  // **The largest device-local heap alone** (R495), which is where an image the size of the target
  // is made: the sums above also count the small window of the card's memory the CPU can write,
  // which such an image cannot use. Budget and usage are zero without the extension;
  // `heap_free_bytes`, the allocator's own count, is given either way: the bytes of the blocks it
  // holds on that heap that no buffer or image is in, so they are in `heap_used_bytes` and the next
  // thing made may take them.
  u64 heap_budget_bytes = 0;
  u64 heap_used_bytes = 0;
  u64 heap_free_bytes = 0;
  // **The rest** (R550), from the same answer: every heap that is not device-local, which is the
  // system's memory the driver maps for the device. What a full card's driver moves off it would be
  // looked for here. Zero without the extension, and on a device whose every heap is its own.
  u64 host_budget_bytes = 0;
  u64 host_used_bytes = 0;
};

// What the validation layer has said since the device was created or since the last
// `Device::take_validation_messages` (roadmap R536). Every message that reaches the messenger is in
// it, a driver's own among them, but the loader's notes. A layer may stop repeating one message, so
// a count above zero says "something is wrong" and not how many times; zero says "nothing was
// found" only when `counted` is true.
struct ValidationMessages {
  bool counted = false;  // the layer is active and its messages reach the engine
  u64 errors = 0;
  u64 warnings = 0;
};

struct Handles;  // the backend's handles; see domain/gfx/backend/vulkan/vulkan.h

class Device {
 public:
  Device() noexcept = default;
  ~Device();
  ENGINE_NON_COPYABLE(Device);

  // Creates instance, logical device, queues, and allocator. False with `error` when there is
  // no loader, no driver, no suitable adapter, or a Required row of the requirements table
  // fails — in which case `error` names the rows and `verdict()` holds all of them in full,
  // because "a required Vulkan 1.2/1.3 feature is missing" is not an answer anyone can act on.
  // False too when its rows pass and its extensions could not be listed (roadmap T533): `error`
  // names the call and its result, and `verdict()` holds it as the reason. With a row failed too,
  // both name the rows alone, and the list's failure is in the log.
  bool create(const DeviceOptions& options, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return impl_ != nullptr; }

  const AdapterInfo& adapter() const noexcept;
  const DeviceFeatures& features() const noexcept;
  // What the requirements were checked against: the device's own properties, with
  // DeviceOptions::overrides applied. The bindless set clamps itself to these too, so an
  // override reaches every consumer rather than only the report.
  const DeviceCaps& caps() const noexcept;
  // Every row of the table for this device, in table order.
  std::span<const DeviceRequirement> requirements() const noexcept;
  // Tier, what blocks it, what is degraded, and what the bindless set was clamped to.
  const DeviceVerdict& verdict() const noexcept;
  // Family indices; compute and transfer may equal graphics on devices without dedicated
  // queues.
  u32 graphics_family() const noexcept;
  u32 compute_family() const noexcept;
  u32 transfer_family() const noexcept;

  void wait_idle() noexcept;

  // Device-local memory: the heaps' size always, and this process's budget and usage when the
  // device has VK_EXT_memory_budget. False with `out` untouched when there is no device. It is
  // a driver query, not a frame path — sample it around a measurement, not inside one.
  bool memory_budget(MemoryBudget& out) const noexcept;

  // The validation layer's messages, counted by the callback that logs them (`ValidationMessages`).
  // `take_validation_messages` reads and puts the counts back to zero, so a case takes once before
  // the work it judges and once after. Callable from any thread; a message raised by a call is in
  // the count when that call returns. All zeros with no device, and after `destroy`.
  ValidationMessages validation_messages() const noexcept;
  ValidationMessages take_validation_messages() noexcept;

  // What the pipeline cache did (pipeline_cache.h). `save_pipeline_cache` writes it now when it
  // grew since it was loaded or last saved — `destroy` does the same — and is true when there was
  // nothing to write or the write landed.
  const PipelineCacheReport& pipeline_cache() const noexcept;
  bool save_pipeline_cache() noexcept;
  // The same write in two halves, for a host that writes the file off its call's path (T239,
  // `PipelineCacheWriter`): `pipeline_cache_data` gives the driver's bytes when the cache grew
  // past what was loaded or last saved (false, `bytes` empty, otherwise or with no cache), and
  // `pipeline_cache_saved` records a write of that many bytes that landed, so neither the next
  // take nor `destroy` writes the same again. Both on the thread that owns the device.
  bool pipeline_cache_data(std::string& bytes) noexcept;
  void pipeline_cache_saved(u64 bytes) noexcept;
  // **A cache a list** (R381; `DeviceOptions::pipeline_cache_by_list`). Whether this device keeps
  // one, and the opening of the list named `list`: its file (`pipeline_list_cache_file`) is read
  // into a cache of its own, and every pipeline created from then on is made through that cache.
  // The four functions above are the open list's. A list opened before is changed to and not read
  // again; every opened list's cache stays until `destroy`, which writes each that grew. Before the
  // first list is opened the device has no cache. False, and nothing done, when the device does not
  // keep one a list, and when the driver made no cache for it. Called where a load begins, before
  // its first creation, by one thread at a time and never beside the four functions above. Other
  // threads may be creating pipelines meanwhile: one that has read the old cache finishes in it.
  bool pipeline_cache_by_list() const noexcept;
  bool open_pipeline_list(u64 list) noexcept;

  // **A lost device** (device_lost.h, roadmap T212). The host's handler, called once with the
  // loss and the device's fault on the first `VK_ERROR_DEVICE_LOST` gfx meets; it must not return.
  // `report_lost` is gfx's own (the frame context, the swapchain, immediate submissions), public
  // for the backend set and its tests: the first call reads the fault once, logs it and calls the
  // handler, and aborts if the handler returns. With no handler set it returns, and its caller
  // fails as it did before T212 (the frame's wait and submission abort, an immediate submission,
  // an acquire and a present return their error). A call while another thread is in the handler
  // waits for the process to end. `lost` says whether a loss has been reported.
  void set_lost_handler(DeviceLostHandler handler, void* context) noexcept;
  void report_lost(DeviceLostAt at, u64 value, u64 last_submitted, u64 last_completed,
                   bool simulated = false) const noexcept;
  bool lost() const noexcept;

  // The backend's handles, for gfx internals, its tests, and a module that presents; declared
  // here and defined only in the backend set, so nothing else can read them.
  const Handles& handles() const noexcept;

 private:
  struct Impl;
  Impl* impl_ = nullptr;
  // Outside Impl on purpose: a `create()` that refused the device destroys Impl on the way out,
  // and the answer to "why did it refuse" has to outlive that.
  DeviceCaps caps_;
  Vector<DeviceRequirement> requirements_;
  DeviceVerdict verdict_;
};

}  // namespace engine::gfx
