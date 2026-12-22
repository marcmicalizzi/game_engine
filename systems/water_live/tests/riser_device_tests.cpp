// The film's push past its cap on the card (roadmap W260, 2026-12-06;
// docs/subsystems/water_live.md, "Invariants"): the push's fall is capped, by default at a cell's
// width, in the reference and in water_step.slang, and no other file here puts water on the
// higher side of a face whose bed falls by more than a cell (the lakes' islands that do are dry,
// the lakes' wet faces past a cell are at rest, where the push is zero with or without the cap, and
// the slopes fall by a few centimetres a cell). This case does: a thin film on two plateaus, 10 m
// and 5 m risers inside one 0.25 m face, held to the reference cell by cell in all four forms of
// the step, and its brink's first tick held to the cap's own bound.
//
// Its device opens through the module's one helper (water_live_test_device.h, W295), so it runs as
// the weaker card a test's profile names and is held to lack what that profile removes; the step is
// compute alone and asks for no capability a profile takes away.
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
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
  if (!water_live_test::open_device(device)) return;
  std::string error;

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

TEST_CASE("water_live: a push capped at 30 degrees or not at all runs as the reference does") {
  // W309: the cap is a uniform of the card's step, and the first case holds only its default. The
  // same film over the same risers with the cap at tan 30 degrees of a cell and with none.
  // The first tick is one step (the film's stable step is 0.18 s) and tells the caps apart: a film
  // at rest at a riser of n cells' width gains g dt min(cap, n) from the push along the face's axis
  // and at most g dt h / (4 dx) from the dam break's pressure (the first case's argument, 1 % of
  // g dt), so each axis's fastest lies between 0.9 and 1.1 of g dt min(cap, n), n being 40 across
  // x and 20 across y: 0.094 m/s for 30 degrees both ways, 6.5 and 3.3 m/s for none. It is read
  // over the upper plateau alone (x < 16, y < 4), which no water falls onto: a foot's cell reads
  // sqrt(g h) / 2, 0.157 m/s, whatever the cap.
  // After a second the first case's bounds, whose argument does not name the cap. With none the
  // water crosses the lower ground at some 6 m/s and meets the wall inside the second. A reading
  // over the bound there is to be understood, not given a wider one.
  constexpr f64 k_tan_30 = 0.57735026918962573;
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  std::string error;

  for (const f64 cap : {k_tan_30, std::numeric_limits<f64>::infinity()}) {
    water_state::Config config;
    config.nx = 32;
    config.ny = 8;
    config.cell_m = 0.25;
    config.gravity = k_riser_g;
    config.push_cap_cells = cap;
    const u32 cells = config.nx * config.ny;
    std::vector<f64> bed(cells), h(cells), zero(cells, 0.0);
    for (u32 y = 0; y < config.ny; ++y) {
      for (u32 x = 0; x < config.nx; ++x) {
        const u32 i = y * config.nx + x;
        bed[i] = (x < 16 ? 10.0 : 0.0) + (y < 4 ? 5.0 : 0.0);
        h[i] = x < 16 ? 0.01 : 0.0;
      }
    }
    const f64 gain_x = k_riser_g * k_riser_tick * std::min(cap, 40.0);
    const f64 gain_y = k_riser_g * k_riser_tick * std::min(cap, 20.0);

    // The two forms of the arithmetic, one with each form of the faces.
    for (const bool fixed : {false, true}) {
      CAPTURE(cap);
      CAPTURE(fixed);
      water_state::Solver reference(config);
      std::copy(h.begin(), h.end(), reference.depth().begin());
      water_state::Inputs in;
      in.bed_m = bed;

      water_live::DeviceStep step;
      water_live::StepOptions options;
      options.ops = fixed ? water_live::Ops::fixed : water_live::Ops::native;
      options.stored_faces = fixed;
      REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
      REQUIRE_MESSAGE(step.set_bed(bed, k_riser_datum, &error), error);
      REQUIRE_MESSAGE(step.write_state(h, zero, zero, &error), error);
      f64 before = 0.0;
      for (u32 i = 0; i < cells; ++i)
        before += static_cast<f64>(static_cast<f32>(h[i]));

      reference.advance(in, k_riser_tick);
      u64 steps = step.advance(k_riser_tick, &error);
      REQUIRE_MESSAGE(steps == 1, error);
      std::vector<f64> got(cells), hu(cells), hv(cells);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
      f64 card_x = 0.0, card_y = 0.0, reference_x = 0.0, reference_y = 0.0;
      for (u32 y = 0; y < 4; ++y) {
        for (u32 x = 0; x < 16; ++x) {
          const u32 i = y * config.nx + x;
          const f64 depth = reference.depth()[i];
          REQUIRE(got[i] > 0.0);
          REQUIRE(depth > 0.0);
          card_x = std::max(card_x, std::fabs(hu[i] / got[i]));
          card_y = std::max(card_y, std::fabs(hv[i] / got[i]));
          reference_x = std::max(reference_x, std::fabs(reference.momentum_x()[i] / depth));
          reference_y = std::max(reference_y, std::fabs(reference.momentum_y()[i] / depth));
        }
      }

      reference.advance(in, 1.0 - k_riser_tick);
      const u64 more = step.advance(1.0 - k_riser_tick, &error);
      REQUIRE_MESSAGE(more > 0, error);
      steps += more;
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
      MESSAGE("cap " << cap << " cells: first tick " << card_x << " and " << card_y
                     << " m/s on the card, " << reference_x << " and " << reference_y
                     << " in the reference, against " << gain_x << " and " << gain_y
                     << "; after 1 s L1 " << l1 << " (bound " << l1_bound << "), volume " << volume
                     << " over " << steps << " steps");
      CHECK(card_x >= 0.9 * gain_x);
      CHECK(card_x <= 1.1 * gain_x);
      CHECK(card_y >= 0.9 * gain_y);
      CHECK(card_y <= 1.1 * gain_y);
      CHECK(reference_x >= 0.9 * gain_x);
      CHECK(reference_x <= 1.1 * gain_x);
      CHECK(reference_y >= 0.9 * gain_y);
      CHECK(reference_y <= 1.1 * gain_y);
      CHECK(least >= 0.0);
      CHECK(l1 <= l1_bound);
      CHECK(volume <= static_cast<f64>(steps) * k_riser_ulp_f32);
    }
  }
}

