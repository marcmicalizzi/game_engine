// engine-lint: allow-test-device-profile the driver is made up and no device is ever opened
// The physical devices listed again at a device's creation (roadmap T527; docs/subsystems/gfx.md,
// "The chosen adapter is found again on the device's own instance"), with no device: volk's entry
// points are process-wide pointers, so a case puts a made-up driver behind them and has it answer
// each of the four list calls one `Device::create` makes, two for `enumerate_adapters` on an
// instance of its own and two on the device's. The made-up device offers nothing, so a creation
// that found it ends at the requirements table, before the GPU lock and before `vkCreateDevice`.
// The error lines these cases raise go to a ring of their own, which counts them.
//
// The display probe lists the devices on an instance of its own by the same rule, and its cases
// stand here over the same driver, on Windows, the only place it runs. The displays are the
// machine's own, asked of DXGI, and where the list is good the probe makes and destroys its hidden
// window on each; the surface on that window is made up as well.
//
// The other lists the same code asks for (roadmap T529; gfx.md, "Every list of Vulkan's is read by
// one rule") follow, each made to fail at its count and after it. The driver then leaves a count
// and good entries behind, which is the worst a failed call can do: whoever reads them gets a
// layer, an extension or an offer from a list that failed.
//
// A device's own extensions are asked for once by the adapters' report and once by a creation
// (roadmap T533). The report's failure is a blocking reason of the card's verdict, for which the
// made-up device can be made to meet every Required row; the creation's is a refusal.
//
// A list cut short, because it grew between its two calls, is an answer in all of them. The
// adapters' list of devices and a device's own extensions say so in a warning too (roadmap T543).

#include "../src/vulkan_list.h"

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/log/log.h>
#include <domain/gfx/adapter.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display_probe.h>
#include <domain/gfx/requirements.h>

#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#if defined(_WIN32)
// vulkan_win32.h's, which needs windows.h: the made-up surface takes a pointer to it and reads
// nothing through it.
struct VkWin32SurfaceCreateInfoKHR;
#endif

using namespace engine;

namespace {

constexpr u32 k_list_calls = 4;
constexpr char k_device_name[] = "a made-up device";

// Two handles the made-up driver gives out. They are numbers and point at nothing: every entry
// point that takes one is below, and none follows it.
VkPhysicalDevice chosen_device() noexcept {
  return reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x1000});
}
VkPhysicalDevice other_device() noexcept {
  return reinterpret_cast<VkPhysicalDevice>(std::uintptr_t{0x2000});
}
VkInstance made_up_instance() noexcept {
  return reinterpret_cast<VkInstance>(std::uintptr_t{0x3000});
}

// One answer to vkEnumeratePhysicalDevices: what it returns, the count it leaves, and the handles
// it writes, never more than the caller has room for.
struct ListAnswer {
  VkResult result = VK_SUCCESS;
  u32 count = 0;
  VkPhysicalDevice handles[2] = {};
  u32 written = 0;
};

ListAnswer counted(u32 count) {
  ListAnswer answer;
  answer.count = count;
  return answer;
}

ListAnswer failed(VkResult result, u32 count) {
  ListAnswer answer;
  answer.result = result;
  answer.count = count;
  return answer;
}

ListAnswer listed(VkPhysicalDevice device, VkResult result = VK_SUCCESS) {
  ListAnswer answer;
  answer.result = result;
  answer.count = 1;
  answer.handles[0] = device;
  answer.written = 1;
  return answer;
}

// Which of a list's two calls fails.
enum class Fails : u8 { never, at_count, after_count };

// Any other list of the driver's: how it fails, and how often it was called. One that is `cut`
// writes what it has and says that there is more.
struct Listing {
  Fails fails = Fails::never;
  bool cut = false;
  u32 calls = 0;
};

// Answers one of a list's two calls. One that fails writes what it would have written all the same.
template <class T>
VkResult answer_list(Listing& listing, const T* entries, u32 size, u32* count, T* out) {
  ++listing.calls;
  if (out != nullptr) {
    for (u32 i = 0; i < size && i < *count; ++i)
      out[i] = entries[i];
  }
  *count = size;
  const Fails here = out != nullptr ? Fails::after_count : Fails::at_count;
  if (listing.fails == here) return VK_ERROR_OUT_OF_HOST_MEMORY;
  return listing.cut && out != nullptr ? VK_INCOMPLETE : VK_SUCCESS;
}

struct MadeUpDriver {
  ListAnswer answers[k_list_calls];
  u32 list_calls = 0;
  Listing layer_list;               // the instance's layers: the validation layer
  Listing layer_extension_list;     // that layer's own: the validation features
  Listing instance_extension_list;  // the two surface extensions
  // The one extension its device offers, or none, and the list of it: `faulty_device_list` says
  // which of the lists asked for, from 1, is the one that may fail, and 0 that each is.
  std::string_view device_extension;
  Listing device_extension_list;
  u32 device_lists = 0;
  u32 faulty_device_list = 0;
  // Whether its device has every feature and limit a device is refused for. For the adapters'
  // report alone: a creation over it whose lists are good goes on to the GPU lock.
  bool capable = false;
  // Whether its device presents to a surface, and what it then offers there.
  bool presents = false;
  Listing surface_format_list;
  Listing present_mode_list;
  // What the last instance was made with.
  u32 layers_enabled = 0;
  u32 extensions_enabled = 0;
  u32 instances_made = 0;
  u32 instances_destroyed = 0;
  u32 devices_asked = 0;
  u32 surfaces_made = 0;
  u32 surfaces_destroyed = 0;
  // Queries of a handle this driver never gave out, a null one among them: what a real driver may
  // answer with a crash.
  u32 unknown_handles = 0;
};

MadeUpDriver* g_driver = nullptr;

// More than any limit's floor, and a power of two so that it is a workgroup's size as well.
constexpr u32 k_ample = 1u << 30;

void offer_limits(VkPhysicalDeviceLimits& out) {
  out.maxPushConstantsSize = k_ample;
  out.maxComputeWorkGroupInvocations = k_ample;
  out.maxComputeWorkGroupSize[0] = k_ample;
  out.maxComputeWorkGroupSize[1] = k_ample;
  out.maxComputeWorkGroupCount[0] = k_ample;
  out.maxComputeWorkGroupCount[1] = k_ample;
  out.maxComputeSharedMemorySize = k_ample;
  out.maxMemoryAllocationCount = k_ample;
}

