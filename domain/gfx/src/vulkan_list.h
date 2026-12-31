#pragma once

// One of Vulkan's lists, read whole (roadmap T529; docs/subsystems/gfx.md, "Every list of Vulkan's
// is read by one rule"). Internal to gfx. A list is a pair of calls, one for the count and one for
// the entries, and each has a result. An entry the second call did not write is a zero that looks
// like an answer: a null image, the undefined format, the present mode "immediate". So nothing the
// driver did not write leaves here. `tests/device_enumeration_tests.cpp` holds it with no device.

#include <core/base/types.h>
#include <core/containers/vector.h>
#include <domain/gfx/backend/vulkan/vulkan.h>

namespace engine::gfx::detail {

// Fills `out` through `call(u32* count, T* entries)`, the Vulkan call with its other arguments
// bound. VK_SUCCESS, with the entries the driver wrote, or the result of the call that failed, with
// `out` empty. VK_INCOMPLETE from the second call is a success: the list grew between the two, and
// what was written is good. `cut`, where a caller gives one, says whether that happened, for a list
// whose missing entry is worth a line in the log (roadmap T543). A caller to whom a part of the
// list is no answer keeps the call's own result and count, as the swapchain does for its images. A
// count of zero is a success with no second call. It logs nothing: the caller knows whether a
// failure is a refusal.
template <class T, class Call>
VkResult read_list(Vector<T>& out, const Call& call, bool* cut = nullptr) {
  out.clear();
  if (cut != nullptr) *cut = false;
  u32 count = 0;
  const VkResult counted = call(&count, nullptr);
  if (counted != VK_SUCCESS || count == 0) return counted;
  out.resize(count);
  const VkResult filled = call(&count, out.data());
  if (filled != VK_SUCCESS && filled != VK_INCOMPLETE) {
    out.clear();
    return filled;
  }
  if (count < out.size()) out.resize(count);
  if (cut != nullptr) *cut = filled == VK_INCOMPLETE;
  return VK_SUCCESS;
}

}  // namespace engine::gfx::detail
