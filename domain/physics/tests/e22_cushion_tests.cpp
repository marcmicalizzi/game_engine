// S80 (2026-12-23): E22's fixture, held by a test for the few seconds a test can afford, so that
// the sixty-second rows of bench/e22_bench.cpp rest on a cushion something checks on every build
// (docs/experiments/e22-sustained-load.md). The fixture is the bench's own, one header.
//
// What is held: the slab cut from the module's lattice is the slab it claims to be; under a plate
// of its own mass nothing goes under the ground plane or into the plate at any tick; and the
// plate's height at the end is the same bits with no pool, with one worker and with four. What is
// not held, on purpose: that the cushion stays where it was put. It does not (the page's finding),
// and a test that pinned how far it walks would pin a fault.

#include "../bench/e22_cushion.h"

#include <core/jobs/job_system.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

using namespace engine;
using namespace engine::physics;

namespace {

struct Outcome {
  u64 plate_bits = 0;
  f64 plate_at_set_down = 0.0;
  f64 plate_end = 0.0;
  f32 settle_lowest = 0.0f;
  f32 lowest = 1.0e30f;
  u32 inside_plate_ticks = 0;
  u32 inverted_ticks = 0;
  u32 under_plate_min = e22::k_particles;
};

// One second for the cushion to settle under its own weight, then two with the plate on.
constexpr u32 k_settle_ticks = 60;
constexpr u32 k_loaded_ticks = 120;

Outcome run(u32 workers, jobs::JobSystem* job_system) {
  e22::Config config;
  config.load_ratio = 1;
  config.workers = workers;
  e22::Cushion cushion;
  cushion.build(config, job_system);
  Outcome out;
  out.settle_lowest = cushion.settle(k_settle_ticks);
  cushion.set_down();
  out.plate_at_set_down = cushion.plate_y_at_set_down;
  for (u32 i = 0; i < k_loaded_ticks; ++i) {
    cushion.step();
    const e22::Tick& tick = cushion.last;
    if (tick.lowest_m < out.lowest) out.lowest = tick.lowest_m;
    if (tick.inside_plate != 0) ++out.inside_plate_ticks;
    if (tick.inverted != 0) ++out.inverted_ticks;
    if (tick.under_plate < out.under_plate_min) out.under_plate_min = tick.under_plate;
  }
  out.plate_end = cushion.last.plate_y;
  out.plate_bits = e22::bits_of(out.plate_end);
  return out;
}

}  // namespace

TEST_CASE("physics: E22's cushion is the slab it says it is") {
  e22::Cushion cushion;
  cushion.build(e22::Config{}, nullptr);
  // 9 x 3 x 9 particles, 8 x 2 x 8 cells of six tetrahedra, and a closed surface: 2 triangles a
  // cell face, 2 * (8*8) on the top and the bottom and 2 * (8*2) on each of the four sides.
  CHECK(cushion.rest.size() == 243);
  CHECK(cushion.tets.size() == 8 * 2 * 8 * 6);
  CHECK(cushion.face_count == 2 * (2 * 64 + 4 * 16));
  // 0.40 x 0.10 x 0.40 m, from the tetrahedra and again from the surface: the second is what says
  // the top face made here closes the cut, wound outwards. The corners are sums of a few floats.
  CHECK(cushion.rest_volume == doctest::Approx(0.016).epsilon(1.0e-5));
  CHECK(cushion.rest_surface_volume == doctest::Approx(0.016).epsilon(1.0e-5));
  // The material is the plan's defaults, and the cushion is one default cage.
  CHECK(e22::k_edge_compliance == doctest::Approx(1.0e-4f));
  CHECK(cushion.volume_compliance == volume_compliance_for(0.8f, e22::k_cell));
  CHECK(cage_size_verdict(e22::k_particles, false) == CageSizeVerdict::Ok);
}

TEST_CASE("physics: E22's cushion under its own mass stays above the ground, one worker or four") {
  jobs::JobSystemConfig job_config;
  job_config.performance_workers = 4;
  jobs::JobSystem job_system(job_config);

  const Outcome alone = run(0, nullptr);
  const Outcome one = run(1, &job_system);
  const Outcome four = run(4, &job_system);

  for (const Outcome* out : {&alone, &one, &four}) {
    // No particle's centre under the plane y = 0 at any tick, settling included. (A centre rests
    // one particle radius above it; the radius is the contact's, not a tolerance here.)
    CHECK(out->settle_lowest >= 0.0f);
    CHECK(out->lowest >= 0.0f);
    // Nor inside the plate, nor any tetrahedron turned inside out, and the whole cushion is
    // still under the plate two seconds on.
    CHECK(out->inside_plate_ticks == 0);
    CHECK(out->inverted_ticks == 0);
    CHECK(out->under_plate_min == e22::k_particles);
    // The plate came down onto the cushion and is resting on it: below where it was let go, and
    // by less than a cell.
    CHECK(out->plate_end < out->plate_at_set_down);
    CHECK(out->plate_at_set_down - out->plate_end < static_cast<f64>(e22::k_cell));
  }
  // The module's determinism rule: the same bits however the step was split.
  CHECK(one.plate_bits == alone.plate_bits);
  CHECK(four.plate_bits == alone.plate_bits);
}