void offer_descriptors(VkPhysicalDeviceDescriptorIndexingProperties& out) {
  out.maxPerStageDescriptorUpdateAfterBindSampledImages = k_ample;
  out.maxPerStageDescriptorUpdateAfterBindStorageImages = k_ample;
  out.maxPerStageDescriptorUpdateAfterBindSamplers = k_ample;
  out.maxPerStageUpdateAfterBindResources = k_ample;
  out.maxDescriptorSetUpdateAfterBindSampledImages = k_ample;
  out.maxDescriptorSetUpdateAfterBindStorageImages = k_ample;
  out.maxDescriptorSetUpdateAfterBindSamplers = k_ample;
}

void offer_features12(VkPhysicalDeviceVulkan12Features& out) {
  out.bufferDeviceAddress = VK_TRUE;
  out.descriptorIndexing = VK_TRUE;
  out.runtimeDescriptorArray = VK_TRUE;
  out.descriptorBindingPartiallyBound = VK_TRUE;
  out.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
  out.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
  out.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
  out.timelineSemaphore = VK_TRUE;
  out.scalarBlockLayout = VK_TRUE;
  out.hostQueryReset = VK_TRUE;
  out.drawIndirectCount = VK_TRUE;
}

void offer_features13(VkPhysicalDeviceVulkan13Features& out) {
  out.dynamicRendering = VK_TRUE;
  out.synchronization2 = VK_TRUE;
  out.maintenance4 = VK_TRUE;
}

// The struct of a query's chain that says it is `type`, or null.
void* chained(void* first, VkStructureType type) {
  for (auto* node = static_cast<VkBaseOutStructure*>(first); node != nullptr; node = node->pNext) {
    if (node->sType == type) return node;
  }
  return nullptr;
}

void describe(VkPhysicalDevice device, VkPhysicalDeviceProperties& out) {
  out = VkPhysicalDeviceProperties{};
  const bool chosen = device == chosen_device();
  if (!chosen && device != other_device()) {
    ++g_driver->unknown_handles;
    return;
  }
  out.apiVersion = VK_API_VERSION_1_3;
  out.vendorID = 0xFFFF;
  out.deviceID = chosen ? 1u : 2u;
  std::memcpy(out.deviceName, k_device_name, sizeof(k_device_name));
  if (g_driver->capable) offer_limits(out.limits);
}

VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info,
                                               const VkAllocationCallbacks*, VkInstance* out) {
  ++g_driver->instances_made;
  g_driver->layers_enabled = info->enabledLayerCount;
  g_driver->extensions_enabled = info->enabledExtensionCount;
  *out = made_up_instance();
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance, const VkAllocationCallbacks*) {
  ++g_driver->instances_destroyed;
}

VkExtensionProperties extension(std::string_view name) {
  VkExtensionProperties out{};
  std::memcpy(out.extensionName, name.data(), name.size());
  return out;
}

VKAPI_ATTR VkResult VKAPI_CALL instance_layers(u32* count, VkLayerProperties* out) {
  constexpr std::string_view k_name = "VK_LAYER_KHRONOS_validation";
  VkLayerProperties layer{};
  std::memcpy(layer.layerName, k_name.data(), k_name.size());
  return answer_list(g_driver->layer_list, &layer, 1, count, out);
}

// With no layer named, the two the display probe asks for. A device's creation enables neither: no
// case here brings it surface extensions.
VKAPI_ATTR VkResult VKAPI_CALL instance_extensions(const char* layer, u32* count,
                                                   VkExtensionProperties* out) {
  if (layer != nullptr) {
    const VkExtensionProperties brought = extension("VK_EXT_validation_features");
    return answer_list(g_driver->layer_extension_list, &brought, 1, count, out);
  }
  const VkExtensionProperties offered[] = {extension("VK_KHR_surface"),
                                           extension("VK_KHR_win32_surface")};
  return answer_list(g_driver->instance_extension_list, offered, 2, count, out);
}

VKAPI_ATTR VkResult VKAPI_CALL list_devices(VkInstance, u32* count, VkPhysicalDevice* devices) {
  const u32 call = g_driver->list_calls++;
  if (call >= k_list_calls) return VK_ERROR_UNKNOWN;
  const ListAnswer& answer = g_driver->answers[call];
  if (devices != nullptr) {
    for (u32 i = 0; i < answer.written && i < *count; ++i)
      devices[i] = answer.handles[i];
  }
  *count = answer.count;
  return answer.result;
}

VKAPI_ATTR void VKAPI_CALL properties(VkPhysicalDevice device, VkPhysicalDeviceProperties* out) {
  describe(device, *out);
}

VKAPI_ATTR void VKAPI_CALL properties2(VkPhysicalDevice device, VkPhysicalDeviceProperties2* out) {
  describe(device, out->properties);
  if (!g_driver->capable) return;
  constexpr VkStructureType k_type =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES;
  if (void* indexing = chained(out->pNext, k_type)) {
    offer_descriptors(*static_cast<VkPhysicalDeviceDescriptorIndexingProperties*>(indexing));
  }
}

VKAPI_ATTR void VKAPI_CALL memory_properties(VkPhysicalDevice,
                                             VkPhysicalDeviceMemoryProperties* out) {
  *out = VkPhysicalDeviceMemoryProperties{};
}

// Nothing is offered but by a capable device: the caller's structs stay the zeros it made them.
VKAPI_ATTR void VKAPI_CALL features2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* out) {
  if (!g_driver->capable) return;
  out->features.multiDrawIndirect = VK_TRUE;
  out->features.shaderInt64 = VK_TRUE;
  if (void* v12 = chained(out->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)) {
    offer_features12(*static_cast<VkPhysicalDeviceVulkan12Features*>(v12));
  }
  if (void* v13 = chained(out->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)) {
    offer_features13(*static_cast<VkPhysicalDeviceVulkan13Features*>(v13));
  }
}

