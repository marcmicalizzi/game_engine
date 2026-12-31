#include "vulkan_list.h"

#include <core/log/log.h>
#include <core/platform/thread.h>
#include <domain/gfx/backend/vulkan/swapchain.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/device.h>

#include <chrono>

namespace engine::gfx {

ENGINE_LOG_CATEGORY_DEFINE(log_swapchain, "gfx.swapchain");

namespace {

void set_error(std::string* error, const char* what, VkResult result) {
  if (error != nullptr) *error = std::string(what) + " failed: " + result_name(result);
}

// The same with a line in the log, as the lists that refuse a chain have one of their own: the
// caller has the sentence, and may be at a point where nobody prints it (roadmap T542).
void refuse(std::string* error, const char* call, VkResult result) {
  ENGINE_LOG_ERROR(log_swapchain, "swapchain refused: a call for it failed",
                   log::field("call", call), log::field("result", result_name(result)));
  set_error(error, call, result);
}

// The clock time::monotonic_ns() reads (core/time/src/clock.cpp), read here directly because gfx
// does not depend on the time module for one call: display times are handed out on it so a
// caller can subtract them from its own frame timestamps.
i64 steady_ns() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The driver's queue of presents whose display time has not been read yet, and how many one poll
// reads. **The queue is deep because reading it is not free**: on NVIDIA's Windows driver (610.88,
// its DXGI-layered presentation) vkGetPastPresentationTimingEXT blocks until the presentation
// thread's next vblank, about a refresh, whatever the flags ask for — measured at 10.4-11.2 ms a
// call at 82 Hz — so a caller that polled every frame would be paced by the poll. A deep queue lets
// a run be read once, at its end: 16,384 presents is 200 s at 82 Hz. When the queue is full,
// present() stops asking for times rather than fail (timing_dropped() counts those presents).
constexpr u32 k_timing_queue = 16384;
constexpr u32 k_timing_batch = 1024;

bool host_domain(VkTimeDomainKHR domain) noexcept {
  return domain == VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR ||
         domain == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR ||
         domain == VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_KHR;
}

}  // namespace

Swapchain::~Swapchain() { destroy(); }

bool Swapchain::create(const Device& device, const SwapchainDesc& desc, std::string* error) {
  ENGINE_VERIFY(swapchain_ == VK_NULL_HANDLE, "Swapchain::create: already created");
  if (!device.valid() || !device.features().presentation) {
    if (error != nullptr) *error = "Swapchain::create: the device has no VK_KHR_swapchain";
    return false;
  }
  if (desc.surface == VK_NULL_HANDLE) {
    if (error != nullptr) *error = "Swapchain::create: no surface";
    return false;
  }
  const Handles& h = device.handles();
  VkBool32 supported = VK_FALSE;
  const VkResult r = vkGetPhysicalDeviceSurfaceSupportKHR(h.physical, device.graphics_family(),
                                                          desc.surface, &supported);
  if (r != VK_SUCCESS) {
    refuse(error, "vkGetPhysicalDeviceSurfaceSupportKHR", r);
    return false;
  }
  if (supported != VK_TRUE) {
    if (error != nullptr)
      *error = "Swapchain::create: the graphics queue cannot present to this surface";
    return false;
  }
  device_ = &device;
  desc_ = desc;
  // A resize refused after its old chain went leaves an object that may be created again with no
  // `destroy` between, on a device that may have no vkSetHdrMetadataEXT (roadmap T542).
  has_metadata_ = false;
  if (!create_chain(error)) {
    device_ = nullptr;
    return false;
  }
  return true;
}

// What the object says of its chain (format, colour space, mode, extent, ids and timing) is worked
// out beside it and taken once the new chain stands: a refusal before that leaves the old chain
// presenting, and its images are as they were (roadmap T542). `offered_` is the surface's answer
// and not the chain's, so it is taken as it comes.
bool Swapchain::create_chain(std::string* error) {
  const Handles& h = device_->handles();
  VkSurfaceCapabilitiesKHR caps{};
  if (const VkResult r =
          vkGetPhysicalDeviceSurfaceCapabilitiesKHR(h.physical, desc_.surface, &caps);
      r != VK_SUCCESS) {
    refuse(error, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
    return false;
  }

  // Format (SwapchainDesc::color_bits): a UNORM format in the sRGB non-linear colour space, 10 bits
  // a channel where asked for and offered, the preferred 8-bit one otherwise, and the surface's
  // first format only when it offers none of them.
  Vector<VkSurfaceFormatKHR> formats;
  const VkResult formats_read =
      detail::read_list(formats, [&](u32* count, VkSurfaceFormatKHR* entries) {
        return vkGetPhysicalDeviceSurfaceFormatsKHR(h.physical, desc_.surface, count, entries);
      });
  if (formats_read != VK_SUCCESS) {
    ENGINE_LOG_ERROR(log_swapchain, "swapchain refused: the surface's formats could not be listed",
                     log::field("result", result_name(formats_read)));
    set_error(error, "vkGetPhysicalDeviceSurfaceFormatsKHR", formats_read);
    return false;
  }
  if (formats.empty()) {
    if (error != nullptr) *error = "Swapchain: the surface offers no formats";
    return false;
  }
  const auto offered = [&](VkFormat format) -> const VkSurfaceFormatKHR* {
    for (const VkSurfaceFormatKHR& f : formats) {
      if (f.format == format && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) return &f;
    }
    return nullptr;
  };
  offered_.clear();
  for (const VkSurfaceFormatKHR& f : formats)
    offered_.push_back(SurfaceFormat{vk::wrap(f.format), vk::wrap(f.colorSpace)});
  const VkSurfaceFormatKHR* ten = offered(VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  if (ten == nullptr) ten = offered(VK_FORMAT_A2R10G10B10_UNORM_PACK32);
  ten_bit_offered_ = ten != nullptr;
  const PresentFormat request = desc_.present_format;
  const VkSurfaceFormatKHR* pick = nullptr;
  if (request == PresentFormat::Hdr10 || request == PresentFormat::ScRgb) {
    // An HDR format is taken exactly or not at all (E39): HDR10 is a 10-bit packed format in
    // HDR10_ST2084 (A2B10G10R10 first), scRGB the half-float one in EXTENDED_SRGB_LINEAR. Falling
    // back to SDR would draw a PQ picture into an sRGB chain, so a surface without it is refused
    // with what it does offer.
    const bool hdr10 = request == PresentFormat::Hdr10;
    const VkColorSpaceKHR space =
        hdr10 ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
    const auto in_space = [&](VkFormat format) -> const VkSurfaceFormatKHR* {
      for (const VkSurfaceFormatKHR& f : formats) {
        if (f.format == format && f.colorSpace == space) return &f;
      }
      return nullptr;
    };
    pick = hdr10 ? in_space(VK_FORMAT_A2B10G10R10_UNORM_PACK32)
                 : in_space(VK_FORMAT_R16G16B16A16_SFLOAT);
    if (pick == nullptr && hdr10) pick = in_space(VK_FORMAT_A2R10G10B10_UNORM_PACK32);
    if (pick == nullptr) {
      if (error != nullptr) {
        *error = std::string("the surface does not offer ") +
                 (hdr10 ? "A2B10G10R10Unorm or A2R10G10B10Unorm in hdr10_st2084"
                        : "R16G16B16A16Sfloat in extended_srgb_linear") +
                 " (" + present_format_name(request) + "); it offers " +
                 describe_surface_formats(offered_) +
                 (device_->handles().swapchain_colorspace
                      ? ""
                      : ", and the instance has no VK_EXT_swapchain_colorspace to list more");
      }
      return false;
    }
  } else {
    const u32 bits = request == PresentFormat::Sdr8    ? 8u
                     : request == PresentFormat::Sdr10 ? 10u
                                                       : desc_.color_bits;
    pick = bits >= 10 ? ten : nullptr;
    if (pick == nullptr) pick = offered(vk::native(desc_.preferred_format));
    if (pick == nullptr) pick = offered(VK_FORMAT_B8G8R8A8_UNORM);
    if (pick == nullptr) pick = offered(VK_FORMAT_R8G8B8A8_UNORM);
  }
  const VkSurfaceFormatKHR chosen = pick != nullptr ? *pick : formats[0];
  const Format new_format = vk::wrap(chosen.format);
  const VkColorSpaceKHR new_color_space = chosen.colorSpace;

  // Present mode.
  Vector<VkPresentModeKHR> modes;
  const VkResult modes_read = detail::read_list(modes, [&](u32* count, VkPresentModeKHR* entries) {
    return vkGetPhysicalDeviceSurfacePresentModesKHR(h.physical, desc_.surface, count, entries);
  });
  if (modes_read != VK_SUCCESS) {
    ENGINE_LOG_ERROR(log_swapchain,
                     "swapchain refused: the surface's present modes could not be listed",
                     log::field("result", result_name(modes_read)));
    set_error(error, "vkGetPhysicalDeviceSurfacePresentModesKHR", modes_read);
    return false;
  }
  auto offers = [&](VkPresentModeKHR m) {
    for (const VkPresentModeKHR mode : modes) {
      if (mode == m) return true;
    }
    return false;
  };
  VkPresentModeKHR new_mode = VK_PRESENT_MODE_FIFO_KHR;
  if (desc_.present_mode != VK_PRESENT_MODE_MAX_ENUM_KHR) {
    if (offers(desc_.present_mode)) {
      new_mode = desc_.present_mode;
    } else {
      ENGINE_LOG_WARN(log_swapchain, "the surface does not offer the present mode asked for; FIFO",
                      log::field("asked", static_cast<u32>(desc_.present_mode)));
    }
  } else if (!desc_.vsync) {
    if (offers(VK_PRESENT_MODE_MAILBOX_KHR)) {
      new_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    } else if (offers(VK_PRESENT_MODE_IMMEDIATE_KHR)) {
      new_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
  }

  // Present ids, waits and display timing: asked for, enabled on the device, and offered by this
  // surface (VK_KHR_get_surface_capabilities2's query, which the device only enables them with).
  bool with_ids = false;
  bool with_wait = false;
  bool with_timing = false;
  if ((desc_.timing || desc_.present_wait) && h.present_id2) {
    VkPresentTimingSurfaceCapabilitiesEXT timing_caps{};
    timing_caps.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT;
    VkSurfaceCapabilitiesPresentWait2KHR wait_caps{};
    wait_caps.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR;
    wait_caps.pNext = h.present_timing ? &timing_caps : nullptr;
    VkSurfaceCapabilitiesPresentId2KHR id_caps{};
    id_caps.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR;
    id_caps.pNext = &wait_caps;
    VkSurfaceCapabilities2KHR caps2{};
    caps2.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR;
    caps2.pNext = &id_caps;
    VkPhysicalDeviceSurfaceInfo2KHR surface_info{};
    surface_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR;
    surface_info.surface = desc_.surface;
    if (vkGetPhysicalDeviceSurfaceCapabilities2KHR(h.physical, &surface_info, &caps2) ==
        VK_SUCCESS) {
      with_ids = id_caps.presentId2Supported == VK_TRUE;
      with_wait = desc_.present_wait && with_ids && h.present_wait2 &&
                  wait_caps.presentWait2Supported == VK_TRUE;
      with_timing =
          desc_.timing && with_ids && h.present_timing &&
          timing_caps.presentTimingSupported == VK_TRUE &&
          (timing_caps.presentStageQueries & VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT) != 0;
    }
  }

  // Extent: the surface dictates it when it reports a fixed size; otherwise the window's.
  Extent2D new_extent;
  if (caps.currentExtent.width != 0xFFFFFFFFu) {
    new_extent = vk::wrap(caps.currentExtent);
  } else {
    new_extent.width = desc_.width < caps.minImageExtent.width   ? caps.minImageExtent.width
                       : desc_.width > caps.maxImageExtent.width ? caps.maxImageExtent.width
                                                                 : desc_.width;
    new_extent.height = desc_.height < caps.minImageExtent.height   ? caps.minImageExtent.height
                        : desc_.height > caps.maxImageExtent.height ? caps.maxImageExtent.height
                                                                    : desc_.height;
  }
  if (new_extent.width == 0 || new_extent.height == 0) {
    if (error != nullptr) *error = "Swapchain: zero-sized surface";
    return false;
  }

  u32 image_count =
      desc_.min_image_count > caps.minImageCount ? desc_.min_image_count : caps.minImageCount;
  if (caps.maxImageCount != 0 && image_count > caps.maxImageCount) image_count = caps.maxImageCount;

  VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  bool new_transfer_src = false;
  if (desc_.transfer_src && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0) {
    usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    new_transfer_src = true;
  }
  if ((caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0) {
    usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }

  VkSwapchainCreateInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  if (with_ids) info.flags |= VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR;
  if (with_wait) info.flags |= VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
  if (with_timing) info.flags |= VK_SWAPCHAIN_CREATE_PRESENT_TIMING_BIT_EXT;
  info.surface = desc_.surface;
  info.minImageCount = image_count;
  info.imageFormat = vk::native(new_format);
  info.imageColorSpace = new_color_space;
  info.imageExtent = vk::native(new_extent);
  info.imageArrayLayers = 1;
  info.imageUsage = usage;
  info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0
                          ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                          : caps.currentTransform;
  info.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0
                            ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                            : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  info.presentMode = new_mode;
  info.clipped = VK_TRUE;
  info.oldSwapchain = swapchain_;
  VkSwapchainKHR chain = VK_NULL_HANDLE;
  if (const VkResult r = vkCreateSwapchainKHR(h.device, &info, nullptr, &chain); r != VK_SUCCESS) {
    refuse(error, "vkCreateSwapchainKHR", r);
    // The failed call retired the old chain all the same, and the next one may not be handed a
    // retired chain (VUID-VkSwapchainCreateInfoKHR-oldSwapchain-01933).
    destroy_chain();
    return false;
  }
  destroy_chain();  // the old chain (retired through oldSwapchain) and its views/semaphores
  swapchain_ = chain;
  format_ = new_format;
  color_space_ = new_color_space;
  mode_ = new_mode;
  ids_ = with_ids;
  wait_ = with_wait;
  timing_ = with_timing;
  extent_ = new_extent;
  transfer_src_ = new_transfer_src;
  ++chains_;
  chain_first_id_ = present_id_ + 1;
  if (timing_) setup_timing();
  // A recreated chain (a resize) is a new swapchain object, and the metadata was the old one's.
  if (has_metadata_) apply_hdr_metadata();

  // The chain's images (roadmap T529): one the driver did not write would be null, and Vulkan does
  // not define a view of it. Of this list a part is no answer, though `read_list` takes it for one:
  // an acquire may give the index of an image that was left out, and `image` and `view` would be
  // read past their ends. So the call's own result is kept, where VK_INCOMPLETE is a refusal, and
  // the count to hold the list to. The old chain is gone by here, so a refusal leaves none, and
  // `create` forgets the device right after it, so the new one is destroyed here or never.
  Vector<VkImage> raw;
  u32 chain_images = 0;
  VkResult images_read = VK_SUCCESS;
  detail::read_list(raw, [&](u32* room, VkImage* entries) {
    images_read = vkGetSwapchainImagesKHR(h.device, swapchain_, room, entries);
    if (entries == nullptr) chain_images = *room;
    return images_read;
  });
  if (images_read != VK_SUCCESS || raw.empty() || raw.size() < chain_images) {
    ENGINE_LOG_ERROR(log_swapchain, "swapchain refused: its images could not all be listed",
                     log::field("call", "vkGetSwapchainImagesKHR"),
                     log::field("result", result_name(images_read)),
                     log::field("listed", raw.size()), log::field("images", chain_images));
    if (error != nullptr) {
      *error = "Swapchain: vkGetSwapchainImagesKHR listed " + std::to_string(raw.size()) +
               " of the chain's " + std::to_string(chain_images) +
               " images: " + result_name(images_read);
    }
    destroy_chain();
    return false;
  }
  const u32 count = raw.size();
  images_.resize(count);
  views_.resize(count);
  render_finished_.resize(count);
  // A failure below leaves no chain either, and for the same reason (roadmap T532). What was made
  // for the images before it stands in these arrays, the rest of them null, so `destroy_chain`
  // destroys what stands there and then the chain.
  for (u32 i = 0; i < count; ++i) {
    ImageResource& image = images_[i];
    image = ImageResource{};
    image.image = vk::wrap(raw[i]);
    image.format = format_;
    image.width = extent_.width;
    image.height = extent_.height;
    VkImageViewCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = raw[i];
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = vk::native(format_);
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView image_view = VK_NULL_HANDLE;
    if (const VkResult r = vkCreateImageView(h.device, &view, nullptr, &image_view);
        r != VK_SUCCESS) {
      refuse(error, "vkCreateImageView(swapchain)", r);
      destroy_chain();
      return false;
    }
    views_[i] = vk::wrap(image_view);
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkSemaphore finished = VK_NULL_HANDLE;
    if (const VkResult r = vkCreateSemaphore(h.device, &semaphore, nullptr, &finished);
        r != VK_SUCCESS) {
      refuse(error, "vkCreateSemaphore(render finished)", r);
      destroy_chain();
      return false;
    }
    render_finished_[i] = vk::wrap(finished);
  }
  ENGINE_LOG_DEBUG(log_swapchain, "swapchain created", log::field("width", extent_.width),
                   log::field("height", extent_.height), log::field("images", count),
                   log::field("format", static_cast<u32>(format_)),
                   log::field("present_mode", static_cast<u32>(mode_)),
                   log::field("transfer_src", transfer_src_), log::field("present_ids", ids_),
                   log::field("present_wait", wait_), log::field("present_timing", timing_),
                   log::field("time_domain", timing_domain_),
                   log::field("refresh_ns", refresh_ns_));
  return true;
}

// ---- present timing --------------------------------------------------------------------------
//
// The driver reports each present's first-pixel-out time in a time domain of the swapchain's
// choosing: the host's (QueryPerformanceCounter, CLOCK_MONOTONIC), or one local to the swapchain
// or the present stage. A host domain is preferred because it is the clock the frame loop reads;
// either way the ticks are mapped onto steady_ns() by a two-point calibration through
// vkGetCalibratedTimestampsKHR — a tick count read between two clock readings, once at creation,
// again 5 ms later, and again every half second after — since neither the tick rate of
// QueryPerformanceCounter nor a local domain's is anything this module is told.

void Swapchain::setup_timing() noexcept {
  const VkDevice device = device_->handles().device;
  // The deepest queue the driver takes, halving from k_timing_queue.
  timing_queue_ = 0;
  for (u32 size = k_timing_queue; size >= 64; size /= 2) {
    if (vkSetSwapchainPresentTimingQueueSizeEXT(device, swapchain_, size) == VK_SUCCESS) {
      timing_queue_ = size;
      break;
    }
  }
  timing_outstanding_ = 0;
  if (timing_queue_ == 0) {
    timing_ = false;
    return;
  }
  VkSwapchainTimingPropertiesEXT properties{};
  properties.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT;
  u64 counter = 0;
  if (vkGetSwapchainTimingPropertiesEXT(device, swapchain_, &properties, &counter) == VK_SUCCESS) {
    refresh_ns_ = properties.refreshDuration;
    timing_properties_counter_ = counter;
  }
  // The domains the chain can report in: prefer the host's, then the present stage's own.
  VkSwapchainTimeDomainPropertiesEXT domains{};
  domains.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIME_DOMAIN_PROPERTIES_EXT;
  if (vkGetSwapchainTimeDomainPropertiesEXT(device, swapchain_, &domains, nullptr) != VK_SUCCESS ||
      domains.timeDomainCount == 0) {
    timing_ = false;
    return;
  }
  Vector<VkTimeDomainKHR> kinds(domains.timeDomainCount);
  Vector<u64> ids(domains.timeDomainCount);
  domains.pTimeDomains = kinds.data();
  domains.pTimeDomainIds = ids.data();
  if (vkGetSwapchainTimeDomainPropertiesEXT(device, swapchain_, &domains, nullptr) != VK_SUCCESS) {
    timing_ = false;
    return;
  }
  u32 chosen = 0;
  for (u32 i = 0; i < domains.timeDomainCount; ++i) {
    if (host_domain(kinds[i])) {
      chosen = i;
      break;
    }
    if (kinds[i] == VK_TIME_DOMAIN_PRESENT_STAGE_LOCAL_EXT) chosen = i;
  }
  timing_domain_ = static_cast<u32>(kinds[chosen]);
  timing_domain_id_ = ids[chosen];
  if (!calibrate(0)) {
    timing_ = false;
    return;
  }
  platform::sleep_ms(5);
  if (!calibrate(1)) timing_ = false;
  past_.resize(k_timing_batch);
  past_stages_.resize(k_timing_batch);
  const f64 span_ticks = static_cast<f64>(calibration_ticks_[1] - calibration_ticks_[0]);
  ENGINE_LOG_INFO(
      log_swapchain, "present timing", log::field("time_domain", timing_domain_),
      log::field("domains", domains.timeDomainCount), log::field("refresh_ns", refresh_ns_),
      log::field("queue", timing_queue_),
      log::field("ns_per_tick",
                 span_ticks > 0.0
                     ? static_cast<f64>(calibration_ns_[1] - calibration_ns_[0]) / span_ticks
                     : 0.0));
}

bool Swapchain::calibrate(u32 slot) noexcept {
  VkSwapchainCalibratedTimestampInfoEXT local{};
  local.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CALIBRATED_TIMESTAMP_INFO_EXT;
  local.swapchain = swapchain_;
  local.presentStage = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
  local.timeDomainId = timing_domain_id_;
  VkCalibratedTimestampInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
  info.timeDomain = static_cast<VkTimeDomainKHR>(timing_domain_);
  if (!host_domain(info.timeDomain)) info.pNext = &local;
  u64 ticks = 0;
  u64 deviation = 0;
  const i64 before = steady_ns();
  const VkResult r =
      vkGetCalibratedTimestampsKHR(device_->handles().device, 1, &info, &ticks, &deviation);
  const i64 after = steady_ns();
  if (r != VK_SUCCESS) return false;
  calibration_ticks_[slot] = ticks;
  calibration_ns_[slot] = before + (after - before) / 2;
  return true;
}

i64 Swapchain::to_monotonic_ns(u64 ticks) const noexcept {
  const f64 span_ticks = static_cast<f64>(calibration_ticks_[1] - calibration_ticks_[0]);
  const f64 span_ns = static_cast<f64>(calibration_ns_[1] - calibration_ns_[0]);
  const f64 scale = span_ticks > 0.0 ? span_ns / span_ticks : 1.0;
  const f64 from_last = static_cast<f64>(static_cast<i64>(ticks - calibration_ticks_[1])) * scale;
  return calibration_ns_[1] + static_cast<i64>(from_last);
}

u32 Swapchain::poll_timings(PresentTiming* out, u32 capacity) {
  if (!timing_ || swapchain_ == VK_NULL_HANDLE || capacity == 0) return 0;
  const VkDevice device = device_->handles().device;
  // Refine the calibration every half second; the tick rate does not move, so this only shrinks
  // the error the first 5 ms left.
  if (steady_ns() - calibration_ns_[1] > 500'000'000) (void)calibrate(1);
  const u32 n = capacity < past_.size() ? capacity : past_.size();
  for (u32 i = 0; i < n; ++i) {
    past_[i] = VkPastPresentationTimingEXT{};
    past_[i].sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_EXT;
    past_[i].presentStageCount = 1;
    past_[i].pPresentStages = &past_stages_[i];
  }
  VkPastPresentationTimingInfoEXT info{};
  info.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_INFO_EXT;
  info.swapchain = swapchain_;
  VkPastPresentationTimingPropertiesEXT properties{};
  properties.sType = VK_STRUCTURE_TYPE_PAST_PRESENTATION_TIMING_PROPERTIES_EXT;
  properties.presentationTimingCount = n;
  properties.pPresentationTimings = past_.data();
  const VkResult r = vkGetPastPresentationTimingEXT(device, &info, &properties);
  if (r != VK_SUCCESS && r != VK_INCOMPLETE) return 0;
  if (properties.timingPropertiesCounter != timing_properties_counter_) {
    VkSwapchainTimingPropertiesEXT timing{};
    timing.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_TIMING_PROPERTIES_EXT;
    u64 counter = 0;
    if (vkGetSwapchainTimingPropertiesEXT(device, swapchain_, &timing, &counter) == VK_SUCCESS) {
      refresh_ns_ = timing.refreshDuration;
      timing_properties_counter_ = counter;
    }
  }
  u32 written = 0;
  const u32 returned =
      properties.presentationTimingCount < n ? properties.presentationTimingCount : n;
  timing_outstanding_ = timing_outstanding_ > returned ? timing_outstanding_ - returned : 0;
  for (u32 i = 0; i < returned; ++i) {
    const VkPastPresentationTimingEXT& t = past_[i];
    if (t.presentStageCount == 0 || t.pPresentStages[0].time == 0) continue;
    if (static_cast<u32>(t.timeDomain) != timing_domain_) continue;  // another domain: skip it
    out[written].id = t.presentId;
    out[written].shown_ns = to_monotonic_ns(t.pPresentStages[0].time);
    ++written;
  }
  return written;
}

bool Swapchain::wait_for_present(u64 id, u64 timeout_ns) {
  // An id from before the chain was recreated was never presented on this one, and a wait for it
  // would last the whole timeout.
  if (!wait_ || swapchain_ == VK_NULL_HANDLE || id < chain_first_id_ || id > present_id_)
    return false;
  VkPresentWait2InfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR;
  info.presentId = id;
  info.timeout = timeout_ns;
  return vkWaitForPresent2KHR(device_->handles().device, swapchain_, &info) == VK_SUCCESS;
}

void Swapchain::destroy_chain() noexcept {
  if (device_ == nullptr) return;
  const Handles& h = device_->handles();
  for (const ImageViewHandle view : views_) {
    if (view) vkDestroyImageView(h.device, vk::native(view), nullptr);
  }
  for (const SemaphoreHandle semaphore : render_finished_) {
    if (semaphore) vkDestroySemaphore(h.device, vk::native(semaphore), nullptr);
  }
  views_.clear();
  render_finished_.clear();
  images_.clear();
  if (swapchain_ != VK_NULL_HANDLE) {
    vkDestroySwapchainKHR(h.device, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
  }
}

void Swapchain::destroy() noexcept {
  if (device_ == nullptr) return;
  vkDeviceWaitIdle(device_->handles().device);
  destroy_chain();
  device_ = nullptr;
  has_metadata_ = false;
}

bool Swapchain::set_hdr_metadata(const HdrMetadata& metadata) {
  if (swapchain_ == VK_NULL_HANDLE || !device_->handles().hdr_metadata) return false;
  metadata_ = metadata;
  has_metadata_ = true;
  apply_hdr_metadata();
  return true;
}

void Swapchain::apply_hdr_metadata() noexcept {
  VkHdrMetadataEXT m{};
  m.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
  m.displayPrimaryRed = {metadata_.red[0], metadata_.red[1]};
  m.displayPrimaryGreen = {metadata_.green[0], metadata_.green[1]};
  m.displayPrimaryBlue = {metadata_.blue[0], metadata_.blue[1]};
  m.whitePoint = {metadata_.white[0], metadata_.white[1]};
  m.maxLuminance = metadata_.max_luminance;
  m.minLuminance = metadata_.min_luminance;
  m.maxContentLightLevel = metadata_.max_content_light_level;
  m.maxFrameAverageLightLevel = metadata_.max_frame_average_light_level;
  vkSetHdrMetadataEXT(device_->handles().device, 1, &swapchain_, &m);
}

bool Swapchain::resize(u32 width, u32 height, std::string* error) {
  ENGINE_VERIFY(device_ != nullptr, "Swapchain::resize: not created");
  desc_.width = width;
  desc_.height = height;
  if (width == 0 || height == 0) return true;  // minimized: keep the old chain
  vkDeviceWaitIdle(device_->handles().device);
  return create_chain(error);
}

PresentStatus Swapchain::acquire(SemaphoreHandle signal, u32& image_index, u64 timeout_ns) {
  ENGINE_VERIFY(device_ != nullptr, "Swapchain::acquire: not created");
  // No chain is a resize refused after the old one was gone (roadmap T532). It is out of date like
  // any other, so a host that went on resizes again, which makes a chain or says why not.
  if (swapchain_ == VK_NULL_HANDLE || desc_.width == 0 || desc_.height == 0)
    return PresentStatus::OutOfDate;
  const VkResult r = vkAcquireNextImageKHR(device_->handles().device, swapchain_, timeout_ns,
                                           vk::native(signal), VK_NULL_HANDLE, &image_index);
  if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) return PresentStatus::Ok;
  if (r == VK_ERROR_OUT_OF_DATE_KHR) return PresentStatus::OutOfDate;
  // The host's turn (device_lost.h, T212); with no handler this returns and the error stands.
  if (r == VK_ERROR_DEVICE_LOST) device_->report_lost(DeviceLostAt::acquire, 0, 0, 0);
  last_error_ = result_name(r);
  return PresentStatus::Error;
}

PresentStatus Swapchain::present(u32 image_index, SemaphoreHandle wait) {
  ENGINE_VERIFY(swapchain_ != VK_NULL_HANDLE, "Swapchain::present: not created");
  const VkSemaphore wait_semaphore = vk::native(wait);
  VkPresentInfoKHR info{};
  info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
  info.waitSemaphoreCount = wait ? 1 : 0;
  info.pWaitSemaphores = &wait_semaphore;
  info.swapchainCount = 1;
  info.pSwapchains = &swapchain_;
  info.pImageIndices = &image_index;
  // An id on every present when the chain carries them, and a request for the first-pixel-out
  // time when it has present timing, in the domain setup_timing() chose.
  const u64 id = present_id_ + 1;
  VkPresentId2KHR ids{};
  ids.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR;
  ids.swapchainCount = 1;
  ids.pPresentIds = &id;
  VkPresentTimingInfoEXT timing{};
  timing.sType = VK_STRUCTURE_TYPE_PRESENT_TIMING_INFO_EXT;
  timing.timeDomainId = timing_domain_id_;
  timing.presentStageQueries = VK_PRESENT_STAGE_IMAGE_FIRST_PIXEL_OUT_BIT_EXT;
  VkPresentTimingsInfoEXT timings{};
  timings.sType = VK_STRUCTURE_TYPE_PRESENT_TIMINGS_INFO_EXT;
  timings.swapchainCount = 1;
  timings.pTimingInfos = &timing;
  const bool timed = timing_ && timing_outstanding_ < timing_queue_;
  if (ids_) {
    info.pNext = &ids;
    if (timed) ids.pNext = &timings;
  }
  if (timing_) {
    if (timed) {
      ++timing_outstanding_;
    } else {
      ++timing_dropped_;
    }
  }
  VkResult r = vkQueuePresentKHR(device_->handles().graphics_queue, &info);
  if (r == VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT) {
    // The driver's count and ours disagree: present without asking rather than drop the frame.
    ids.pNext = nullptr;
    --timing_outstanding_;
    ++timing_dropped_;
    r = vkQueuePresentKHR(device_->handles().graphics_queue, &info);
  }
  present_id_ = id;
  if (r == VK_SUCCESS) return PresentStatus::Ok;
  if (r == VK_SUBOPTIMAL_KHR) ++suboptimal_;
  if (r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR) return PresentStatus::OutOfDate;
  if (r == VK_ERROR_DEVICE_LOST) device_->report_lost(DeviceLostAt::present, 0, 0, 0);
  last_error_ = result_name(r);
  return PresentStatus::Error;
}

}  // namespace engine::gfx
