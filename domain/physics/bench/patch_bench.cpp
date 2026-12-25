// Roadmap C51 (2026-12-23): what the lattice patch test's block costs a tick while it settles
// (docs/subsystems/physics.md, "An edge's compliance from a material"). The block and its loads
// are the test's own fixture, tests/lattice_patch.h; the tick is the module's default for a cage,
// 60 Hz at `k_cage_sub_steps_default` sub-steps of `k_cage_iterations_default` iterations, with no
// job system (a cage under one solve group is solved on one thread whatever the pool).
//
// The argument is the cells a side of the 0.40 m block: 2, 4 and 8, the three the test measures.
// The row times a tick and nothing else: at more than one iteration the fixture's force is an
// impulse a tick rather than a constant force (lattice_patch.h), so this block comes to rest near
// the test's strain and not at it, and no modulus is read here.

#include "../tests/lattice_patch.h"

#include <domain/physics/physics.h>
#include <foundation/bench/bench.h>

using namespace engine;
using namespace engine::physics;

ENGINE_BENCH_ARGS(physics_patch_settle, "physics.patch.settle", 2, 4, 8) {
  const u32 cells = static_cast<u32>(state.arg());
  const f32 spacing = 0.4f / static_cast<f32>(cells);
  const f32 preservation = 0.8f;
  const LatticeVolume lattice =
      build_lattice_volume(cells + 1, spacing, lattice_edge_compliance_for(preservation, spacing),
                           volume_compliance_for(preservation, spacing));

  World world;
  WorldOptions options;
  options.max_bodies = 64;
  options.max_body_pairs = 64;
  options.max_contact_constraints = 64;
  world.init(options);
  const f32 dt = world.step_seconds();
  patch::Settings settings;
  settings.stress_pa = 0.001 * static_cast<f64>(k_default_stiffness_pa);
  settings.density_kg_m3 = 1000.0;  // tissue's own, the cage the row stands for
  settings.damping_per_s = 20.0;
  patch::Block block;
  if (!patch::create_block(world, lattice, spacing, patch::Load::Tension, settings,
                           k_cage_iterations_default, dt, block)) {
    return;
  }

  while (state.keep_running())
    world.step(dt, k_cage_sub_steps_default);
  state.set_items(static_cast<u64>(lattice.vertices.size()));
}