VKAPI_ATTR VkResult VKAPI_CALL device_extensions(VkPhysicalDevice, const char*, u32* count,
                                                 VkExtensionProperties* out) {
  MadeUpDriver& driver = *g_driver;
  if (out == nullptr) ++driver.device_lists;
  if (driver.device_extension.empty()) {
    *count = 0;
    return VK_SUCCESS;
  }
  const VkExtensionProperties offered = extension(driver.device_extension);
  const bool may_fail =
      driver.faulty_device_list == 0 || driver.faulty_device_list == driver.device_lists;
  Listing healthy;
  return answer_list(may_fail ? driver.device_extension_list : healthy, &offered, 1, count, out);
}

VKAPI_ATTR void VKAPI_CALL queue_families(VkPhysicalDevice, u32* count,
                                          VkQueueFamilyProperties* out) {
  if (out != nullptr && *count > 0) {
    out[0] = VkQueueFamilyProperties{};
    out[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    out[0].queueCount = 1;
  }
  *count = 1;
}

// Never reached while the requirements, or a list that failed, refuse the made-up device; counted,
// so that a creation that came to accept it is a red case and not a call through a null pointer.
VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice, const VkDeviceCreateInfo*,
                                             const VkAllocationCallbacks*, VkDevice*) {
  ++g_driver->devices_asked;
  return VK_ERROR_INITIALIZATION_FAILED;
}

#if defined(_WIN32)
VKAPI_ATTR VkResult VKAPI_CALL create_surface(VkInstance, const VkWin32SurfaceCreateInfoKHR*,
                                              const VkAllocationCallbacks*, VkSurfaceKHR* out) {
  ++g_driver->surfaces_made;
  *out = reinterpret_cast<VkSurfaceKHR>(std::uintptr_t{0x4000});
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroy_surface(VkInstance, VkSurfaceKHR, const VkAllocationCallbacks*) {
  ++g_driver->surfaces_destroyed;
}

// Where no family presents, the probe asks a device for nothing past this.
VKAPI_ATTR VkResult VKAPI_CALL surface_support(VkPhysicalDevice, u32, VkSurfaceKHR, VkBool32* out) {
  *out = g_driver->presents ? VK_TRUE : VK_FALSE;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL surface_formats(VkPhysicalDevice, VkSurfaceKHR, u32* count,
                                               VkSurfaceFormatKHR* out) {
  const VkSurfaceFormatKHR offered = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  return answer_list(g_driver->surface_format_list, &offered, 1, count, out);
}

VKAPI_ATTR VkResult VKAPI_CALL present_modes(VkPhysicalDevice, VkSurfaceKHR, u32* count,
                                             VkPresentModeKHR* out) {
  const VkPresentModeKHR offered = VK_PRESENT_MODE_FIFO_KHR;
  return answer_list(g_driver->present_mode_list, &offered, 1, count, out);
}
#endif

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL entry_point(VkInstance, const char* wanted) {
  struct Entry {
    std::string_view name;
    PFN_vkVoidFunction function;
  };
  const Entry entries[] = {
      {"vkDestroyInstance", reinterpret_cast<PFN_vkVoidFunction>(&destroy_instance)},
      {"vkEnumeratePhysicalDevices", reinterpret_cast<PFN_vkVoidFunction>(&list_devices)},
      {"vkGetPhysicalDeviceProperties", reinterpret_cast<PFN_vkVoidFunction>(&properties)},
      {"vkGetPhysicalDeviceProperties2", reinterpret_cast<PFN_vkVoidFunction>(&properties2)},
      {"vkGetPhysicalDeviceMemoryProperties",
       reinterpret_cast<PFN_vkVoidFunction>(&memory_properties)},
      {"vkGetPhysicalDeviceFeatures2", reinterpret_cast<PFN_vkVoidFunction>(&features2)},
      {"vkEnumerateDeviceExtensionProperties",
       reinterpret_cast<PFN_vkVoidFunction>(&device_extensions)},
      {"vkGetPhysicalDeviceQueueFamilyProperties",
       reinterpret_cast<PFN_vkVoidFunction>(&queue_families)},
      {"vkCreateDevice", reinterpret_cast<PFN_vkVoidFunction>(&create_device)},
#if defined(_WIN32)
      {"vkCreateWin32SurfaceKHR", reinterpret_cast<PFN_vkVoidFunction>(&create_surface)},
      {"vkDestroySurfaceKHR", reinterpret_cast<PFN_vkVoidFunction>(&destroy_surface)},
      {"vkGetPhysicalDeviceSurfaceSupportKHR",
       reinterpret_cast<PFN_vkVoidFunction>(&surface_support)},
      {"vkGetPhysicalDeviceSurfaceFormatsKHR",
       reinterpret_cast<PFN_vkVoidFunction>(&surface_formats)},
      {"vkGetPhysicalDeviceSurfacePresentModesKHR",
       reinterpret_cast<PFN_vkVoidFunction>(&present_modes)},
#endif
  };
  for (const Entry& entry : entries) {
    if (entry.name == wanted) return entry.function;
  }
  return nullptr;
}

// Puts the driver behind volk's loader-level pointers and puts the loader's own back. The
// instance-level ones are filled from `vkGetInstanceProcAddr` at every instance the engine makes
// (volk_instance.h), so the next real instance fills them again.
class DriverScope {
 public:
  explicit DriverScope(MadeUpDriver& driver)
      : entry_point_(vkGetInstanceProcAddr),
        create_instance_(vkCreateInstance),
        instance_layers_(vkEnumerateInstanceLayerProperties),
        instance_extensions_(vkEnumerateInstanceExtensionProperties) {
    g_driver = &driver;
    vkGetInstanceProcAddr = &entry_point;
    vkCreateInstance = &create_instance;
    vkEnumerateInstanceLayerProperties = &instance_layers;
    vkEnumerateInstanceExtensionProperties = &instance_extensions;
  }
  ~DriverScope() {
    vkGetInstanceProcAddr = entry_point_;
    vkCreateInstance = create_instance_;
    vkEnumerateInstanceLayerProperties = instance_layers_;
    vkEnumerateInstanceExtensionProperties = instance_extensions_;
    g_driver = nullptr;
  }
  DriverScope(const DriverScope&) = delete;
  DriverScope& operator=(const DriverScope&) = delete;

 private:
  PFN_vkGetInstanceProcAddr entry_point_;
  PFN_vkCreateInstance create_instance_;
  PFN_vkEnumerateInstanceLayerProperties instance_layers_;
  PFN_vkEnumerateInstanceExtensionProperties instance_extensions_;
};

// The loader library is asked for once a process and before anything else, so these cases need it
// to be there, with or without a driver behind it. Without it a case is a skip, in the words this
// suite's skips are counted by (raster_path.h).
bool loader_missing() {
  std::string why;
  if (gfx::vulkan_available(&why)) return false;
  MESSAGE("skipped: nothing was checked: " << why);
  return true;
}

u32 errors_in(const log::RingSink& ring) {
  u32 errors = 0;
  ring.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.level == log::Level::Error) ++errors;
  });
  return errors;
}