TEST_CASE("water_live: a film falling west and south runs as one falling east and north") {
  // W308: the push is formed once a face and one of two selects takes it from the higher side. The
  // case above falls east and north alone, so only the left (or south) side ever takes a push.
  // This one steps the same film and the same film turned by half a turn, whose pushes the right
  // (or north) side takes, and holds the two to the same bits, the turned momenta negated.
  // They are the same by the arithmetic and not by a bound. Turned, a face's two sides trade places
  // and its normal velocities change sign, so its fastest and slowest speeds trade places negated;
  // each sum and difference in `face_flux`, `film_push` and the update is then the same one, or the
  // same one negated, and rounding to nearest gives a number and its negative the same digits. The
  // step's length is a maximum over the same cells. A device's division is not correctly rounded,
  // and nothing says it treats a number and its negative alike, so the case runs the fixed form,
  // which divides by addition and multiplication alone. The values are compared as numbers: a
  // zero's sign may differ.
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  std::string error;

  water_state::Config config;
  config.nx = 32;
  config.ny = 8;
  config.cell_m = 0.25;
  config.gravity = k_riser_g;
  const u32 cells = config.nx * config.ny;
  std::vector<f64> bed(cells), h(cells), zero(cells, 0.0);
  std::vector<f64> turned_bed(cells), turned_h(cells);
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const u32 i = y * config.nx + x;
      // The risers of the case above, and a fall of 0.05 m under the cap across column 8.
      bed[i] = (x < 16 ? 10.0 : 0.0) + (y < 4 ? 5.0 : 0.0) + (x < 8 ? 0.05 : 0.0);
      h[i] = x < 16 ? 0.01 : 0.0;
      turned_bed[cells - 1 - i] = bed[i];
      turned_h[cells - 1 - i] = h[i];
    }
  }

  for (const bool stored : {false, true}) {
    CAPTURE(stored);
    water_live::StepOptions options;
    options.ops = water_live::Ops::fixed;
    options.stored_faces = stored;
    std::vector<f64> got(cells), hu(cells), hv(cells);
    std::vector<f64> turned(cells), turned_hu(cells), turned_hv(cells);
    u64 steps = 0;
    u64 turned_steps = 0;
    {
      water_live::DeviceStep step;
      REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
      REQUIRE_MESSAGE(step.set_bed(bed, k_riser_datum, &error), error);
      REQUIRE_MESSAGE(step.write_state(h, zero, zero, &error), error);
      steps = step.advance(1.0, &error);
      REQUIRE_MESSAGE(steps > 0, error);
      REQUIRE_MESSAGE(step.read_state(got, hu, hv, &error), error);
    }
    {
      water_live::DeviceStep step;
      REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
      REQUIRE_MESSAGE(step.set_bed(turned_bed, k_riser_datum, &error), error);
      REQUIRE_MESSAGE(step.write_state(turned_h, zero, zero, &error), error);
      turned_steps = step.advance(1.0, &error);
      REQUIRE_MESSAGE(turned_steps > 0, error);
      REQUIRE_MESSAGE(step.read_state(turned, turned_hu, turned_hv, &error), error);
    }
    CHECK(steps == turned_steps);
    u32 differ = 0;
    u32 moving = 0;
    for (u32 i = 0; i < cells; ++i) {
      const u32 j = cells - 1 - i;
      if (got[i] != turned[j] || hu[i] != -turned_hu[j] || hv[i] != -turned_hv[j]) ++differ;
      if (hu[i] != 0.0 || hv[i] != 0.0) ++moving;
    }
    MESSAGE("turned risers: " << differ << " of " << cells << " cells differ, " << moving
                              << " moving, over " << steps << " steps");
    CHECK(moving > 0);
    CHECK(differ == 0);
  }
}
