#pragma once

// The one way this module's device cases open their device (roadmap T281 and W295): as a test's
// device profile asks (domain/gfx/test_profile.h), so `ENGINE_GFX_TEST_DEVICE=titanxp` runs them as
// the TITAN Xp would. Until 2026-12-06 each file opened its own `gfx::DeviceOptions{}`, and a run
// "as the TITAN Xp" opened the card as it is: all 24 devices of the module's device part with mesh
// shaders and ray queries. A machine with no device skips the case; a profile that yields no device
// fails it, as the renderer's and gfx's cases do; and the device that opens is held to lack every
// row the profile removes, so a helper that drops the profile fails on that tier instead of passing
// as the card it is. Where no profile is set the check asserts nothing: only a run that sets one
// holds it, and the merge's weaker-card leg runs this module's device part as that card (since
// batch 87: `tools/lib/Gate.psm1`'s weaker-card set).
// (Named for the module: the affected selection finds a test header by its bare name, and the
// renderer's tests have a `test_device.h` of their own.)

#include <domain/gfx/device.h>
#include <domain/gfx/test_profile.h>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

namespace engine::water_live_test {

inline bool open_device(gfx::Device& device) {
  gfx::DeviceOptions options;
  options.overrides = gfx::test_device_overrides();
  std::string error;
  if (!device.create(options, &error)) {
    if (!options.overrides.empty()) {
      FAIL_CHECK("the test's device profile asked for a device and got none: " << error);
      return false;
    }
    MESSAGE("no Vulkan device: " << error);
    return false;
  }
  for (const std::string& absent : gfx::test_device_overrides().absent) {
    for (const gfx::DeviceRequirement& row : device.requirements()) {
      if (std::string_view(row.name) != absent) continue;
      CHECK_MESSAGE(!row.pass,
                    "the device opened with " << absent << ", which the test's profile removes");
    }
  }
  return true;
}

}  // namespace engine::water_live_test