// The warnings that name a call, and the last one's call and result: how a list whose reader has no
// way to refuse says that it was not read, or not whole.
struct Unread {
  u32 lines = 0;
  std::string call;
  std::string result;
};

Unread unread_in(const log::RingSink& ring) {
  Unread unread;
  ring.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.level != log::Level::Warn) return;
    for (const log::Field& field : entry.fields) {
      if (field.key == "result" && field.kind == log::Field::Kind::String)
        unread.result = std::string(field.string());
      if (field.key != "call") continue;
      ++unread.lines;
      unread.call = std::string(field.string());
    }
  });
  return unread;
}

// How the made-up list of a device's extensions fails, as an error and a verdict's reason say it.
constexpr std::string_view k_unlisted =
    "vkEnumerateDeviceExtensionProperties: VK_ERROR_OUT_OF_HOST_MEMORY";

// The verdict's reasons that name that call and its result.
u32 unlisted_reasons(const gfx::DeviceVerdict& verdict) {
  u32 reasons = 0;
  for (const std::string& reason : verdict.blocking) {
    if (reason.starts_with(k_unlisted)) ++reasons;
  }
  return reasons;
}

// Whether the requirements table found the device's one extension.
bool passes(std::span<const gfx::DeviceRequirement> rows, std::string_view name) {
  for (const gfx::DeviceRequirement& row : rows) {
    if (row.name == name) return row.pass;
  }
  return false;
}

struct Outcome {
  bool created = false;
  std::string error;
  u32 errors_logged = 0;
  Unread unread;
  // What the device still says after a refusal: its verdict, and its extension in the table.
  gfx::DeviceVerdict verdict;
  bool in_table = false;
};

Outcome create_with(MadeUpDriver& driver, const gfx::DeviceOptions& options) {
  Outcome outcome;
  log::RingSink ring(32);
  log::add_sink(&ring);
  {
    const DriverScope scope(driver);
    gfx::Device device;
    outcome.created = device.create(options, &outcome.error);
    outcome.verdict = device.verdict();
    outcome.in_table = passes(device.requirements(), driver.device_extension);
  }
  log::remove_sink(&ring);
  outcome.errors_logged = errors_in(ring);
  outcome.unread = unread_in(ring);
  return outcome;
}

gfx::DeviceOptions quiet_options() {
  gfx::DeviceOptions options;
  options.debug_messenger = false;
  return options;
}

// One creation over the made-up driver, whose first two answers are always the one device: what is
// under test is the second pair.
Outcome create_over(MadeUpDriver& driver, const ListAnswer& count, const ListAnswer& list) {
  driver.answers[0] = counted(1);
  driver.answers[1] = listed(chosen_device());
  driver.answers[2] = count;
  driver.answers[3] = list;
  return create_with(driver, quiet_options());
}

// The same with the device found both times, for a case about another list.
Outcome create_found(MadeUpDriver& driver, const gfx::DeviceOptions& options) {
  for (u32 pair = 0; pair < k_list_calls; pair += 2) {
    driver.answers[pair] = counted(1);
    driver.answers[pair + 1] = listed(chosen_device());
  }
  return create_with(driver, options);
}

// The calls a list takes when it fails: a failed count is followed by no second one.
u32 calls_when(Fails fails) { return fails == Fails::at_count ? 1u : 2u; }

// What holds of every creation here, refused where it may be.
void check_left_clean(const MadeUpDriver& driver, const Outcome& outcome) {
  CHECK_FALSE(outcome.created);
  CHECK(driver.unknown_handles == 0);
  CHECK(driver.devices_asked == 0);
  CHECK(driver.instances_made == 2);
  CHECK(driver.instances_destroyed == 2);
}

bool reached_the_requirements(const Outcome& outcome) {
  return outcome.error.starts_with("this device cannot run the renderer");
}

// Two scripted calls of a list of the numbers from 1, in which a zero is an entry nobody wrote:
// the count and result of the first, then what the second writes, the count it leaves, its result.
struct TwoCalls {
  VkResult counted = VK_SUCCESS;
  u32 count = 0;
  u32 written = 0;
  u32 left = 0;
  VkResult filled = VK_SUCCESS;
};

struct ReadScript {
  VkResult result = VK_SUCCESS;
  Vector<u32> entries;
  bool cut = true;  // an older list's, as below
  u32 calls = 0;
};

ReadScript read_script(const TwoCalls& script) {
  ReadScript read;
  read.entries.push_back(7);  // an older list's, which no outcome may keep
  const auto call = [&](u32* count, u32* entries) {
    ++read.calls;
    if (entries == nullptr) {
      *count = script.count;
      return script.counted;
    }
    for (u32 i = 0; i < script.written && i < *count; ++i)
      entries[i] = i + 1;
    *count = script.left;
    return script.filled;
  };
  read.result = gfx::detail::read_list(read.entries, call, &read.cut);
  return read;
}

// The adapters' report over the made-up driver, and where its one device's extension is said to be:
// in the report's own list, and in the requirements table beside it. `text` is what a person reads.
struct Report {
  bool enumerated = false;
  std::string error;
  u32 adapters = 0;
  bool in_report = false;
  bool in_table = false;
  std::string tier;  // the hardware's, beside the verdict's
  gfx::DeviceVerdict verdict;
  std::string text;
  u32 errors_logged = 0;
  Unread unread;
};

