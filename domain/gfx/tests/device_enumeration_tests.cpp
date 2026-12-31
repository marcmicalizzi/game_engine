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

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/log/log.h>
#include <domain/gfx/adapter.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display_probe.h>

#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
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

struct MadeUpDriver {
  ListAnswer answers[k_list_calls];
  u32 list_calls = 0;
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

VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo*,
                                               const VkAllocationCallbacks*, VkInstance* out) {
  ++g_driver->instances_made;
  *out = made_up_instance();
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance, const VkAllocationCallbacks*) {
  ++g_driver->instances_destroyed;
}

// The two the display probe asks for. A device's creation enables neither: no case here brings it
// surface extensions.
VKAPI_ATTR VkResult VKAPI_CALL instance_extensions(const char*, u32* count,
                                                   VkExtensionProperties* out) {
  constexpr u32 k_offered = 2;
  constexpr std::string_view k_names[k_offered] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
  if (out != nullptr) {
    for (u32 i = 0; i < k_offered && i < *count; ++i) {
      out[i] = VkExtensionProperties{};
      std::memcpy(out[i].extensionName, k_names[i].data(), k_names[i].size());
    }
  }
  *count = k_offered;
  return VK_SUCCESS;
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
                                                 VkExtensionProperties*) {
  *count = 0;
  return VK_SUCCESS;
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

// Never reached while the requirements refuse the made-up device; counted, so that a table that
// came to accept it is a red case and not a call through a null pointer.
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

// No family presents, so the probe asks a device for nothing past this.
VKAPI_ATTR VkResult VKAPI_CALL surface_support(VkPhysicalDevice, u32, VkSurfaceKHR, VkBool32* out) {
  *out = VK_FALSE;
  return VK_SUCCESS;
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
        instance_extensions_(vkEnumerateInstanceExtensionProperties) {
    g_driver = &driver;
    vkGetInstanceProcAddr = &entry_point;
    vkCreateInstance = &create_instance;
    vkEnumerateInstanceExtensionProperties = &instance_extensions;
  }
  ~DriverScope() {
    vkGetInstanceProcAddr = entry_point_;
    vkCreateInstance = create_instance_;
    vkEnumerateInstanceExtensionProperties = instance_extensions_;
    g_driver = nullptr;
  }
  DriverScope(const DriverScope&) = delete;
  DriverScope& operator=(const DriverScope&) = delete;

 private:
  PFN_vkGetInstanceProcAddr entry_point_;
  PFN_vkCreateInstance create_instance_;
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

struct Outcome {
  bool created = false;
  std::string error;
  u32 errors_logged = 0;
};

// One creation over the made-up driver, whose first two answers are always the one device: what is
// under test is the second pair.
Outcome create_over(MadeUpDriver& driver, const ListAnswer& count, const ListAnswer& list) {
  driver.answers[0] = counted(1);
  driver.answers[1] = listed(chosen_device());
  driver.answers[2] = count;
  driver.answers[3] = list;
  Outcome outcome;
  log::RingSink ring(32);
  log::add_sink(&ring);
  {
    const DriverScope scope(driver);
    gfx::DeviceOptions options;
    options.debug_messenger = false;
    gfx::Device device;
    outcome.created = device.create(options, &outcome.error);
  }
  log::remove_sink(&ring);
  outcome.errors_logged = errors_in(ring);
  return outcome;
}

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
  u32 offers = 0;  // devices reported, over every output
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
  for (const gfx::DisplayOutput& output : outputs)
    outcome.offers += static_cast<u32>(output.surfaces.size());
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
#endif
