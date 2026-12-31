#include "volk_instance.h"
#include "vulkan_list.h"

#include <core/log/log.h>
#include <domain/gfx/adapter.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/requirements.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string_view>

namespace engine::gfx {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_gfx, "gfx");

constexpr const char* k_extensions[] = {
    "VK_KHR_acceleration_structure",
    "VK_KHR_ray_tracing_pipeline",
    "VK_KHR_ray_query",
    "VK_KHR_ray_tracing_position_fetch",
    "VK_KHR_ray_tracing_maintenance1",
    "VK_EXT_mesh_shader",
    "VK_NV_cluster_acceleration_structure",
    "VK_EXT_opacity_micromap",
    "VK_NV_partitioned_acceleration_structure",
    "VK_EXT_memory_decompression",
    "VK_NV_memory_decompression",
    "VK_EXT_descriptor_buffer",
    "VK_KHR_fragment_shading_rate",
    "VK_EXT_fragment_density_map",
    "VK_KHR_swapchain",
    "VK_EXT_shader_object",
    "VK_NV_cooperative_matrix",
};

std::string version_text(u32 v) {
  return std::to_string(VK_API_VERSION_MAJOR(v)) + "." + std::to_string(VK_API_VERSION_MINOR(v)) +
         "." + std::to_string(VK_API_VERSION_PATCH(v));
}

std::string vendor_text(u32 id) {
  switch (id) {
    case 0x10DE: return "NVIDIA";
    case 0x1002: return "AMD";
    case 0x8086: return "Intel";
    case 0x13B5: return "ARM";
    case 0x5143: return "Qualcomm";
    case 0x106B: return "Apple";
    case 0x10005: return "Mesa";
    default: {
      char buf[16];
      std::snprintf(buf, sizeof(buf), "0x%04X", id);
      return buf;
    }
  }
}

AdapterType adapter_type(VkPhysicalDeviceType t) noexcept {
  switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return AdapterType::IntegratedGpu;
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return AdapterType::DiscreteGpu;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return AdapterType::VirtualGpu;
    case VK_PHYSICAL_DEVICE_TYPE_CPU: return AdapterType::Cpu;
    default: return AdapterType::Other;
  }
}

// volkInitialize loads the loader library once per process.
bool loader_ready(std::string* error) {
  static std::once_flag once;
  static VkResult result = VK_ERROR_INITIALIZATION_FAILED;
  std::call_once(once, [] { result = volkInitialize(); });
  if (result != VK_SUCCESS) {
    if (error != nullptr) {
      *error = "no Vulkan loader library (vulkan-1.dll or libvulkan.so.1); install a GPU driver";
    }
    return false;
  }
  const u32 version = volkGetInstanceVersion();
  if (version < VK_API_VERSION_1_3) {
    if (error != nullptr)
      *error = "Vulkan loader supports only " + version_text(version) + "; 1.3 is required";
    return false;
  }
  return true;
}

void fill_adapter(VkPhysicalDevice device, AdapterInfo& info) {
  VkPhysicalDeviceDriverProperties driver{};
  driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
  VkPhysicalDeviceProperties2 props{};
  props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  props.pNext = &driver;
  vkGetPhysicalDeviceProperties2(device, &props);
  info.name = props.properties.deviceName;
  info.vendor_id = props.properties.vendorID;
  info.vendor = vendor_text(props.properties.vendorID);
  info.device_id = props.properties.deviceID;
  info.type = adapter_type(props.properties.deviceType);
  info.api_version = version_text(props.properties.apiVersion);
  info.driver_name = driver.driverName;
  info.driver_info = driver.driverInfo;

  VkPhysicalDeviceMemoryProperties memory{};
  vkGetPhysicalDeviceMemoryProperties(device, &memory);
  info.device_local_bytes = 0;
  for (u32 i = 0; i < memory.memoryHeapCount; ++i) {
    if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
      info.device_local_bytes += memory.memoryHeaps[i].size;
    }
  }

  // The one reading of them, for this list and for the requirements table below (roadmap T533). An
  // adapter whose extensions could not be listed is still reported, with none of them present, and
  // hides no other: the log says it, and so does a blocking reason of the verdict.
  Vector<VkExtensionProperties> extensions;
  bool extensions_cut = false;
  const VkResult extensions_read = detail::read_list(
      extensions,
      [&](u32* count, VkExtensionProperties* entries) {
        return vkEnumerateDeviceExtensionProperties(device, nullptr, count, entries);
      },
      &extensions_cut);
  if (extensions_read != VK_SUCCESS) {
    ENGINE_LOG_WARN(log_gfx, "an adapter's extensions could not be listed",
                    log::field("call", "vkEnumerateDeviceExtensionProperties"),
                    log::field("adapter", std::string_view(info.name)),
                    log::field("result", result_name(extensions_read)));
  }
  if (extensions_cut) {
    // An answer (roadmap T543), but one that may lack an extension the card has.
    ENGINE_LOG_WARN(log_gfx, "an adapter's extensions were cut short; one it has may be left out",
                    log::field("call", "vkEnumerateDeviceExtensionProperties"),
                    log::field("adapter", std::string_view(info.name)),
                    log::field("result", result_name(VK_INCOMPLETE)),
                    log::field("listed", extensions.size()));
  }
  for (const char* wanted : k_extensions) {
    bool present = false;
    for (const VkExtensionProperties& e : extensions) {
      if (std::strcmp(e.extensionName, wanted) == 0) {
        present = true;
        break;
      }
    }
    info.extensions.insert_or_assign(std::string(wanted), present);
  }

  u32 family_count = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, nullptr);
  Vector<VkQueueFamilyProperties> families(family_count);
  vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families.data());
  info.queue_families.clear();
  for (u32 i = 0; i < family_count; ++i) {
    QueueFamilyInfo q;
    q.index = i;
    q.count = families[i].queueCount;
    q.graphics = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
    q.compute = (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    q.transfer = (families[i].queueFlags & VK_QUEUE_TRANSFER_BIT) != 0;
    info.queue_families.push_back(q);
  }

  // The requirements table, checked against this device (docs/subsystems/gfx.md). This is the
  // same table and the same caps `Device::create()` refuses or accepts a device on, which is the
  // whole point: a report from a machine nobody here owns is the answer creation would have
  // given, and not a second implementation of it that can drift.
  DeviceCaps caps;
  read_device_caps(device, {extensions.data(), extensions.size()}, caps);
  evaluate_requirements(caps, info.requirements);
  std::string_view unlisted;
  if (extensions_read != VK_SUCCESS) unlisted = result_name(extensions_read);
  device_verdict(caps, {info.requirements.data(), info.requirements.size()}, info.verdict,
                 unlisted);
  // Worked out from a list nobody read, every card would be "raster" (roadmap T543).
  info.tier = unlisted.empty() ? hardware_tier(caps) : "unknown";
}

}  // namespace