Report report_over(MadeUpDriver& driver, VkResult devices_filled = VK_SUCCESS) {
  driver.answers[0] = counted(1);
  driver.answers[1] = listed(chosen_device(), devices_filled);
  driver.device_extension = "VK_KHR_swapchain";
  Report report;
  Vector<gfx::AdapterInfo> adapters;
  log::RingSink ring(32);
  log::add_sink(&ring);
  {
    const DriverScope scope(driver);
    report.enumerated = gfx::enumerate_adapters(adapters, &report.error);
  }
  log::remove_sink(&ring);
  report.errors_logged = errors_in(ring);
  report.unread = unread_in(ring);
  report.adapters = adapters.size();
  const std::string name(driver.device_extension);
  for (const gfx::AdapterInfo& adapter : adapters) {
    const bool* present = adapter.extensions.find_value(name);
    report.in_report = present != nullptr && *present;
    report.in_table = passes({adapter.requirements.data(), adapter.requirements.size()}, name);
    report.tier = adapter.tier;
    report.verdict = adapter.verdict;
  }
  report.text = gfx::describe_adapters({adapters.data(), adapters.size()});
  return report;
}

// Every row a device is refused for, met: a creation over the made-up driver then passes the
// requirements table, and only a list of the device's extensions that failed still refuses it.
void meet_requirements(gfx::DeviceOptions& options) {
  Vector<gfx::DeviceRequirement> rows;
  gfx::evaluate_requirements(gfx::DeviceCaps{}, rows);
  for (const gfx::DeviceRequirement& row : rows) {
    if (row.level != gfx::RequirementLevel::Required) continue;
    gfx::LimitOverride met;
    met.name = row.name;
    met.value = 1u << 30;
    options.overrides.limits.push_back(met);
  }
}

#if defined(_WIN32)
// The probe asks DXGI for the outputs before it asks Vulkan for anything.
bool displays_unreadable() {
  Vector<gfx::DisplayOutput> outputs;
  std::string why;
  if (gfx::display_outputs(outputs, &why)) return false;
  MESSAGE("skipped: nothing was checked: " << why);
  return true;
}

struct ProbeOutcome {
  bool probed = false;
  std::string error;
  u32 errors_logged = 0;
  u32 offers = 0;  // devices reported, over every output, and what they offer there
  u32 formats = 0;
  u32 modes = 0;
  u32 hdr = 0;
  Unread unread;
};

ProbeOutcome probe_over(MadeUpDriver& driver, const ListAnswer& count, const ListAnswer& list) {
  driver.answers[0] = count;
  driver.answers[1] = list;
  ProbeOutcome outcome;
  Vector<gfx::DisplayOutput> outputs;
  log::RingSink ring(32);
  log::add_sink(&ring);
  {
    const DriverScope scope(driver);
    bool colorspace = false;
    outcome.probed = gfx::probe_displays(outputs, colorspace, &outcome.error);
  }
  log::remove_sink(&ring);
  outcome.errors_logged = errors_in(ring);
  outcome.unread = unread_in(ring);
  for (const gfx::DisplayOutput& output : outputs) {
    outcome.offers += static_cast<u32>(output.surfaces.size());
    for (const gfx::SurfaceOffers& offers : output.surfaces) {
      outcome.formats += static_cast<u32>(offers.formats.size());
      outcome.modes += static_cast<u32>(offers.present_modes.size());
      outcome.hdr += offers.hdr_metadata ? 1u : 0u;
    }
  }
  return outcome;
}

// What holds of every probe here, refused or not.
void check_probe_left_clean(const MadeUpDriver& driver) {
  CHECK(driver.unknown_handles == 0);
  CHECK(driver.devices_asked == 0);
  CHECK(driver.instances_made == 1);
  CHECK(driver.instances_destroyed == 1);
  CHECK(driver.surfaces_destroyed == driver.surfaces_made);
}
#endif

}  // namespace

TEST_CASE("gfx: a device listed twice is found and reaches the requirements") {
  if (loader_missing()) return;
  MadeUpDriver driver;
  const Outcome outcome = create_over(driver, counted(1), listed(chosen_device()));
  CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
  CHECK(outcome.errors_logged == 0);
  CHECK(driver.list_calls == 4);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: a device list that cannot be counted refuses the device") {
  if (loader_missing()) return;
  MadeUpDriver driver;
  // The count a failed call leaves is nobody's: here two, for which nothing was ever written.
  const Outcome outcome = create_over(driver, failed(VK_ERROR_OUT_OF_HOST_MEMORY, 2),
                                      failed(VK_ERROR_OUT_OF_HOST_MEMORY, 2));
  CHECK(outcome.error == "vkEnumeratePhysicalDevices: VK_ERROR_OUT_OF_HOST_MEMORY");
  CHECK(outcome.errors_logged == 1);
  CHECK(driver.list_calls == 3);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: a device list that fails after its count refuses the device") {
  if (loader_missing()) return;
  MadeUpDriver driver;
  const Outcome outcome =
      create_over(driver, counted(2), failed(VK_ERROR_INITIALIZATION_FAILED, 2));
  CHECK(outcome.error == "vkEnumeratePhysicalDevices: VK_ERROR_INITIALIZATION_FAILED");
  CHECK(outcome.errors_logged == 1);
  CHECK(driver.list_calls == 4);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: a device list that shrank is read no further than it was written") {
  if (loader_missing()) return;
  constexpr std::string_view k_disappeared =
      "adapter disappeared between enumeration and creation: VK_ERROR_INITIALIZATION_FAILED";
  SUBCASE("to another device") {
    MadeUpDriver driver;
    const Outcome outcome = create_over(driver, counted(2), listed(other_device()));
    CHECK(outcome.error == k_disappeared);
    CHECK(outcome.errors_logged == 1);
    CHECK(driver.list_calls == 4);
    check_left_clean(driver, outcome);
  }
  SUBCASE("to none") {
    MadeUpDriver driver;
    const Outcome outcome = create_over(driver, counted(0), counted(0));
    CHECK(outcome.error == k_disappeared);
    CHECK(outcome.errors_logged == 1);
    CHECK(driver.list_calls == 3);
    check_left_clean(driver, outcome);
  }
}

