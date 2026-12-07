// The film's push past its cap on the card (roadmap W260, 2026-12-06;
// docs/subsystems/water_live.md, "Invariants"): the push's fall is capped at one cell's width in
// both the reference and water_step.slang, and no other case of this module puts water on the
// higher side of a face whose bed falls by more than a cell (the lakes' islands that do are dry,
// the lakes' wet faces past a cell are at rest, where the push is zero with or without the cap, and
// the slopes fall by a few centimetres a cell). This case does: a thin film on two plateaus, 10 m
// and 5 m risers inside one 0.25 m face, held to the reference cell by cell in all four forms of
// the step, and its brink's first tick held to the cap's own bound.
//
// Its device opens through gfx::test_device_overrides(), so it runs as the weaker card a test's
// profile names; the step is compute alone and asks for no capability a profile takes away.
#include <domain/gfx/device.h>
#include <domain/gfx/test_profile.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace engine;

namespace {

constexpr f64 k_riser_g = 9.81;
constexpr f64 k_riser_ulp_f32 = 1.0 / 16777216.0;  // 2^-24
constexpr f64 k_riser_tick = 1.0 / 60.0;

}  // namespace

TEST_CASE("water_live: a film over risers taller than a cell runs as the reference does") {
  // 32 x 8 cells of 0.25 m. The bed is 10 m higher west of column 16 and 5 m higher south of row 4,
  // so every face across either line falls by 20 or 40 cells' width; a 1 cm film lies on the two
  // western plateaus, the east dry. The push's fall is capped at one cell (0.25 m), so the brink's
  // first tick from rest gains at most g dt from the push and g dt h / (4 dx) from the dam break's
  // own pressure across the face (1 % here), on a cell that keeps 99 % of its depth: bounded by
  // 1.1 g dt, 0.18 m/s. Uncapped, the push gains g dt dz / dx, 6.5 m/s over the 10 m riser.
  // Against the reference, the device file's argument (water_live_device_tests.cpp): S steps at
  // most S x 2^-23 of the water, and the volume S x 2^-24.
  gfx::Device device;
  std::string error;
  gfx::DeviceOptions device_options;
  device_options.overrides = gfx::test_device_overrides();
  if (!device.create(device_options, &error)) {
    MESSAGE("no Vulkan device: " << error);
    return;
  }

  water_state::Config config;
  config.nx = 32;
  config.ny = 8;
  config.cell_m = 0.25;
  config.gravity = k_riser_g;
  const u32 cells = config.nx * config.ny;
  std::vector<f64> bed(cells), h(cells), zero(cells, 0.0);
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const u32 i = y * config.nx + x;
      bed[i] = (x < 16 ? 10.0 : 0.0) + (y < 4 ? 5.0 : 0.0);
      h[i] = x < 16 ? 0.01 : 0.0;
    }
  }
  const f64 bound = 1.1 * k_riser_g * k_riser_tick;

  for (const water_live::Ops ops : {water_live::Ops::native, water_live::Ops::fixed}) {
    for (const bool stored : {false, true}) {
      CAPTURE(ops == water_live::Ops::fixed);
      CAPTURE(stored);
      water_state::Solver reference(config);
      std::copy(h.begin(), h.end(), reference.depth().begin());
      water_state::Inputs in;
      in.bed_m = bed;

      water_live::DeviceStep step;
      water_live::StepOptions options;
      options.ops = ops;
      options.stored_faces = stored;
      REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
      REQUIRE_MESSAGE(step.set_bed(bed, 0.0, &error), error);
      REQUIRE_MESSAGE(step.write_state(h, zero, zero, &error), error);
      f64 before = 0.0;
      for (u32 i = 0; i < cells; ++i)
        before += static_cast<f64>(static_cast<f32>(h[i]));

      // The first tick: the brink cells' speed on the card and in the reference.
      reference.advance(in, k_riser_tick);
      u64 steps = step.advance(k_riser_tick, &error);
      REQUIRE_MESSAGE(steps > 0, error);
      std::vector<f64> got(cells), hu(cells), hv(cells);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
      f64 card_fastest = 0.0;
      f64 reference_fastest = 0.0;
      for (u32 i = 0; i < cells; ++i) {
        if (got[i] > 0.0)
          card_fastest = std::max(card_fastest, std::hypot(hu[i] / got[i], hv[i] / got[i]));
        reference_fastest = std::max(reference_fastest, reference.speed()[i]);
      }

      // Then to a second, the film over both brinks and down both faces.
      reference.advance(in, 1.0 - k_riser_tick);
      steps += step.advance(1.0 - k_riser_tick, &error);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
      f64 diff = 0.0, norm = 0.0, after = 0.0, least = got[0];
      for (u32 i = 0; i < cells; ++i) {
        diff += std::fabs(got[i] - reference.depth()[i]);
        norm += reference.depth()[i];
        after += got[i];
        least = std::min(least, got[i]);
      }
      const f64 l1 = diff / norm;
      const f64 volume = std::fabs(after - before) / before;
      MESSAGE("risers (" << (ops == water_live::Ops::fixed ? "fixed" : "native")
                         << (stored ? ", stored faces" : "") << "): first tick fastest "
                         << card_fastest << " m/s on the card, " << reference_fastest
                         << " in the reference, bound " << bound << "; after 1 s L1 against the "
                         << "reference " << l1 << ", volume " << volume << " over " << steps
                         << " steps");
      CHECK(card_fastest <= bound);
      CHECK(reference_fastest <= bound);
      CHECK(least >= 0.0);
      CHECK(l1 <= static_cast<f64>(steps) * 2.0 * k_riser_ulp_f32);
      CHECK(volume <= static_cast<f64>(steps) * k_riser_ulp_f32);
    }
  }
}
