#pragma once

// `ENGINE_GFX_TEST_DEVICE` for the renderer's cases that honour it (roadmap T153): the device a
// case opens lacks what the profile removes, through `DeviceOptions::overrides`, so a card with
// mesh shaders runs the case as the TITAN Xp would. The profiles are `gfx`'s
// (`domain/gfx/test_profile.h`; gfx's own tests/raster_path.h names the Vulkan backend, which a
// renderer test cannot include): `baseline` removes `VK_EXT_mesh_shader`, `titanxp` the TITAN Xp's
// absences, anything else is a comma-separated list of requirement rows. A forced profile that
// yields no device fails the case, not skips it, and `device_options()` sees to that itself
// (docs/subsystems/renderer.md, "Running a case as a weaker card").

#include <domain/gfx/device.h>
#include <domain/gfx/test_profile.h>
#include <systems/renderer/accumulation_off.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <string>

namespace engine::renderer_test {

// The value of ENGINE_GFX_TEST_DEVICE, read once; empty for the GPU as it is.
inline const std::string& device_profile() {
  static const std::string profile = test::detail::environment("ENGINE_GFX_TEST_DEVICE");
  return profile;
}

namespace detail {

// The options profile `profile` names: its absences, or none. The table is gfx's
// (`gfx::test_profile_overrides`), the one a host started by a test reads too.
inline gfx::DeviceOptions options_of(const std::string& profile) {
  gfx::DeviceOptions options;
  options.overrides = gfx::test_profile_overrides(profile);
  return options;
}

// Why the forced profile yields no device, tried once, the first time a case asks; empty when it
// yields one or none is forced.
inline const std::string& profile_failure() {
  static const std::string failure = [] {
    const std::string& profile = device_profile();
    if (profile.empty()) return std::string();
    gfx::Device probe;
    std::string why;
    if (!probe.create(options_of(profile), &why))
      return why.empty() ? std::string("no reason") : why;
    probe.destroy();
    return std::string();
  }();
  return failure;
}

}  // namespace detail

// The options a case's device is created with: the profile's absences, or none. **A forced profile
// that yields no device fails every case that asks** (review B6 of batch 67): the callers turn a
// device that will not open into a skip, as they must on a machine with no GPU, and on the gate's
// `titanxp` leg that turned a misspelt profile (a row `apply_overrides` refuses) or one the driver
// rejects into a green leg with nothing run. So the profile is tried once, and after a failed try
// each case that asks is failed here, whatever its caller does next.
inline gfx::DeviceOptions device_options() {
  if (!detail::profile_failure().empty()) {
    FAIL_CHECK("ENGINE_GFX_TEST_DEVICE=" << device_profile()
                                         << " yields no device: " << detail::profile_failure());
  }
  return detail::options_of(device_profile());
}

// For `SceneRenderer::Desc::accumulation_budget` in a case about anything but the budget (roadmap
// R495): a device that reports none, so the accumulation is tried. Without it, whether such a case
// accumulates hangs on what else holds the card's memory that minute.
inline renderer::AccumulationBudgetSource unstated_budget() noexcept {
  renderer::AccumulationBudgetSource source;
  source.ask = [](void*, const gfx::Device&, gfx::MemoryBudget&) { return false; };
  return source;
}

}  // namespace engine::renderer_test