TEST_CASE("gfx: a device list that grew still finds the chosen device") {
  if (loader_missing()) return;
  MadeUpDriver driver;
  const Outcome outcome = create_over(driver, counted(1), listed(chosen_device(), VK_INCOMPLETE));
  CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
  CHECK(outcome.errors_logged == 0);
  CHECK(driver.list_calls == 4);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: a list read whole holds only what was written") {
  SUBCASE("both calls succeed") {
    const ReadScript read = read_script({VK_SUCCESS, 3, 3, 3, VK_SUCCESS});
    REQUIRE(read.calls == 2);
    CHECK(read.result == VK_SUCCESS);
    REQUIRE(read.entries.size() == 3);
    CHECK(read.entries[0] == 1);
    CHECK(read.entries[2] == 3);
  }
  SUBCASE("it shrank") {
    const ReadScript read = read_script({VK_SUCCESS, 3, 1, 1, VK_SUCCESS});
    REQUIRE(read.calls == 2);
    CHECK(read.result == VK_SUCCESS);
    REQUIRE(read.entries.size() == 1);
    CHECK(read.entries[0] == 1);
    CHECK_FALSE(read.cut);
  }
  SUBCASE("it grew") {
    const ReadScript read = read_script({VK_SUCCESS, 2, 2, 2, VK_INCOMPLETE});
    REQUIRE(read.calls == 2);
    CHECK(read.result == VK_SUCCESS);
    REQUIRE(read.entries.size() == 2);
    CHECK(read.entries[1] == 2);
    CHECK(read.cut);
  }
  SUBCASE("there is none") {
    const ReadScript read = read_script({VK_SUCCESS, 0, 0, 0, VK_SUCCESS});
    REQUIRE(read.calls == 1);
    CHECK(read.result == VK_SUCCESS);
    CHECK(read.entries.empty());
  }
  SUBCASE("the count fails") {
    const ReadScript read = read_script({VK_ERROR_OUT_OF_HOST_MEMORY, 3, 3, 3, VK_SUCCESS});
    REQUIRE(read.calls == 1);
    CHECK(read.result == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(read.entries.empty());
    CHECK_FALSE(read.cut);
  }
  SUBCASE("the entries fail") {
    const ReadScript read = read_script({VK_SUCCESS, 3, 1, 3, VK_ERROR_OUT_OF_HOST_MEMORY});
    REQUIRE(read.calls == 2);
    CHECK(read.result == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(read.entries.empty());
  }
}

TEST_CASE("gfx: an adapter whose extension list fails is reported without them") {
  if (loader_missing()) return;
  {
    MadeUpDriver driver;
    const Report report = report_over(driver);
    REQUIRE_MESSAGE(report.enumerated, report.error);
    // One list, for the report itself and for the requirements table.
    REQUIRE(driver.device_lists == 1);
    REQUIRE(report.in_report);
    REQUIRE(report.in_table);
    CHECK(report.unread.lines == 0);
    CHECK(unlisted_reasons(report.verdict) == 0);
  }
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.device_extension_list.fails = fails;
    const Report report = report_over(driver);
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK(driver.device_extension_list.calls == calls_when(fails));
    CHECK(driver.device_lists == 1);
    CHECK_MESSAGE(report.enumerated, report.error);
    CHECK(report.adapters == 1);
    CHECK_FALSE(report.in_report);
    CHECK_FALSE(report.in_table);
    CHECK(report.unread.lines == 1);
    CHECK(report.unread.call == "vkEnumerateDeviceExtensionProperties");
    CHECK(report.errors_logged == 0);
    // Beside the rows this device does not meet, which are reasons as they were.
    CHECK(unlisted_reasons(report.verdict) == 1);
    CHECK(report.verdict.blocking.size() > 1);
    CHECK(driver.unknown_handles == 0);
    CHECK(driver.instances_destroyed == driver.instances_made);
  }
}

TEST_CASE("gfx: a card whose extension list fails is not reported usable") {
  if (loader_missing()) return;
  {
    MadeUpDriver driver;
    driver.capable = true;
    const Report report = report_over(driver);
    REQUIRE_MESSAGE(report.enumerated, report.error);
    // With its list read the renderer runs on it.
    REQUIRE_MESSAGE(report.verdict.usable, report.text);
    REQUIRE(report.verdict.tier == "raster");
    REQUIRE(report.tier == "raster");
    CHECK(report.verdict.blocking.empty());
    CHECK(report.text.find("renderer: yes") != std::string::npos);
  }
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.capable = true;
    driver.device_extension_list.fails = fails;
    const Report report = report_over(driver);
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK_MESSAGE(report.enumerated, report.error);
    CHECK_FALSE(report.verdict.usable);
    CHECK(report.verdict.tier == "none");
    // The hardware's own is not "raster" beside it: the extensions that decide it were not read.
    CHECK(report.tier == "unknown");
    CHECK(report.verdict.blocking.size() == 1);
    CHECK(unlisted_reasons(report.verdict) == 1);
    // Nobody read what it lacks, so no sentence says "no" of an extension by its name.
    for (const std::string& line : report.verdict.degraded) {
      CHECK_MESSAGE(!line.starts_with("no VK_"), line);
    }
    CHECK(report.text.find("renderer: no") != std::string::npos);
    CHECK(report.text.find(k_unlisted) != std::string::npos);
  }
}

TEST_CASE("gfx: a device list cut short is reported and refuses no creation") {
  if (loader_missing()) return;
  {
    MadeUpDriver driver;
    const Report report = report_over(driver, VK_INCOMPLETE);
    REQUIRE(driver.list_calls == 2);
    CHECK_MESSAGE(report.enumerated, report.error);
    CHECK(report.adapters == 1);
    CHECK(report.errors_logged == 0);
    CHECK(report.unread.lines == 1);
    CHECK(report.unread.call == "vkEnumeratePhysicalDevices");
    CHECK(report.unread.result == "VK_INCOMPLETE");
    CHECK(driver.unknown_handles == 0);
    CHECK(driver.instances_destroyed == driver.instances_made);
  }
  // The adapters' list is the first a creation asks for, before its own.
  MadeUpDriver driver;
  driver.answers[0] = counted(1);
  driver.answers[1] = listed(chosen_device(), VK_INCOMPLETE);
  driver.answers[2] = counted(1);
  driver.answers[3] = listed(chosen_device());
  const Outcome outcome = create_with(driver, quiet_options());
  CHECK(driver.list_calls == 4);
  CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
  CHECK(outcome.errors_logged == 0);
  CHECK(outcome.unread.lines == 1);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: an extension list cut short is kept and said") {
  if (loader_missing()) return;
  {
    MadeUpDriver driver;
    driver.device_extension_list.cut = true;
    const Report report = report_over(driver);
    REQUIRE(driver.device_extension_list.calls == 2);
    CHECK_MESSAGE(report.enumerated, report.error);
    CHECK(report.in_report);
    CHECK(report.in_table);
    CHECK(unlisted_reasons(report.verdict) == 0);
    CHECK(report.tier == "raster");
    CHECK(report.unread.lines == 1);
    CHECK(report.unread.call == "vkEnumerateDeviceExtensionProperties");
    CHECK(report.unread.result == "VK_INCOMPLETE");
    CHECK(report.errors_logged == 0);
  }
  // At a creation the second list is the device's own, and the only one cut here.
  MadeUpDriver driver;
  driver.device_extension = "VK_KHR_swapchain";
  driver.faulty_device_list = 2;
  driver.device_extension_list.cut = true;
  const Outcome outcome = create_found(driver, quiet_options());
  REQUIRE(driver.device_lists == 2);
  REQUIRE(driver.device_extension_list.calls == 2);
  CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
  CHECK(outcome.in_table);
  CHECK(outcome.unread.lines == 1);
  CHECK(outcome.unread.call == "vkEnumerateDeviceExtensionProperties");
  CHECK(outcome.unread.result == "VK_INCOMPLETE");
  CHECK(outcome.errors_logged == 0);
  check_left_clean(driver, outcome);
}

