#pragma once

// The way a test outside gfx, the renderer and the water opens its device (roadmap T317;
// docs/ci/test-device-profile.md): as the run's device profile asks (`ENGINE_GFX_TEST_DEVICE`,
// domain/gfx/test_profile.h), so a run as the weaker card tests the weaker card. gfx's tests open
// theirs through raster_path.h, and the renderer's and the water's through the renderer's
// test_device.h, which say the same thing. `tools/lint.ps1` (`test-device-profile`) reports a test
// that makes options of its own.
//
// A machine with no device answers false, and the case skips with `error` for its message; a
// profile that yields no device fails the case, since a run that asked for the weaker card and got
// nothing must not come back green; and the device that opens is held to lack every row the profile
// removes. With no profile set the device is the card as it is and the last check asserts nothing.
//
// Only a test whose target links gfx includes this: the directory is on every test's include path.

#include <domain/gfx/device.h>
#include <domain/gfx/test_profile.h>

#include <doctest/doctest.h>

#include <string>
#include <string_view>

namespace engine::test {

inline bool open_device(gfx::Device& device, std::string& error) {
  gfx::DeviceOptions options;
  options.overrides = gfx::test_device_overrides();
  if (!device.create(options, &error)) {
    if (!options.overrides.empty()) {
      FAIL_CHECK("the test's device profile asked for a device and got none: " << error);
    }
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

}  // namespace engine::test
