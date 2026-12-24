// The same bytes from any number of threads, and from every toolchain (ADR-0010, `derived`).
#include "solids.h"

#include <core/jobs/job_system.h>

using namespace engine;
using namespace engine::fracture;
using namespace engine::fracture::test;

namespace {

// Owed (S47): the value MSVC gives and GCC and Clang reproduce (docs/subsystems/fracture.md,
// "Determinism"). Each is zero until then, and its CHECK fails naming the value to put here. The
// value beside each is what MSVC's debug build gave on 2026-12-24. A change that moves one takes
// the next `k_fracture_version`.
constexpr u64 k_S47_GOLDEN_BLOCKS_PIN_OWED = 0;  // 7060393261641701032
constexpr u64 k_S47_GOLDEN_GRAIN_PIN_OWED = 0;   // 13564978738074643621
constexpr u64 k_S47_GOLDEN_UNITS_PIN_OWED = 0;   // 16093863116258594749
constexpr u64 k_S47_GOLDEN_RADIAL_PIN_OWED = 0;  // 6023943128095184635

u64 hash_of(const SolidSource& source, const FractureLaw& law, const FractureOptions& options) {
  Fracture f;
  REQUIRE(fracture_solid(source, law, options, f) == Refusal::none);
  return fracture_hash(f);
}

FractureLaw pane_law() {
  FractureLaw law = law_of(FractureMaterial::annealed_glass);
  law.centre_m = Vec3{0.375f, 0.5f, 0.00390625f};
  law.sectors = 11;
  law.first_ring_m = 0.0625f;
  law.ring_growth = 1.5f;
  law.radial_jitter = 0.5f;
  return law;
}

}  // namespace

TEST_CASE("fracture: the bytes do not depend on the thread count") {
  const TestSolid barrel = make_barrel();
  const FractureLaw law = blocks(0.75f, 1);
  const u64 alone = hash_of(barrel.source(), law, {});
  for (const u32 workers : {1u, 3u, 8u}) {
    jobs::JobSystemConfig config;
    config.performance_workers = workers;
    config.efficiency_workers = 1;
    config.pin_threads = false;
    jobs::JobSystem system(config);
    FractureOptions options;
    options.jobs = &system;
    CHECK(hash_of(barrel.source(), law, options) == alone);
  }
}

TEST_CASE("fracture: the pattern is a function of the solid, the law and the seed") {
  const TestSolid box = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f});
  const FractureLaw law = blocks(0.5f, 1);
  FractureOptions options;
  const u64 first = hash_of(box.source(), law, options);
  CHECK(hash_of(box.source(), law, options) == first);

  options.max_chunks = 4096;  // a ceiling that does not refuse changes nothing
  CHECK(hash_of(box.source(), law, options) == first);
  options.seed = 1;
  CHECK(hash_of(box.source(), law, options) != first);
  // The hash holds the key and the key the seed, so that alone proves nothing: the sites move too.
  Fracture seeded;
  Fracture unseeded;
  REQUIRE(fracture_solid(box.source(), law, options, seeded) == Refusal::none);
  REQUIRE(fracture_solid(box.source(), law, {}, unseeded) == Refusal::none);
  CHECK_FALSE(seeded.sites == unseeded.sites);

  // A solid of another size draws another pattern, not the same one stretched.
  const TestSolid wider = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0625f});
  CHECK(hash_of(wider.source(), law, {}) != first);
}

TEST_CASE("fracture: the bytes are the ones pinned, on every toolchain") {
  const TestSolid barrel = make_barrel();
  CHECK(hash_of(barrel.source(), blocks(0.75f, 1), {}) == k_S47_GOLDEN_BLOCKS_PIN_OWED);

  const TestSolid beam = make_turned_box({-0.25f, -0.25f, 0.0f}, {0.25f, 0.25f, 4.0f});
  FractureLaw grain = blocks(0.25f, 1);
  grain.along = Vec3{22.0f, 20.0f, 4.0f};  // the turned box's own long axis
  grain.grain_stretch = 6.0f;
  CHECK(hash_of(beam.source(), grain, {}) == k_S47_GOLDEN_GRAIN_PIN_OWED);

  const TestSolid wall = make_box({-1.1f, 0.0f, -0.05f}, {1.1f, 0.9f, 0.05f});
  CHECK(hash_of(wall.source(), law_of(FractureMaterial::brickwork), {}) ==
        k_S47_GOLDEN_UNITS_PIN_OWED);

  const TestSolid pane = make_box({0.0f, 0.0f, 0.0f}, {1.0f, 0.75f, 0.0078125f});
  CHECK(hash_of(pane.source(), pane_law(), {}) == k_S47_GOLDEN_RADIAL_PIN_OWED);
}