TEST_CASE("gfx: an instance extension list that fails refuses the device") {
  if (loader_missing()) return;
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.instance_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, quiet_options());
    REQUIRE(driver.instance_extension_list.calls > 0);
    CHECK(driver.instance_extension_list.calls == calls_when(fails));
    CHECK_FALSE(outcome.created);
    CHECK(outcome.error == "vkEnumerateInstanceExtensionProperties: VK_ERROR_OUT_OF_HOST_MEMORY");
    CHECK(outcome.errors_logged == 1);
    // The adapters' instance alone: the device's own was never asked for.
    CHECK(driver.instances_made == 1);
    CHECK(driver.instances_destroyed == 1);
    CHECK(driver.list_calls == 2);
  }
}

TEST_CASE("gfx: a layer list that fails brings no validation layer") {
  if (loader_missing()) return;
  gfx::DeviceOptions options = quiet_options();
  options.validation = true;
  {
    MadeUpDriver driver;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.layer_list.calls == 2);
    REQUIRE(driver.layers_enabled == 1);
    CHECK(outcome.unread.lines == 0);
    check_left_clean(driver, outcome);
  }
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.layer_list.fails = fails;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.layer_list.calls > 0);
    CHECK(driver.layer_list.calls == calls_when(fails));
    CHECK(driver.layers_enabled == 0);
    CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
    CHECK(outcome.unread.lines == 1);
    CHECK(outcome.unread.call == "vkEnumerateInstanceLayerProperties");
    CHECK(outcome.errors_logged == 0);
    check_left_clean(driver, outcome);
  }
}

TEST_CASE("gfx: a layer's extension list that fails brings no synchronization checks") {
  if (loader_missing()) return;
  gfx::DeviceOptions options = quiet_options();
  options.validation = true;
  options.synchronization_validation = true;
  {
    MadeUpDriver driver;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.layer_extension_list.calls == 2);
    REQUIRE(driver.extensions_enabled == 1);
    CHECK(outcome.unread.lines == 0);
    check_left_clean(driver, outcome);
  }
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.layer_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.layer_extension_list.calls > 0);
    CHECK(driver.layer_extension_list.calls == calls_when(fails));
    CHECK(driver.layers_enabled == 1);
    CHECK(driver.extensions_enabled == 0);
    CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
    CHECK(outcome.unread.lines == 1);
    CHECK(outcome.unread.call == "vkEnumerateInstanceExtensionProperties");
    CHECK(outcome.errors_logged == 0);
    check_left_clean(driver, outcome);
  }
}

// The refusal comes before the GPU lock is asked for. Were it lost, the creation would go on to the
// lock, as any device's does, and then to the made-up `vkCreateDevice`, which refuses and counts.
TEST_CASE("gfx: a device extension list that fails refuses the device") {
  if (loader_missing()) return;
  gfx::DeviceOptions options = quiet_options();
  meet_requirements(options);
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.device_extension = "VK_KHR_swapchain";
    // The first is the adapters' report's, which is good here: the failure is one that passes.
    driver.faulty_device_list = 2;
    driver.device_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.device_lists == 2);
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK(driver.device_extension_list.calls == calls_when(fails));
    CHECK(outcome.error == k_unlisted);
    CHECK(outcome.errors_logged == 1);
    CHECK(outcome.unread.lines == 0);
    CHECK_FALSE(outcome.verdict.usable);
    CHECK(outcome.verdict.tier == "none");
    CHECK(outcome.verdict.blocking.size() == 1);
    CHECK(unlisted_reasons(outcome.verdict) == 1);
    check_left_clean(driver, outcome);
  }
}

TEST_CASE("gfx: a creation lists its device's extensions once") {
  if (loader_missing()) return;
  {
    // This device is refused for its rows, after the table has read the extension off the list.
    MadeUpDriver driver;
    driver.device_extension = "VK_KHR_swapchain";
    const Outcome outcome = create_found(driver, quiet_options());
    REQUIRE(driver.device_lists == 2);
    CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
    CHECK(outcome.in_table);
    CHECK(outcome.errors_logged == 0);
    CHECK(outcome.unread.lines == 0);
    check_left_clean(driver, outcome);
  }
  // Every list fails, the adapters' report's among them, and the creation asks no third time.
  gfx::DeviceOptions options = quiet_options();
  meet_requirements(options);
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.device_extension = "VK_KHR_swapchain";
    driver.device_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK(driver.device_lists == 2);
    CHECK(driver.device_extension_list.calls == 2 * calls_when(fails));
    CHECK(outcome.error == k_unlisted);
    CHECK(outcome.errors_logged == 1);
    CHECK(outcome.unread.lines == 1);
    check_left_clean(driver, outcome);
  }
}

TEST_CASE("gfx: a device short of its requirements is told them when its extension list fails") {
  if (loader_missing()) return;
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.device_extension = "VK_KHR_swapchain";
    driver.faulty_device_list = 2;
    driver.device_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, quiet_options());
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK_MESSAGE(reached_the_requirements(outcome), outcome.error);
    CHECK_FALSE(outcome.in_table);
    // The list's failure is in the log.
    CHECK(outcome.errors_logged == 1);
    CHECK(outcome.unread.lines == 0);
    check_left_clean(driver, outcome);
  }
}

