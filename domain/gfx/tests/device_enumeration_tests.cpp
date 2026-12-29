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

// Any other list of the driver's: how it fails, and how often it was called.
struct Listing {
  Fails fails = Fails::never;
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
  return listing.fails == here ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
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
}

VKAPI_ATTR void VKAPI_CALL memory_properties(VkPhysicalDevice,
                                             VkPhysicalDeviceMemoryProperties* out) {
  *out = VkPhysicalDeviceMemoryProperties{};
}

// Nothing is offered: the caller's structs stay the zeros it made them.
VKAPI_ATTR void VKAPI_CALL features2(VkPhysicalDevice, VkPhysicalDeviceFeatures2*) {}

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

// The warnings that name a call that failed, and the last call named: how a list whose reader has
// no way to refuse says that it was not read.
struct Unread {
  u32 lines = 0;
  std::string call;
};

Unread unread_in(const log::RingSink& ring) {
  Unread unread;
  ring.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.level != log::Level::Warn) return;
    for (const log::Field& field : entry.fields) {
      if (field.key != "call") continue;
      ++unread.lines;
      unread.call = std::string(field.string());
    }
  });
  return unread;
}

struct Outcome {
  bool created = false;
  std::string error;
  u32 errors_logged = 0;
  Unread unread;
};

Outcome create_with(MadeUpDriver& driver, const gfx::DeviceOptions& options) {
  Outcome outcome;
  log::RingSink ring(32);
  log::add_sink(&ring);
  {
    const DriverScope scope(driver);
    gfx::Device device;
    outcome.created = device.create(options, &outcome.error);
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
  u32 calls = 0;
};

ReadScript read_script(const TwoCalls& script) {
  ReadScript read;
  read.entries.push_back(7);  // an older list's, which no outcome may keep
  read.result = gfx::detail::read_list(read.entries, [&](u32* count, u32* entries) {
    ++read.calls;
    if (entries == nullptr) {
      *count = script.count;
      return script.counted;
    }
    for (u32 i = 0; i < script.written && i < *count; ++i)
      entries[i] = i + 1;
    *count = script.left;
    return script.filled;
  });
  return read;
}

// The adapters' report over the made-up driver, and where its one device's extension is said to be:
// in the report's own list, and in the requirements table beside it.
struct Report {
  bool enumerated = false;
  std::string error;
  u32 adapters = 0;
  bool in_report = false;
  bool in_table = false;
  u32 errors_logged = 0;
  Unread unread;
};

Report report_over(MadeUpDriver& driver) {
  driver.answers[0] = counted(1);
  driver.answers[1] = listed(chosen_device());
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
    for (const gfx::DeviceRequirement& row : adapter.requirements) {
      if (row.name == name) report.in_table = row.pass;
    }
  }
  return report;
}

// Every row a device is refused for, met: a creation over the made-up driver then passes the
// requirements table and goes on to list the device's extensions.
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
  }
  SUBCASE("it grew") {
    const ReadScript read = read_script({VK_SUCCESS, 2, 2, 2, VK_INCOMPLETE});
    REQUIRE(read.calls == 2);
    CHECK(read.result == VK_SUCCESS);
    REQUIRE(read.entries.size() == 2);
    CHECK(read.entries[1] == 2);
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
    // The report lists them once for itself and once for the requirements table.
    REQUIRE(driver.device_lists == 2);
    REQUIRE(report.in_report);
    REQUIRE(report.in_table);
    CHECK(report.unread.lines == 0);
  }
  for (const u32 faulty : {1u, 2u}) {
    for (const Fails fails : {Fails::at_count, Fails::after_count}) {
      CAPTURE(faulty);
      MadeUpDriver driver;
      driver.faulty_device_list = faulty;
      driver.device_extension_list.fails = fails;
      const Report report = report_over(driver);
      REQUIRE(driver.device_extension_list.calls > 0);
      CHECK(driver.device_extension_list.calls == calls_when(fails));
      CHECK_MESSAGE(report.enumerated, report.error);
      CHECK(report.adapters == 1);
      CHECK(report.in_report == (faulty != 1));
      CHECK(report.in_table == (faulty != 2));
      CHECK(report.unread.lines == 1);
      CHECK(report.unread.call == "vkEnumerateDeviceExtensionProperties");
      CHECK(report.errors_logged == 0);
      CHECK(driver.unknown_handles == 0);
      CHECK(driver.instances_destroyed == driver.instances_made);
    }
  }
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
    // Two for the adapters' report and one for this device's requirements come first.
    driver.faulty_device_list = 4;
    driver.device_extension_list.fails = fails;
    const Outcome outcome = create_found(driver, options);
    REQUIRE(driver.device_lists == 4);
    REQUIRE(driver.device_extension_list.calls > 0);
    CHECK(driver.device_extension_list.calls == calls_when(fails));
    CHECK(outcome.error == "vkEnumerateDeviceExtensionProperties: VK_ERROR_OUT_OF_HOST_MEMORY");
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
