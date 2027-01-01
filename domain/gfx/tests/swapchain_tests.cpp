// Presentation end to end: a real window, a surface, a swapchain, frames acquired and
// presented through the frame context and the render graph, a resize, a capture of the
// presented image, and a 10-bit chain where the surface offers one. Skips on machines without a
// display or a Vulkan driver.
//
// Then what a swapchain leaves when it is refused (roadmap T532, T542), on a window nobody sees and
// with the calls a chain is made of failing on purpose. How a result is named needs no device.
#include "raster_path.h"

#include <core/log/log.h>
#include <domain/gfx/backend/vulkan/swapchain.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/bindless.h>
#include <domain/gfx/capture.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/render_graph.h>
#include <foundation/window/backend/vulkan/surface.h>
#include <foundation/window/window.h>

#include <doctest/doctest.h>

#include <string>

using namespace engine;

namespace {

// Which of the calls for a chain does not do what was asked. `surface` is a surface that has no
// size, as a minimized window's does, and that offers nothing the chain on it was made with, so
// that a chain described by it is another in every word. The rest are calls that fail, for a view
// and a semaphore on the second image.
enum class Breaks : u8 { nothing, support, surface, chain, view, semaphore };

// What was made and destroyed since the counts were last cleared.
struct Calls {
  Breaks breaks = Breaks::nothing;
  VkPresentModeKHR other_mode = VK_PRESENT_MODE_FIFO_KHR;  // the one a broken surface offers
  u32 chains_made = 0;
  u32 chains_destroyed = 0;
  u32 views_made = 0;
  u32 views_destroyed = 0;
  u32 semaphores_made = 0;
  u32 semaphores_destroyed = 0;
  u32 metadata_given = 0;
};

// The device's own entry points, which every call below that is not refused goes on to.
struct Driver {
  PFN_vkGetPhysicalDeviceSurfaceSupportKHR surface_support = nullptr;
  PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR surface_capabilities = nullptr;
  PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR surface_capabilities2 = nullptr;
  PFN_vkGetPhysicalDeviceSurfaceFormatsKHR surface_formats = nullptr;
  PFN_vkGetPhysicalDeviceSurfacePresentModesKHR surface_modes = nullptr;
  PFN_vkCreateSwapchainKHR create_chain = nullptr;
  PFN_vkDestroySwapchainKHR destroy_chain = nullptr;
  PFN_vkCreateImageView create_view = nullptr;
  PFN_vkDestroyImageView destroy_view = nullptr;
  PFN_vkCreateSemaphore create_semaphore = nullptr;
  PFN_vkDestroySemaphore destroy_semaphore = nullptr;
  PFN_vkSetHdrMetadataEXT set_metadata = nullptr;
};

Calls* g_calls = nullptr;
Driver g_real;

VKAPI_ATTR VkResult VKAPI_CALL surface_support(VkPhysicalDevice physical, u32 family,
                                               VkSurfaceKHR surface, VkBool32* out) {
  if (g_calls->breaks == Breaks::support) return VK_ERROR_SURFACE_LOST_KHR;
  return g_real.surface_support(physical, family, surface, out);
}

VKAPI_ATTR VkResult VKAPI_CALL surface_capabilities(VkPhysicalDevice physical, VkSurfaceKHR surface,
                                                    VkSurfaceCapabilitiesKHR* out) {
  const VkResult result = g_real.surface_capabilities(physical, surface, out);
  if (g_calls->breaks == Breaks::surface) out->currentExtent = {0, 0};
  return result;
}

// Present ids are what waits and display times stand on, so without them the surface has none.
VKAPI_ATTR VkResult VKAPI_CALL surface_capabilities2(VkPhysicalDevice physical,
                                                     const VkPhysicalDeviceSurfaceInfo2KHR* info,
                                                     VkSurfaceCapabilities2KHR* out) {
  const VkResult result = g_real.surface_capabilities2(physical, info, out);
  if (g_calls->breaks != Breaks::surface) return result;
  auto* next = static_cast<VkBaseOutStructure*>(out->pNext);
  for (; next != nullptr; next = next->pNext) {
    if (next->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR)
      reinterpret_cast<VkSurfaceCapabilitiesPresentId2KHR*>(next)->presentId2Supported = VK_FALSE;
  }
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL surface_formats(VkPhysicalDevice physical, VkSurfaceKHR surface,
                                               u32* count, VkSurfaceFormatKHR* out) {
  const VkResult result = g_real.surface_formats(physical, surface, count, out);
  if (g_calls->breaks != Breaks::surface || out == nullptr) return result;
  for (u32 i = 0; i < *count; ++i)
    out[i] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT};
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL surface_modes(VkPhysicalDevice physical, VkSurfaceKHR surface,
                                             u32* count, VkPresentModeKHR* out) {
  const VkResult result = g_real.surface_modes(physical, surface, count, out);
  if (g_calls->breaks != Breaks::surface || out == nullptr) return result;
  for (u32 i = 0; i < *count; ++i)
    out[i] = g_calls->other_mode;
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL create_chain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                            const VkAllocationCallbacks* allocator,
                                            VkSwapchainKHR* out) {
  if (g_calls->breaks == Breaks::chain) return VK_ERROR_SURFACE_LOST_KHR;
  const VkResult result = g_real.create_chain(device, info, allocator, out);
  if (result == VK_SUCCESS) ++g_calls->chains_made;
  return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_chain(VkDevice device, VkSwapchainKHR chain,
                                         const VkAllocationCallbacks* allocator) {
  ++g_calls->chains_destroyed;
  g_real.destroy_chain(device, chain, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL create_view(VkDevice device, const VkImageViewCreateInfo* info,
                                           const VkAllocationCallbacks* allocator,
                                           VkImageView* out) {
  if (g_calls->breaks == Breaks::view && g_calls->views_made == 1)
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
  const VkResult result = g_real.create_view(device, info, allocator, out);
  if (result == VK_SUCCESS) ++g_calls->views_made;
  return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_view(VkDevice device, VkImageView view,
                                        const VkAllocationCallbacks* allocator) {
  ++g_calls->views_destroyed;
  g_real.destroy_view(device, view, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL create_semaphore(VkDevice device, const VkSemaphoreCreateInfo* info,
                                                const VkAllocationCallbacks* allocator,
                                                VkSemaphore* out) {
  if (g_calls->breaks == Breaks::semaphore && g_calls->semaphores_made == 1)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  const VkResult result = g_real.create_semaphore(device, info, allocator, out);
  if (result == VK_SUCCESS) ++g_calls->semaphores_made;
  return result;
}

VKAPI_ATTR void VKAPI_CALL destroy_semaphore(VkDevice device, VkSemaphore semaphore,
                                             const VkAllocationCallbacks* allocator) {
  ++g_calls->semaphores_destroyed;
  g_real.destroy_semaphore(device, semaphore, allocator);
}

// Counted and not passed on: the chain is an SDR one.
VKAPI_ATTR void VKAPI_CALL set_metadata(VkDevice, u32, const VkSwapchainKHR*,
                                        const VkHdrMetadataEXT*) {
  ++g_calls->metadata_given;
}

// Puts the calls above in front of an open device's. volk's entry points are process-wide pointers,
// which the device filled when it was made (gfx.md, "One live device per process"), so this stands
// inside the device's life and puts them back on every way out of a case.
class CallsScope {
 public:
  explicit CallsScope(Calls& calls) {
    g_calls = &calls;
    g_real.surface_support = vkGetPhysicalDeviceSurfaceSupportKHR;
    g_real.surface_capabilities = vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    g_real.surface_capabilities2 = vkGetPhysicalDeviceSurfaceCapabilities2KHR;
    g_real.surface_formats = vkGetPhysicalDeviceSurfaceFormatsKHR;
    g_real.surface_modes = vkGetPhysicalDeviceSurfacePresentModesKHR;
    g_real.create_chain = vkCreateSwapchainKHR;
    g_real.destroy_chain = vkDestroySwapchainKHR;
    g_real.create_view = vkCreateImageView;
    g_real.destroy_view = vkDestroyImageView;
    g_real.create_semaphore = vkCreateSemaphore;
    g_real.destroy_semaphore = vkDestroySemaphore;
    g_real.set_metadata = vkSetHdrMetadataEXT;
    vkGetPhysicalDeviceSurfaceSupportKHR = &surface_support;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR = &surface_capabilities;
    vkGetPhysicalDeviceSurfaceCapabilities2KHR = &surface_capabilities2;
    vkGetPhysicalDeviceSurfaceFormatsKHR = &surface_formats;
    vkGetPhysicalDeviceSurfacePresentModesKHR = &surface_modes;
    vkCreateSwapchainKHR = &create_chain;
    vkDestroySwapchainKHR = &destroy_chain;
    vkCreateImageView = &create_view;
    vkDestroyImageView = &destroy_view;
    vkCreateSemaphore = &create_semaphore;
    vkDestroySemaphore = &destroy_semaphore;
    vkSetHdrMetadataEXT = &set_metadata;
  }
  ~CallsScope() {
    vkGetPhysicalDeviceSurfaceSupportKHR = g_real.surface_support;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR = g_real.surface_capabilities;
    vkGetPhysicalDeviceSurfaceCapabilities2KHR = g_real.surface_capabilities2;
    vkGetPhysicalDeviceSurfaceFormatsKHR = g_real.surface_formats;
    vkGetPhysicalDeviceSurfacePresentModesKHR = g_real.surface_modes;
    vkCreateSwapchainKHR = g_real.create_chain;
    vkDestroySwapchainKHR = g_real.destroy_chain;
    vkCreateImageView = g_real.create_view;
    vkDestroyImageView = g_real.destroy_view;
    vkCreateSemaphore = g_real.create_semaphore;
    vkDestroySemaphore = g_real.destroy_semaphore;
    vkSetHdrMetadataEXT = g_real.set_metadata;
    g_calls = nullptr;
  }
  CallsScope(const CallsScope&) = delete;
  CallsScope& operator=(const CallsScope&) = delete;
};

// A window that is never shown, a device that presents and the surface between them, taken down in
// their order on every way out of a case. A case's swapchain is declared after it.
struct Presenter {
  window::Window frame;
  gfx::Device device;
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  bool windows = false;  // the window system was started

  Presenter() = default;
  Presenter(const Presenter&) = delete;
  Presenter& operator=(const Presenter&) = delete;
  ~Presenter() {
    if (surface != VK_NULL_HANDLE)
      window::vulkan::destroy_surface(device.handles().instance, surface);
    device.destroy();
    frame.destroy();
    if (windows) window::shutdown();
  }

  // False after a skip.
  bool open() {
    std::string error;
    windows = window::init(&error);
    if (!windows) {
      MESSAGE("skipped: no display: " << error);
      return false;
    }
    const auto extensions = window::vulkan::instance_extensions();
    if (extensions.empty()) {
      MESSAGE("skipped: SDL has no Vulkan support here");
      return false;
    }
    window::WindowDesc window_desc;
    window_desc.title = "engine swapchain refusal test";
    window_desc.width = 160;
    window_desc.height = 120;
    window_desc.hidden = true;
    if (!frame.create(window_desc, &error)) {
      MESSAGE("skipped: cannot create a window here: " << error);
      return false;
    }
    gfx::DeviceOptions options;
    options.instance_extensions = extensions.data();
    options.instance_extension_count = static_cast<u32>(extensions.size());
    if (!gfx_test::open_device(device, options)) return false;
    REQUIRE(device.features().presentation);
    REQUIRE_MESSAGE(
        window::vulkan::create_surface(frame, device.handles().instance, surface, &error), error);
    return true;
  }

  gfx::SwapchainDesc chain_desc() const {
    gfx::SwapchainDesc out;
    out.surface = surface;
    out.width = frame.pixel_width();
    out.height = frame.pixel_height();
    return out;
  }
};

struct Attempt {
  bool made = false;
  std::string error;
  u32 refusals_logged = 0;
};

// One creation or resize, `call(std::string* error)`, and the refusals it left in the log.
template <class Call>
Attempt attempt(const Call& call) {
  Attempt out;
  log::RingSink ring(32);
  log::add_sink(&ring);
  out.made = call(&out.error);
  log::remove_sink(&ring);
  ring.for_each(0, [&](const log::RingSink::Entry& entry) {
    if (entry.level == log::Level::Error && entry.message.starts_with("swapchain refused"))
      ++out.refusals_logged;
  });
  return out;
}

// The sentence of a call told to fail.
std::string sentence_of(Breaks breaks) {
  if (breaks == Breaks::chain) return "vkCreateSwapchainKHR failed: VK_ERROR_SURFACE_LOST_KHR";
  if (breaks == Breaks::view)
    return "vkCreateImageView(swapchain) failed: VK_ERROR_OUT_OF_DEVICE_MEMORY";
  return "vkCreateSemaphore(render finished) failed: VK_ERROR_OUT_OF_HOST_MEMORY";
}

// What a creation or a resize that broke there had made by then: the chain, the first image's view
// and semaphore, and the second image's view where the semaphore is what failed.
void check_made(const Calls& calls) {
  const bool chain = calls.breaks != Breaks::chain;
  CHECK(calls.chains_made == (chain ? 1u : 0u));
  CHECK(calls.views_made == (!chain ? 0u : calls.breaks == Breaks::view ? 1u : 2u));
  CHECK(calls.semaphores_made == (chain ? 1u : 0u));
}

}  // namespace

TEST_CASE("swapchain: a surface's results are said by name") {
  CHECK(std::string(gfx::result_name(VK_ERROR_SURFACE_LOST_KHR)) == "VK_ERROR_SURFACE_LOST_KHR");
  CHECK(std::string(gfx::result_name(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)) ==
        "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR");
  CHECK(std::string(gfx::result_name(VK_SUBOPTIMAL_KHR)) == "VK_SUBOPTIMAL_KHR");
  CHECK(std::string(gfx::result_name(VK_ERROR_OUT_OF_DATE_KHR)) == "VK_ERROR_OUT_OF_DATE_KHR");
}

TEST_CASE("swapchain: acquire, render, present, resize, capture") {
  std::string error;
  if (!window::init(&error)) {
    MESSAGE("skipped: no display: " << error);
    return;
  }
  const auto extensions = window::vulkan::instance_extensions();
  if (extensions.empty()) {
    MESSAGE("skipped: SDL has no Vulkan support here");
    window::shutdown();
    return;
  }
  window::WindowDesc window_desc;
  window_desc.title = "engine swapchain test";
  window_desc.width = 160;
  window_desc.height = 120;
  window::Window window;
  if (!window.create(window_desc, &error)) {
    MESSAGE("skipped: cannot create a window here: " << error);
    window::shutdown();
    return;
  }

  gfx::DeviceOptions options;
  options.instance_extensions = extensions.data();
  options.instance_extension_count = static_cast<u32>(extensions.size());
  gfx::Device device;
  if (!gfx_test::open_device(device, options)) {
    window.destroy();
    window::shutdown();
    return;
  }
  REQUIRE(device.features().presentation);

  VkSurfaceKHR surface = {};
  REQUIRE_MESSAGE(
      window::vulkan::create_surface(window, device.handles().instance, surface, &error), error);

  gfx::SwapchainDesc desc;
  desc.surface = surface;
  desc.width = window.pixel_width();
  desc.height = window.pixel_height();
  desc.vsync = false;
  gfx::Swapchain swapchain;
  REQUIRE_MESSAGE(swapchain.create(device, desc, &error), error);
  CHECK(swapchain.image_count() >= 2);
  CHECK(swapchain.extent().width >= 160);
  CHECK(swapchain.extent().height >= 120);
  CHECK(swapchain.format() != gfx::Format::Undefined);
  // An 8-bit UNORM format in the sRGB non-linear colour space, never `_SRGB`: the picture arrives
  // encoded by the renderer's output encode (display.h).
  CHECK(gfx::display_steps(swapchain.format()) == 255);
  CHECK(swapchain.color_space() == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
  MESSAGE("swapchain: " << swapchain.image_count() << " images, format " << swapchain.format()
                        << ", present mode " << swapchain.present_mode() << ", transfer_src "
                        << swapchain.transfer_src() << ", offers 10 bits "
                        << swapchain.offers_ten_bit());

  // The present recipe (gfx.md, "Frames"): one graph shared by the two slots retires through them,
  // and the swapchain image comes with the view the chain keeps, so a frame makes no view (F34).
  // `frames` is declared first so that it outlives the graph, whose destructor retires into it.
  gfx::FrameContext frames;
  REQUIRE(frames.create(device, 2, &error));
  gfx::RenderGraph graph(device);
  graph.set_frames(&frames);
  u64 graph_views = 0;  // views made while recording a frame: none, the chain's are kept

  // Six frames: clear the acquired image to a frame-dependent color and present it.
  auto render_frame = [&](u32 frame, u32& image_index) {
    const u64 views_before = gfx::image_views_created_on_thread();
    gfx::CommandList commands = frames.begin_frame();
    const gfx::PresentStatus acquired = swapchain.acquire(frames.acquire_semaphore(), image_index);
    if (acquired != gfx::PresentStatus::Ok) {
      frames.end_frame();
      return acquired;
    }
    graph.reset();
    const gfx::RgImage color =
        graph.import_image("swapchain", swapchain.image(image_index), swapchain.view(image_index));
    gfx::ClearColor clear{};
    clear.float32[0] = static_cast<f32>(frame) / 8.0f;
    clear.float32[1] = 0.25f;
    clear.float32[2] = 1.0f - static_cast<f32>(frame) / 8.0f;
    clear.float32[3] = 1.0f;
    graph.add_pass(
        "clear", gfx::PassKind::Raster,
        [&](gfx::PassBuilder& b) { b.color_attachment(color, gfx::LoadOp::Clear, clear); },
        [](gfx::CommandList, gfx::RenderGraph&) {});
    graph.set_final_layout(color, gfx::ImageLayout::Present);
    std::string compile_error;
    REQUIRE_MESSAGE(graph.compile(&compile_error), compile_error);
    graph.execute(commands);
    gfx::FrameContext::PresentSync sync;
    sync.wait = frames.acquire_semaphore();
    sync.signal = swapchain.render_finished(image_index);
    frames.end_frame(sync);
    graph_views += gfx::image_views_created_on_thread() - views_before;
    return swapchain.present(image_index, swapchain.render_finished(image_index));
  };

  u32 presented = 0;
  u32 image_index = 0;
  for (u32 frame = 0; frame < 6; ++frame) {
    window::Event event;
    while (window.poll(event)) {
    }
    const gfx::PresentStatus status = render_frame(frame, image_index);
    if (status == gfx::PresentStatus::OutOfDate) {
      REQUIRE(swapchain.resize(window.pixel_width(), window.pixel_height(), &error));
      continue;
    }
    REQUIRE_MESSAGE(status == gfx::PresentStatus::Ok, std::string(swapchain.last_error()));
    ++presented;
  }
  CHECK(presented >= 4);

  // Resize to a new chain and present once more.
  frames.wait_idle();
  REQUIRE_MESSAGE(swapchain.resize(200, 150, &error), error);
  const gfx::PresentStatus after_resize = render_frame(7, image_index);
  CHECK(after_resize != gfx::PresentStatus::Error);

  // Capture the last presented image when the surface allows reading it back.
  if (after_resize == gfx::PresentStatus::Ok && swapchain.transfer_src()) {
    frames.wait_idle();
    gfx::Capture capture;
    REQUIRE_MESSAGE(gfx::capture_image(device, swapchain.image(image_index),
                                       gfx::ImageLayout::Present, capture, &error),
                    error);
    CHECK(capture.width == swapchain.extent().width);
    Vector<u8> rgba;
    if (gfx::capture_to_rgba8(capture, rgba)) {
      // Frame 7 clears to (7/8, 0.25, 1/8): red-dominant.
      const u8* p = rgba.data() + (capture.width * capture.height / 2) * 4;
      CHECK(p[0] > 200);
      CHECK(p[2] < 60);
    }
  }

  // A 10-bit chain (SwapchainDesc::color_bits; display.h, ADR-0052): where the surface offers one
  // it is A2B10G10R10 or A2R10G10B10 in the sRGB non-linear colour space, a frame presents on it,
  // and a capture of it reads back and reduces to 8 bits; where it offers none, the 8-bit choice.
  frames.wait_idle();
  graph.reset();
  swapchain.destroy();
  gfx::SwapchainDesc ten = desc;
  ten.color_bits = 10;
  REQUIRE_MESSAGE(swapchain.create(device, ten, &error), error);
  CHECK(swapchain.color_space() == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
  MESSAGE("10-bit swapchain: format " << std::string(gfx::format_name(swapchain.format())));
  if (!swapchain.offers_ten_bit()) {
    MESSAGE("the surface offers no 10-bit format; the chain is 8 bits");
    CHECK(gfx::display_bits(swapchain.format()) == 8);
  } else {
    CHECK(gfx::display_steps(swapchain.format()) == 1023);
    gfx::PresentStatus status = render_frame(7, image_index);
    if (status == gfx::PresentStatus::OutOfDate) {
      REQUIRE(swapchain.resize(window.pixel_width(), window.pixel_height(), &error));
      status = render_frame(7, image_index);
    }
    CHECK(status != gfx::PresentStatus::Error);
    if (status == gfx::PresentStatus::Ok && swapchain.transfer_src()) {
      frames.wait_idle();
      gfx::Capture capture;
      REQUIRE_MESSAGE(gfx::capture_image(device, swapchain.image(image_index),
                                         gfx::ImageLayout::Present, capture, &error),
                      error);
      CHECK(capture.bytes_per_pixel == 4);
      Vector<u8> rgba;
      REQUIRE(gfx::capture_to_rgba8(capture, rgba));
      const u8* p = rgba.data() + (capture.width * capture.height / 2) * 4;
      CHECK(p[0] > 200);  // the same red-dominant clear, through the 10-bit store
      CHECK(p[2] < 60);
    }
  }

  MESSAGE("views made while recording the frames: " << graph_views);
  CHECK(graph_views == 0);

  frames.wait_idle();
  graph.reset();
  swapchain.destroy();
  frames.destroy();
  window::vulkan::destroy_surface(device.handles().instance, surface);
  device.destroy();
  window.destroy();
  window::shutdown();
}

TEST_CASE("swapchain: one that fails partway destroys what it made and says so") {
  Presenter presenter;
  if (!presenter.open()) return;
  Calls calls;
  const CallsScope scope(calls);
  gfx::Swapchain swapchain;
  const gfx::SwapchainDesc desc = presenter.chain_desc();
  std::string error;
  REQUIRE_MESSAGE(swapchain.create(presenter.device, desc, &error), error);
  // The calls are counted, and there is a second image for the view and the semaphore that fail.
  REQUIRE(calls.chains_made == 1);
  REQUIRE(calls.views_made == swapchain.image_count());
  REQUIRE(calls.semaphores_made == swapchain.image_count());
  REQUIRE(swapchain.image_count() >= 2);
  swapchain.destroy();
  {
    // The first call of all, which only a creation makes: what failed is said, and not that the
    // queue cannot present, which nobody answered.
    calls = Calls{};
    calls.breaks = Breaks::support;
    const Attempt creation =
        attempt([&](std::string* why) { return swapchain.create(presenter.device, desc, why); });
    CHECK_FALSE(creation.made);
    CHECK(creation.error ==
          "vkGetPhysicalDeviceSurfaceSupportKHR failed: VK_ERROR_SURFACE_LOST_KHR");
    CHECK(creation.refusals_logged == 1);
    CHECK(calls.chains_made == 0);
    REQUIRE_FALSE(swapchain.valid());
  }
  for (const Breaks breaks : {Breaks::chain, Breaks::view, Breaks::semaphore}) {
    CAPTURE(sentence_of(breaks));
    calls = Calls{};
    calls.breaks = breaks;
    const Attempt creation =
        attempt([&](std::string* why) { return swapchain.create(presenter.device, desc, why); });
    CHECK_FALSE(creation.made);
    CHECK(creation.error == sentence_of(breaks));
    CHECK(creation.refusals_logged == 1);
    check_made(calls);
    CHECK(calls.chains_destroyed == calls.chains_made);
    CHECK(calls.views_destroyed == calls.views_made);
    CHECK(calls.semaphores_destroyed == calls.semaphores_made);
    // The next `create` stops the process over a chain that was left.
    REQUIRE_FALSE(swapchain.valid());

    calls = Calls{};
    REQUIRE_MESSAGE(swapchain.create(presenter.device, desc, &error), error);
    const u32 images = swapchain.image_count();
    calls = Calls{};
    calls.breaks = breaks;
    const Attempt resize =
        attempt([&](std::string* why) { return swapchain.resize(desc.width, desc.height, why); });
    CHECK_FALSE(resize.made);
    CHECK(resize.error == sentence_of(breaks));
    CHECK(resize.refusals_logged == 1);
    check_made(calls);
    // The old chain's besides.
    CHECK(calls.chains_destroyed == calls.chains_made + 1);
    CHECK(calls.views_destroyed == calls.views_made + images);
    CHECK(calls.semaphores_destroyed == calls.semaphores_made + images);
    REQUIRE_FALSE(swapchain.valid());
    u32 index = 0;
    CHECK(swapchain.acquire(gfx::SemaphoreHandle{}, index) == gfx::PresentStatus::OutOfDate);

    calls.breaks = Breaks::nothing;
    REQUIRE_MESSAGE(swapchain.resize(desc.width, desc.height, &error), error);
    CHECK(swapchain.valid());
    swapchain.destroy();
  }
}

// A window minimized between its event and the resize: the surface has no size, no chain is asked
// for, and the old one is still the one a host acquires from.
TEST_CASE("swapchain: a resize refused before it asks for a chain leaves the old one as it was") {
  Presenter presenter;
  if (!presenter.open()) return;
  Calls calls;
  const CallsScope scope(calls);
  gfx::Swapchain swapchain;
  gfx::SwapchainDesc desc = presenter.chain_desc();
  // Whichever mode the surface offers, rather than FIFO whatever it offers; and waits and display
  // times where the device has them.
  desc.vsync = false;
  desc.present_wait = true;
  desc.timing = true;
  std::string error;
  REQUIRE_MESSAGE(swapchain.create(presenter.device, desc, &error), error);
  const gfx::Extent2D extent = swapchain.extent();
  const gfx::Format format = swapchain.format();
  const VkColorSpaceKHR color_space = swapchain.color_space();
  const VkPresentModeKHR mode = swapchain.present_mode();
  const bool waits = swapchain.present_wait();
  const bool times = swapchain.present_timing();
  const VkSwapchainKHR chain = swapchain.handle();
  const u32 images = swapchain.image_count();
  REQUIRE(images > 0);
  // Nothing the broken surface offers is the chain's already, or its check below could not fail.
  REQUIRE(extent.width > 0);
  REQUIRE(extent.height > 0);
  REQUIRE(format != gfx::Format::R16G16B16A16Sfloat);
  REQUIRE(color_space != VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
  if (!waits) MESSAGE("not checked: this chain has no present waits to lose");
  if (!times) MESSAGE("not checked: this chain has no display times to lose");

  calls = Calls{};
  calls.breaks = Breaks::surface;
  calls.other_mode =
      mode == VK_PRESENT_MODE_FIFO_KHR ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
  const Attempt resize =
      attempt([&](std::string* why) { return swapchain.resize(desc.width, desc.height, why); });
  REQUIRE_FALSE(resize.made);
  CHECK(resize.error == "Swapchain: zero-sized surface");
  REQUIRE(calls.chains_destroyed == 0);
  REQUIRE(swapchain.valid());
  // The chain a host goes on presenting is the same one, with its images, views and semaphores.
  CHECK((swapchain.handle() == chain));
  CHECK(swapchain.image_count() == images);
  CHECK(calls.views_destroyed == 0);
  CHECK(calls.semaphores_destroyed == 0);
  CHECK(swapchain.extent().width == extent.width);
  CHECK(swapchain.extent().height == extent.height);
  CHECK(swapchain.format() == format);
  CHECK(swapchain.color_space() == color_space);
  CHECK(swapchain.present_mode() == mode);
  CHECK(swapchain.present_wait() == waits);
  CHECK(swapchain.present_timing() == times);
  // The surface was asked and its answer kept: what it offers now is not what the chain is.
  REQUIRE(swapchain.offered().size() > 0);
  CHECK(swapchain.offered()[0].format == gfx::Format::R16G16B16A16Sfloat);

  calls.breaks = Breaks::nothing;
  REQUIRE_MESSAGE(swapchain.resize(desc.width, desc.height, &error), error);
  CHECK(swapchain.extent().width == extent.width);
}

// Metadata is kept for the chain a resize makes, over a refusal too, and not for one that `create`
// makes on the same object: that may be another device's, with no entry point to give it through.
TEST_CASE("swapchain: HDR metadata outlives a refused resize and not a new creation") {
  Presenter presenter;
  if (!presenter.open()) return;
  Calls calls;
  const CallsScope scope(calls);
  gfx::Swapchain swapchain;
  const gfx::SwapchainDesc desc = presenter.chain_desc();
  std::string error;
  REQUIRE_MESSAGE(swapchain.create(presenter.device, desc, &error), error);
  if (!swapchain.hdr_metadata_supported()) {
    MESSAGE("skipped: the device has no VK_EXT_hdr_metadata");
    return;
  }
  REQUIRE(swapchain.set_hdr_metadata(gfx::HdrMetadata{}));
  REQUIRE(calls.metadata_given == 1);

  const auto refuse_resize = [&] {
    calls = Calls{};
    calls.breaks = Breaks::view;
    const bool made = swapchain.resize(desc.width, desc.height, &error);
    calls = Calls{};
    return !made && !swapchain.valid();
  };
  REQUIRE(refuse_resize());
  REQUIRE_MESSAGE(swapchain.resize(desc.width, desc.height, &error), error);
  CHECK(calls.metadata_given == 1);

  REQUIRE(refuse_resize());
  REQUIRE_MESSAGE(swapchain.create(presenter.device, desc, &error), error);
  CHECK(calls.metadata_given == 0);
}