#if defined(_WIN32)
TEST_CASE("gfx: a device list that fails refuses the display probe") {
  if (loader_missing() || displays_unreadable()) return;
  SUBCASE("at its count") {
    MadeUpDriver driver;
    const ProbeOutcome outcome = probe_over(driver, failed(VK_ERROR_OUT_OF_HOST_MEMORY, 2),
                                            failed(VK_ERROR_OUT_OF_HOST_MEMORY, 2));
    CHECK_FALSE(outcome.probed);
    CHECK(outcome.error == "vkEnumeratePhysicalDevices failed: VK_ERROR_OUT_OF_HOST_MEMORY");
    CHECK(outcome.errors_logged == 1);
    CHECK(driver.list_calls == 1);
    CHECK(driver.surfaces_made == 0);
    check_probe_left_clean(driver);
  }
  SUBCASE("after its count") {
    MadeUpDriver driver;
    const ProbeOutcome outcome =
        probe_over(driver, counted(2), failed(VK_ERROR_INITIALIZATION_FAILED, 2));
    CHECK_FALSE(outcome.probed);
    CHECK(outcome.error == "vkEnumeratePhysicalDevices failed: VK_ERROR_INITIALIZATION_FAILED");
    CHECK(outcome.errors_logged == 1);
    CHECK(driver.list_calls == 2);
    CHECK(driver.surfaces_made == 0);
    check_probe_left_clean(driver);
  }
}

TEST_CASE("gfx: a device list that shrank is probed no further than it was written") {
  if (loader_missing() || displays_unreadable()) return;
  MadeUpDriver driver;
  const ProbeOutcome outcome = probe_over(driver, counted(2), listed(chosen_device()));
  // Devices are asked once a surface stands on a display's window, so with no display none is.
  if (outcome.probed && driver.surfaces_made == 0) {
    MESSAGE("skipped: nothing was checked: no display here took the probe's window");
    return;
  }
  CHECK_MESSAGE(outcome.probed, outcome.error);
  CHECK(outcome.errors_logged == 0);
  CHECK(driver.list_calls == 2);
  CHECK(outcome.offers == driver.surfaces_made);
  check_probe_left_clean(driver);
}

TEST_CASE("gfx: a device list that grew still answers the display probe") {
  if (loader_missing() || displays_unreadable()) return;
  MadeUpDriver driver;
  const ProbeOutcome outcome =
      probe_over(driver, counted(1), listed(chosen_device(), VK_INCOMPLETE));
  CHECK_MESSAGE(outcome.probed, outcome.error);
  CHECK(outcome.errors_logged == 0);
  CHECK(driver.list_calls == 2);
  CHECK(outcome.offers == driver.surfaces_made);
  check_probe_left_clean(driver);
}

TEST_CASE("gfx: an instance extension list that fails refuses the display probe") {
  if (loader_missing() || displays_unreadable()) return;
  for (const Fails fails : {Fails::at_count, Fails::after_count}) {
    MadeUpDriver driver;
    driver.instance_extension_list.fails = fails;
    const ProbeOutcome outcome = probe_over(driver, counted(1), listed(chosen_device()));
    REQUIRE(driver.instance_extension_list.calls > 0);
    CHECK(driver.instance_extension_list.calls == calls_when(fails));
    CHECK_FALSE(outcome.probed);
    CHECK(outcome.error ==
          "vkEnumerateInstanceExtensionProperties failed: VK_ERROR_OUT_OF_HOST_MEMORY");
    CHECK(outcome.errors_logged == 1);
    CHECK(driver.instances_made == 0);
    CHECK(driver.instances_destroyed == 0);
    CHECK(driver.list_calls == 0);
  }
}

TEST_CASE("gfx: a list of a device's offers that fails is probed as none") {
  if (loader_missing() || displays_unreadable()) return;
  {
    MadeUpDriver driver;
    driver.presents = true;
    driver.device_extension = "VK_EXT_hdr_metadata";
    const ProbeOutcome outcome = probe_over(driver, counted(1), listed(chosen_device()));
    REQUIRE_MESSAGE(outcome.probed, outcome.error);
    if (driver.surfaces_made == 0) {
      MESSAGE("skipped: nothing was checked: no display here took the probe's window");
      return;
    }
    REQUIRE(outcome.offers == driver.surfaces_made);
    REQUIRE(outcome.formats == outcome.offers);
    REQUIRE(outcome.modes == outcome.offers);
    REQUIRE(outcome.hdr == outcome.offers);
    CHECK(outcome.unread.lines == 0);
    check_probe_left_clean(driver);
  }
  constexpr std::string_view k_calls[] = {"vkGetPhysicalDeviceSurfaceFormatsKHR",
                                          "vkGetPhysicalDeviceSurfacePresentModesKHR",
                                          "vkEnumerateDeviceExtensionProperties"};
  for (u32 which = 0; which < 3; ++which) {
    for (const Fails fails : {Fails::at_count, Fails::after_count}) {
      CAPTURE(which);
      MadeUpDriver driver;
      driver.presents = true;
      driver.device_extension = "VK_EXT_hdr_metadata";
      Listing& faulty = which == 0   ? driver.surface_format_list
                        : which == 1 ? driver.present_mode_list
                                     : driver.device_extension_list;
      faulty.fails = fails;
      const ProbeOutcome outcome = probe_over(driver, counted(1), listed(chosen_device()));
      REQUIRE(faulty.calls > 0);
      CHECK(faulty.calls == calls_when(fails) * outcome.offers);
      CHECK_MESSAGE(outcome.probed, outcome.error);
      CHECK(outcome.offers == driver.surfaces_made);
      CHECK(outcome.formats == (which == 0 ? 0u : outcome.offers));
      CHECK(outcome.modes == (which == 1 ? 0u : outcome.offers));
      CHECK(outcome.hdr == (which == 2 ? 0u : outcome.offers));
      CHECK(outcome.unread.lines == outcome.offers);
      CHECK(outcome.unread.call == std::string(k_calls[which]));
      CHECK(outcome.errors_logged == 0);
      check_probe_left_clean(driver);
    }
  }
}
#endif
