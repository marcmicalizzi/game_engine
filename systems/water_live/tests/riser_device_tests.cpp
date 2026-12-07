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
constexpr f64 k_riser_datum = 7.5;  // the card holds the bed less this, 7.5 m at most either way

}  // namespace

TEST_CASE("water_live: a film over risers taller than a cell runs as the reference does") {
  // 32 x 8 cells of 0.25 m. The bed is 10 m higher west of column 16 and 5 m higher south of row 4,
  // so every face across either line falls by 20 or 40 cells' width; a 1 cm film lies on the two
  // western plateaus, the east dry. The push's fall is capped at one cell (0.25 m), so a brink's
  // first tick from rest gains, along each falling face's axis, at most g dt from the push and
  // g dt h / (4 dx) from the dam break's own pressure across the face (1 % here), on a cell that
  // keeps 99 % of its depth: each axis's speed bounded by 1.1 g dt, 0.18 m/s (the plateau's corner
  // falls both ways, so its speed is up to sqrt(2) times that). Uncapped, the push gains
  // g dt dz / dx, 6.5 m/s over the 10 m riser. The fastest is taken over every cell, and a foot
  // cell wetted in the same step reads sqrt(g h) / 2 along its axis, about 0.157 m/s, whatever the
  // cap does: 87 % of the bound, so the bound is not to be tightened under that.
  // Against the reference, the device file's argument (water_live_device_tests.cpp) with one
  // change: the card forms each face's surface h + z in single precision, so its rounding is an
  // ulp of the bed's height above the datum, up to 7.5 m here, not of a 1 cm film's depth. So a
  // step moves each wet cell's depth from the reference's by up to 2^-23 z_max, and after S steps
  // the L1 against the reference is at most S x N_wet x 2^-23 x z_max over the water; the volume
  // S x 2^-24 as the device file holds it (the update's rounding of each cell's own depth).
  gfx::Device device;
  std::string error;
  gfx::DeviceOptions device_options;
  device_options.overrides = gfx::test_device_overrides();
  if (!device.create(device_options, &error)) {
    // A profile that yields no device fails the case rather than passing it with nothing run.
    if (!device_options.overrides.empty())
      FAIL_CHECK("the test's device profile asked for a device and got none: " << error);
    else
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
      const std::string form = std::string(ops == water_live::Ops::fixed ? "fixed" : "native") +
                               (stored ? ", stored faces" : "");
      CAPTURE(form);
      water_state::Solver reference(config);
      std::copy(h.begin(), h.end(), reference.depth().begin());
      water_state::Inputs in;
      in.bed_m = bed;

      water_live::DeviceStep step;
      water_live::StepOptions options;
      options.ops = ops;
      options.stored_faces = stored;
      REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
      REQUIRE_MESSAGE(step.set_bed(bed, k_riser_datum, &error), error);
      REQUIRE_MESSAGE(step.write_state(h, zero, zero, &error), error);
      f64 before = 0.0;
      for (u32 i = 0; i < cells; ++i)
        before += static_cast<f64>(static_cast<f32>(h[i]));

      // The first tick: the fastest speed along each axis on the card and in the reference.
      reference.advance(in, k_riser_tick);
      u64 steps = step.advance(k_riser_tick, &error);
      REQUIRE_MESSAGE(steps > 0, error);
      std::vector<f64> got(cells), hu(cells), hv(cells);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
      f64 card_fastest = 0.0;
      f64 reference_fastest = 0.0;
      for (u32 i = 0; i < cells; ++i) {
        if (got[i] > 0.0) {
          card_fastest = std::max(card_fastest, std::fabs(hu[i] / got[i]));
          card_fastest = std::max(card_fastest, std::fabs(hv[i] / got[i]));
        }
        const f64 depth = reference.depth()[i];
        if (depth > 0.0) {
          reference_fastest =
              std::max(reference_fastest, std::fabs(reference.momentum_x()[i] / depth));
          reference_fastest =
              std::max(reference_fastest, std::fabs(reference.momentum_y()[i] / depth));
        }
      }

      // Then to a second, the film over both brinks and down both faces.
      reference.advance(in, 1.0 - k_riser_tick);
      steps += step.advance(1.0 - k_riser_tick, &error);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
      f64 diff = 0.0, norm = 0.0, after = 0.0, least = got[0];
      u32 wet = 0;
      for (u32 i = 0; i < cells; ++i) {
        diff += std::fabs(got[i] - reference.depth()[i]);
        norm += reference.depth()[i];
        after += got[i];
        least = std::min(least, got[i]);
        if (got[i] > 0.0 || reference.depth()[i] > 0.0) ++wet;
      }
      const f64 l1 = diff / norm;
      const f64 l1_bound = static_cast<f64>(steps) * static_cast<f64>(wet) * 2.0 * k_riser_ulp_f32 *
                           k_riser_datum / norm;
      const f64 volume = std::fabs(after - before) / before;
      MESSAGE("risers (" << form << "): first tick fastest along an axis " << card_fastest
                         << " m/s on the card, " << reference_fastest << " in the reference, bound "
                         << bound << "; after 1 s L1 against the reference " << l1 << " (bound "
                         << l1_bound << ", " << wet << " wet cells), volume " << volume << " over "
                         << steps << " steps");
      CHECK(card_fastest <= bound);
      CHECK(reference_fastest <= bound);
      CHECK(least >= 0.0);
      CHECK(l1 <= l1_bound);
      CHECK(volume <= static_cast<f64>(steps) * k_riser_ulp_f32);
    }
  }
}