std::span<const char* const> extensions_of_interest() noexcept {
  return {k_extensions, sizeof(k_extensions) / sizeof(k_extensions[0])};
}

bool vulkan_available(std::string* error) { return loader_ready(error); }

bool enumerate_adapters(Vector<AdapterInfo>& out, std::string* error) {
  out.clear();
  if (!loader_ready(error)) return false;

  VkApplicationInfo app{};
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "game_engine";
  app.pEngineName = "game_engine";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo create{};
  create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  create.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  const VkResult created = vkCreateInstance(&create, nullptr, &instance);
  if (created != VK_SUCCESS) {
    if (error != nullptr) {
      *error = created == VK_ERROR_INCOMPATIBLE_DRIVER
                   ? std::string("no Vulkan 1.3 driver (ICD) is installed behind the loader")
                   : std::string("vkCreateInstance failed: ") + result_name(created);
    }
    return false;
  }
  volkLoadInstanceOnly(instance);

  // A list cut short is an answer here too (roadmap T543), as it is to `Device::create`, which asks
  // this first, and to the display probe. It is said, because the one left out may be the one that
  // would have sorted first, which is the card a creation takes by default.
  Vector<VkPhysicalDevice> devices;
  bool devices_cut = false;
  const VkResult r = detail::read_list(
      devices,
      [&](u32* room, VkPhysicalDevice* entries) {
        return vkEnumeratePhysicalDevices(instance, room, entries);
      },
      &devices_cut);
  if (r != VK_SUCCESS) {
    if (error != nullptr)
      *error = std::string("vkEnumeratePhysicalDevices failed: ") + result_name(r);
    vkDestroyInstance(instance, nullptr);
    detail::reload_device_instance();  // volk_instance.h
    return false;
  }
  if (devices_cut) {
    ENGINE_LOG_WARN(log_gfx, "the list of devices was cut short; one that is there is not reported",
                    log::field("call", "vkEnumeratePhysicalDevices"),
                    log::field("result", result_name(VK_INCOMPLETE)),
                    log::field("listed", devices.size()));
  }
  for (const VkPhysicalDevice device : devices) {
    AdapterInfo info;
    fill_adapter(device, info);
    out.push_back(std::move(info));
  }
  vkDestroyInstance(instance, nullptr);
  detail::reload_device_instance();  // volk_instance.h: a live device keeps its entry points

  std::sort(out.begin(), out.end(), [](const AdapterInfo& a, const AdapterInfo& b) {
    const bool da = a.type == AdapterType::DiscreteGpu;
    const bool db = b.type == AdapterType::DiscreteGpu;
    if (da != db) return da;
    return a.device_local_bytes > b.device_local_bytes;
  });
  ENGINE_LOG_INFO(
      log_gfx, "enumerated adapters", log::field("count", static_cast<u64>(out.size())),
      log::field("first", out.empty() ? std::string_view{} : std::string_view(out[0].name)),
      log::field("tier", out.empty() ? std::string_view{} : std::string_view(out[0].tier)));
  return true;
}

std::string describe_adapters(std::span<const AdapterInfo> adapters) {
  std::string text;
  for (const AdapterInfo& a : adapters) {
    text.append(a.name);
    text.append(" (");
    text.append(a.vendor);
    text.append(", Vulkan ");
    text.append(a.api_version);
    text.append(", driver ");
    text.append(a.driver_name);
    text.push_back(' ');
    text.append(a.driver_info);
    text.append(", ");
    text.append(std::to_string(a.device_local_bytes >> 20));
    text.append(" MB device-local, tier ");
    text.append(a.tier);
    text.append(")\n");
    // The tier says what the card is; the verdict says whether the renderer would run on it,
    // which is the sentence somebody setting up a new machine actually needs.
    if (a.verdict.usable) {
      text.append("  renderer: yes, tier ");
      text.append(a.verdict.tier);
      text.push_back('\n');
      for (const std::string& note : a.verdict.degraded)
        text.append("  - ").append(note).push_back('\n');
    } else {
      text.append("  renderer: no\n");
      for (const std::string& note : a.verdict.blocking)
        text.append("  ! ").append(note).push_back('\n');
    }
  }
  return text;
}

}  // namespace engine::gfx
