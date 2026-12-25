// Roadmap C51 (2026-12-23): an edge's compliance from a material, converted and measured on a
// lattice patch test (docs/subsystems/physics.md, "An edge's compliance from a material";
// deformable.h, "stiffness -> edge compliance").
//
// The conversion's own cases come first: its scaling, its guards, what it makes of the cell and
// stiffness the header's older paragraph names. Then the patch test, which is the proof: a 0.40 m
// block of the module's lattice cut into 2, 4 and 8 cells a side, pulled and sheared on the
// backend, and its measured moduli against the authored ones.
//
// **Where each bound comes from.**
//
//   - The per-kind lattice against the authored moduli, under the lattice's own loads: `k_beta`.
//     Under those loads the affine state is the lattice's equilibrium (lattice_patch.h), so the
//     only thing between the measurement and the algebra is the backend's solve. Its constraints
//     are projected one after another inside a sub-step, and each sees the ones before it already
//     applied; at rest that leaves an error of the order of (particle inverse mass) * dt^2 /
//     compliance, which for a lattice is beta = (E / density) * dt^2 / h^2, the square of how far a
//     sound wave gets in a sub-step over the cell. Mass is the fixture's to choose (a static
//     modulus does not depend on it), so each cell size takes the density that makes beta the
//     same 0.02, and the bound is beta itself. The last case shows the error is that term: it
//     grows with beta and stays inside it.
//   - The loads are paired, +1% and -1% of the authored stiffness, and the two strains averaged:
//     a spring network's stiffness changes with its strain at first order (0.2% between the two
//     at 1%), and the pair cancels it. Smaller strains do not work: the backend's positions are
//     floats, a particle 0.2 m from the block's middle resolves 15 nm, and a block whose
//     step-by-step motion is a few of those stalls short of its equilibrium (measured: 1% short at
//     8 cells with 0.4% strain).
//   - The one-number lattices (the old constant, and `edge_compliance_for` through the one-number
//     builder) are held to a bracket: what an unbounded lattice of that compliance measures by
//     the count of its edges, and that times (n / (n - 1))^2 for n particles a side, which is
//     every edge of the skin counted whole where its cells own a half or a quarter of it.
//   - Nothing here is a tolerance found by running: where a number missed, the fixture's physics
//     was wrong and was mended (the damped kick, the corner loads; both in lattice_patch.h).

#include "lattice_patch.h"

#include <core/containers/vector.h>
#include <domain/physics/physics.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::physics;

namespace {

constexpr f64 k_stiffness = static_cast<f64>(k_default_stiffness_pa);
constexpr f32 k_preservation = 0.8f;  // plan 07 §7.10's default
constexpr f32 k_side = 0.4f;          // E19's cage
constexpr u32 k_cells[] = {2, 4, 8};
constexpr f64 k_dt = 1.0 / 960.0;
constexpr f64 k_beta = 0.02;
constexpr f64 k_pi = 3.14159265358979323846;

struct Moduli {
  f64 young = 0.0;
  f64 shear = 0.0;
  f64 poisson = 0.0;
  u32 steps = 0;
  bool settled = false;
};

enum class Loads : u8 { Lattice, Continuum };

// The strain per pascal of one loaded run, and the Poisson's ratio it showed.
struct Compliance {
  f64 strain_per_pa = 0.0;
  f64 poisson = 0.0;
};

Compliance settle(const LatticeVolume& lattice, f32 spacing, const patch::Cubic& cubic,
                  patch::Load load, Loads loads, f64 stress, f64 beta, f64 settled_change,
                  Moduli& out) {
  const f64 h = static_cast<f64>(spacing);
  patch::Settings settings;
  settings.stress_pa = stress;
  settings.dt_s = static_cast<f32>(k_dt);
  settings.density_kg_m3 = k_stiffness * k_dt * k_dt / (beta * h * h);
  // Critical for the block's slowest shear wave, so nothing rings and nothing creeps.
  settings.damping_per_s = 2.0 * k_pi * std::sqrt(cubic.slowest_shear() / settings.density_kg_m3) /
                           static_cast<f64>(k_side);
  settings.settled_change = settled_change;
  settings.chunk_steps = 120;
  settings.max_steps = 24000;
  if (loads == Loads::Lattice) {
    settings.corner_share =
        load == patch::Load::Tension ? cubic.tension_corner_share() : cubic.shear_corner_share();
  }
  const patch::Result result = patch::run(lattice, spacing, load, settings);
  out.steps += result.steps;
  out.settled = out.settled && result.settled;
  Compliance compliance;
  compliance.strain_per_pa =
      (load == patch::Load::Tension ? result.strain[0][0] : 2.0 * result.strain[0][1]) / stress;
  compliance.poisson = result.poisson;
  return compliance;
}

// Both patch tests on one lattice, or the shear one alone. `paired` loads each way and averages
// (above); unpaired is one load at +1%, for the rows whose point is a factor or a few percent and
// not a fraction of one, and is let settle to 3 parts in ten thousand rather than 1.
Moduli measure(const LatticeVolume& lattice, f32 spacing, const patch::Cubic& cubic, Loads loads,
               bool paired, f64 beta = k_beta, bool shear_only = false) {
  Moduli moduli;
  moduli.settled = true;
  const f64 stress = 0.01 * k_stiffness;
  const f64 settled_change = paired ? 1.0e-4 : 3.0e-4;
  for (const patch::Load load : {patch::Load::Tension, patch::Load::Shear}) {
    if (shear_only && load == patch::Load::Tension) continue;
    Compliance mean =
        settle(lattice, spacing, cubic, load, loads, stress, beta, settled_change, moduli);
    if (paired) {
      const Compliance other =
          settle(lattice, spacing, cubic, load, loads, -stress, beta, settled_change, moduli);
      mean.strain_per_pa = 0.5 * (mean.strain_per_pa + other.strain_per_pa);
      mean.poisson = 0.5 * (mean.poisson + other.poisson);
    }
    if (load == patch::Load::Tension) {
      moduli.young = 1.0 / mean.strain_per_pa;
      moduli.poisson = mean.poisson;
    } else {
      moduli.shear = 1.0 / mean.strain_per_pa;
    }
  }
  return moduli;
}

f32 spacing_of(u32 cells) { return k_side / static_cast<f32>(cells); }

f64 spread(const f64 (&values)[3]) {
  return *std::max_element(values, values + 3) / *std::min_element(values, values + 3) - 1.0;
}

// The conversion folds at compile time, as the volume one does.
static_assert(edge_compliance_for(0.8f, 0.05f) > 0.0f);
static_assert(lattice_edge_compliance_for(0.8f, 0.05f).axis > 0.0f);

}  // namespace

TEST_CASE("physics: an edge's compliance goes as one over the cell, and is guarded (C51)") {
  // a = 9 / (5 mu h): halving the cell doubles it, to the bit (a power of two through one
  // division), where the volume one goes down eightfold.
  for (const f32 preservation : {0.0f, 0.5f, 0.8f, 1.0f}) {
    for (const f32 cell : {0.2f, 0.0571f, 0.025f}) {
      CHECK(edge_compliance_for(preservation, 0.5f * cell) ==
            2.0f * edge_compliance_for(preservation, cell));
      const LatticeEdgeCompliance whole = lattice_edge_compliance_for(preservation, cell);
      const LatticeEdgeCompliance half = lattice_edge_compliance_for(preservation, 0.5f * cell);
      CHECK(half.axis == 2.0f * whole.axis);
      CHECK(half.face_diagonal == 2.0f * whole.face_diagonal);
      CHECK(half.body_diagonal == 2.0f * whole.body_diagonal);
      // And one over the stiffness, as exactly.
      CHECK(edge_compliance_for(preservation, cell, 2.0f * k_default_stiffness_pa) ==
            0.5f * edge_compliance_for(preservation, cell));
    }
  }

  // The share of the stiffness the edges' shear modulus is: 2/5 with no volume preservation, 1/3
  // at 1, and between them the root of 5 m^2 + (3 Kv/E - 2) m - Kv/E = 0 with Kv/E = p / 3(1-p).
  CHECK(edge_shear_share(0.0f) == 0.4);
  CHECK(edge_shear_share(-1.0f) == 0.4);
  CHECK(edge_shear_share(1.0f) == 1.0 / 3.0);
  CHECK(edge_shear_share(2.0f) == 1.0 / 3.0);
  f64 last = 0.4;
  for (const f32 preservation : {0.01f, 0.25f, 0.5f, 0.66f, 0.67f, 0.8f, 0.95f, 0.999f}) {
    const f64 p = static_cast<f64>(preservation);
    const f64 m = edge_shear_share(preservation);
    const f64 volume_bulk = p / (3.0 * (1.0 - p));
    CHECK(std::abs(5.0 * m * m + (3.0 * volume_bulk - 2.0) * m - volume_bulk) <
          1.0e-12 * (1.0 + volume_bulk));
    CHECK(m < last);  // more volume preservation, a smaller share: the lattice bulges more
    CHECK(m > 1.0 / 3.0);
    last = m;
    // Which is to say: with that shear modulus and that bulk, Young's modulus is the stiffness.
    const f64 bulk = volume_bulk + 5.0 * m / 3.0;
    CHECK(9.0 * bulk * m / (3.0 * bulk + m) == doctest::Approx(1.0).epsilon(1.0e-12));
  }

  // The coefficients. One number: 5 mu / 9 of the cell. Per kind: 11 mu / 7 and 3 mu / 7. Each
  // compliance times its stiffness against 1, because Approx's tolerance is on one plus the value
  // and a compliance of 1e-4 beside that is held to nothing.
  const f64 cell = 0.05;
  const f64 mu = edge_shear_share(0.8f) * k_stiffness;
  CHECK(static_cast<f64>(edge_compliance_for(0.8f, 0.05f)) * (5.0 * mu * cell / 9.0) ==
        doctest::Approx(1.0).epsilon(1.0e-6));
  const LatticeEdgeCompliance kinds = lattice_edge_compliance_for(0.8f, 0.05f);
  CHECK(static_cast<f64>(kinds.axis) * (11.0 * mu * cell / 7.0) ==
        doctest::Approx(1.0).epsilon(1.0e-6));
  CHECK(static_cast<f64>(kinds.face_diagonal) * (3.0 * mu * cell / 7.0) ==
        doctest::Approx(1.0).epsilon(1.0e-6));
  CHECK(kinds.body_diagonal == kinds.face_diagonal);
  // Counted back through the lattice's constants they are the material: isotropic, the authored
  // Young's modulus, the edges' shear modulus.
  const patch::Cubic cubic =
      patch::cubic_of(kinds, static_cast<f64>(volume_compliance_for(0.8f, 0.05f)), cell);
  CHECK(cubic.c11 - cubic.c12 == doctest::Approx(2.0 * cubic.c44).epsilon(1.0e-6));
  CHECK(cubic.young() == doctest::Approx(k_stiffness).epsilon(1.0e-6));
  CHECK(cubic.c44 == doctest::Approx(mu).epsilon(1.0e-6));
  // One number cannot be: the Zener ratio is 7/3 whatever the number.
  const f32 one = edge_compliance_for(0.8f, 0.05f);
  const patch::Cubic uniform =
      patch::cubic_of(LatticeEdgeCompliance{one, one, one},
                      static_cast<f64>(volume_compliance_for(0.8f, 0.05f)), cell);
  CHECK(2.0 * uniform.c44 / (uniform.c11 - uniform.c12) == doctest::Approx(7.0 / 3.0));
  CHECK((3.0 * uniform.c44 + (uniform.c11 - uniform.c12)) / 5.0 ==
        doctest::Approx(mu).epsilon(1.0e-6));  // and its mean shear modulus is the material's

  // Guards, as the volume one has: a non-positive or NaN cell or stiffness holds nothing.
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  for (const f32 bad : {0.0f, -0.05f, nan}) {
    CHECK(edge_compliance_for(0.8f, bad) == k_edge_compliance_none);
    CHECK(edge_compliance_for(0.8f, 0.05f, bad) == k_edge_compliance_none);
    CHECK(lattice_edge_compliance_for(0.8f, bad).axis == k_edge_compliance_none);
    CHECK(lattice_edge_compliance_for(0.8f, 0.05f, bad).face_diagonal == k_edge_compliance_none);
    CHECK(lattice_edge_compliance_for(0.8f, 0.05f, bad).body_diagonal == k_edge_compliance_none);
  }
  // A NaN preservation reads as none, as it does for the volume: the edges alone.
  CHECK(edge_compliance_for(nan, 0.05f) == edge_compliance_for(0.0f, 0.05f));
  // And a material too soft for the cap is capped at it.
  CHECK(edge_compliance_for(0.8f, 1.0e-6f, 1.0e-3f) == k_edge_compliance_none);
}

TEST_CASE("physics: 1e-4 at E19's cell is not the 175 kPa the header's paragraph says (C51)") {
  // deformable.h, above the conversion: "its edge compliance of 1e-4 is a Young's modulus of
  // 175 kPa at the same cell", E19's 5.71 cm. That is a = 1 / (E h), a rod of the cell's section:
  CHECK(1.0 / (175.0e3 * 0.0571) / 1.0e-4 == doctest::Approx(1.0).epsilon(0.001));
  // which counts the axis edges and none of the ten diagonals a cell owns. The conversion at that
  // cell and stiffness is softer than the hand-found constant by 9 / (5 m), m the shear share:
  // 4.5 times with no volume preservation, 5.4 at full, and 4.89 at the 0.63 the same paragraph
  // reads the volume compliance as.
  const f64 none = static_cast<f64>(edge_compliance_for(0.0f, 0.0571f, 175.0e3f)) / 1.0e-4;
  const f64 read = static_cast<f64>(edge_compliance_for(0.63f, 0.0571f, 175.0e3f)) / 1.0e-4;
  const f64 full = static_cast<f64>(edge_compliance_for(1.0f, 0.0571f, 175.0e3f)) / 1.0e-4;
  MESSAGE("edge_compliance_for at 175 kPa and 5.71 cm, over 1e-4: "
          << none << " (p 0), " << read << " (p 0.63), " << full << " (p 1)");
  CHECK(none == doctest::Approx(4.5).epsilon(0.002));
  CHECK(full == doctest::Approx(5.4).epsilon(0.002));
  CHECK(read == doctest::Approx(1.8 / edge_shear_share(0.63f)).epsilon(0.002));
  CHECK(read > none);
  CHECK(read < full);
  // Read the other way: 1e-4 at that cell is a mean shear modulus of 315 kPa.
  CHECK(9.0 / (5.0 * 1.0e-4 * 0.0571) == doctest::Approx(315.2e3).epsilon(0.001));
}

TEST_CASE("physics: the per-kind lattice is the one-number lattice with its skin shared (C51)") {
  constexpr u32 k_n = 4;
  const LatticeEdgeCompliance kinds{1.0e-4f, 3.0e-4f, 5.0e-4f};
  const LatticeVolume old = build_lattice_volume(k_n, 0.1f, 1.0e-4f, 1.0e-8f);
  const LatticeVolume shared = build_lattice_volume(k_n, 0.1f, kinds, 1.0e-8f);
  REQUIRE(old.edges.size() == shared.edges.size());
  REQUIRE(old.vertices.size() == shared.vertices.size());
  REQUIRE(old.volumes.size() == shared.volumes.size());
  REQUIRE(old.faces.size() == shared.faces.size());
  CHECK(old.n == shared.n);
  for (usize i = 0; i < old.faces.size(); ++i)
    CHECK(old.faces[i] == shared.faces[i]);

  const auto outer = [](u32 i) { return i == 0 || i == k_n - 1; };
  u32 counts[3][3] = {};  // kind x (scale 1, 2, 4)
  for (usize i = 0; i < old.edges.size(); ++i) {
    // The one-number form is what it was: every edge the number given.
    CHECK(old.edges[i].compliance == 1.0e-4f);
    REQUIRE(old.edges[i].a == shared.edges[i].a);
    REQUIRE(old.edges[i].b == shared.edges[i].b);
    const u32 a = shared.edges[i].a;
    const u32 b = shared.edges[i].b;
    const u32 ia[3] = {a % k_n, (a / k_n) % k_n, a / (k_n * k_n)};
    const u32 ib[3] = {b % k_n, (b / k_n) % k_n, b / (k_n * k_n)};
    u32 moved = 0;
    f32 scale = 1.0f;
    for (u32 axis = 0; axis < 3; ++axis) {
      if (ia[axis] != ib[axis]) {
        ++moved;
      } else if (outer(ia[axis])) {
        scale *= 2.0f;  // the edge lies in this layer of the skin
      }
    }
    REQUIRE(moved >= 1);
    const f32 kind =
        moved == 1 ? kinds.axis : (moved == 2 ? kinds.face_diagonal : kinds.body_diagonal);
    CHECK(shared.edges[i].compliance == kind * scale);
    ++counts[moved - 1][scale == 1.0f ? 0 : (scale == 2.0f ? 1 : 2)];
  }
  // 4 particles a side, 3 cells. Axis: 3 directions of 3 x 16; in each, 4 lines inside, 8 on a
  // face, 4 on an edge of the block. Face diagonals: 3 planes' directions of 2 x 9 x 4 layers, two
  // layers inside and two on the skin. Body diagonals: 4 a cell.
  CHECK(counts[0][0] == 3 * 3 * 4);
  CHECK(counts[0][1] == 3 * 3 * 8);
  CHECK(counts[0][2] == 3 * 3 * 4);
  CHECK(counts[1][0] == 3 * 2 * 9 * 2);
  CHECK(counts[1][1] == 3 * 2 * 9 * 2);
  CHECK(counts[1][2] == 0);
  CHECK(counts[2][0] == 4 * 27);
  CHECK(counts[2][1] + counts[2][2] == 0);
  // Shared like that, every cell owns the same stiffness: the sum of 1 / compliance over the
  // lattice is the cells times one cell's, 3 axis + 6 face + 4 body.
  f64 total = 0.0;
  for (const SoftEdge& edge : shared.edges)
    total += 1.0 / static_cast<f64>(edge.compliance);
  const f64 cell = 3.0 / static_cast<f64>(kinds.axis) +
                   6.0 / static_cast<f64>(kinds.face_diagonal) +
                   4.0 / static_cast<f64>(kinds.body_diagonal);
  CHECK(total == doctest::Approx(27.0 * cell).epsilon(1.0e-6));
}

TEST_CASE("physics: a far spring attachment is the patch fixture's constant force (C51)") {
  // lattice_patch.h's load, checked where nothing else acts: one cell whose edges hold nothing and
  // which has no volume constraints, undamped, pulled apart. Each particle of the +x face should
  // gain F / m of speed a second, F a quarter of the face's traction.
  LatticeVolume lattice = build_lattice_volume(2, 0.1f, k_edge_compliance_none, 1.0f);
  lattice.volumes.clear();
  patch::Settings settings;
  settings.stress_pa = 500.0;
  settings.density_kg_m3 = 1000.0;
  World world;
  REQUIRE(world.init(WorldOptions{}) == Status::Ok);
  patch::Block block;
  REQUIRE(patch::create_block(world, lattice, 0.1f, patch::Load::Tension, settings, 1,
                              settings.dt_s, block));
  constexpr u32 k_steps = 96;
  for (u32 i = 0; i < k_steps; ++i)
    REQUIRE(world.step(settings.dt_s, 1) == Status::Ok);
  Vector<Vec3> velocities(lattice.vertices.size());
  REQUIRE(world.read_soft_body_velocities(
              block.body, std::span<Vec3>(velocities.data(), velocities.size())) == 8);
  // 500 Pa on a quarter of a 0.1 m face is 1.25 N on a 1 kg particle, for a tenth of a second.
  const f64 expected = 500.0 * 0.01 * 0.25 / (1000.0 * 0.001) * static_cast<f64>(k_steps) *
                       static_cast<f64>(settings.dt_s);
  for (u32 i = 0; i < 8; ++i) {
    const f64 sign = (i & 1u) != 0 ? 1.0 : -1.0;
    CHECK(static_cast<f64>(velocities[i].x) == doctest::Approx(sign * expected).epsilon(1.0e-3));
    CHECK(std::abs(static_cast<f64>(velocities[i].y)) < 1.0e-6 * expected);
    CHECK(std::abs(static_cast<f64>(velocities[i].z)) < 1.0e-6 * expected);
  }
}

TEST_CASE("physics: a material's lattice measures the material at three cell sizes (C51)") {
  // The proof. `lattice_edge_compliance_for` and `volume_compliance_for` from one stiffness and
  // one preservation, at 20, 10 and 5 cm cells of the same block, under the lattice's loads.
  const f64 shear_authored = edge_shear_share(k_preservation) * k_stiffness;
  f64 young[3] = {};
  f64 shear[3] = {};
  for (u32 i = 0; i < 3; ++i) {
    const f32 h = spacing_of(k_cells[i]);
    const f32 volume = volume_compliance_for(k_preservation, h);
    const LatticeEdgeCompliance kinds = lattice_edge_compliance_for(k_preservation, h);
    const LatticeVolume lattice = build_lattice_volume(k_cells[i] + 1, h, kinds, volume);
    const patch::Cubic cubic =
        patch::cubic_of(kinds, static_cast<f64>(volume), static_cast<f64>(h));
    const Moduli moduli = measure(lattice, h, cubic, Loads::Lattice, true);
    MESSAGE("C51 per-kind, lattice loads, "
            << k_cells[i] << " cells: E " << moduli.young << " Pa (authored " << k_stiffness
            << "), G " << moduli.shear << " Pa (authored " << shear_authored << "), Poisson "
            << moduli.poisson << " (counted " << cubic.poisson() << "), " << moduli.steps
            << " steps");
    REQUIRE(moduli.settled);
    young[i] = moduli.young;
    shear[i] = moduli.shear;
    CHECK(std::abs(moduli.young / k_stiffness - 1.0) <= k_beta);
    CHECK(std::abs(moduli.shear / shear_authored - 1.0) <= k_beta);
    CHECK(std::abs(moduli.poisson - cubic.poisson()) <= k_beta);
  }
  // The same material at every cell: the three agree with each other as closely.
  CHECK(spread(young) <= k_beta);
  CHECK(spread(shear) <= k_beta);
}

TEST_CASE("physics: under the continuum's tractions alone the block's corners warp (C51)") {
  // The same lattices sheared with no corner loads: what a block pushed by plates would show. The
  // difference from the case above is eight corners' worth, so it thins as the block is cut finer;
  // nothing bounds its size at 2 cells but the measurement, which the page records. (The pull's
  // corner loads are a twelfth of a share of the pressure and move its modulus by under a
  // percent, which one load each way does not resolve; the page has that column too.)
  f64 deficit[3] = {};
  for (u32 i = 0; i < 3; ++i) {
    const f32 h = spacing_of(k_cells[i]);
    const f32 volume = volume_compliance_for(k_preservation, h);
    const LatticeEdgeCompliance kinds = lattice_edge_compliance_for(k_preservation, h);
    const LatticeVolume lattice = build_lattice_volume(k_cells[i] + 1, h, kinds, volume);
    const patch::Cubic cubic =
        patch::cubic_of(kinds, static_cast<f64>(volume), static_cast<f64>(h));
    const Moduli moduli = measure(lattice, h, cubic, Loads::Continuum, false, k_beta, true);
    MESSAGE("C51 per-kind, continuum tractions, " << k_cells[i] << " cells: G " << moduli.shear
                                                  << " Pa (counted " << cubic.c44 << "), "
                                                  << moduli.steps << " steps");
    REQUIRE(moduli.settled);
    deficit[i] = 1.0 - moduli.shear / cubic.c44;
    // A warp is a way to give: the block never reads stiffer than its lattice, past the solve's
    // own term.
    CHECK(moduli.shear <= cubic.c44 * (1.0 + k_beta));
  }
  CHECK(deficit[0] > deficit[1]);
  CHECK(deficit[1] > deficit[2]);
  CHECK(deficit[2] > -k_beta);
}

TEST_CASE("physics: one fixed edge compliance is a different material at each cell size (C51)") {
  // The contrast, through the one-number builder that every built body uses today. First the
  // hand-found 1e-4 of the E19 bench, then `edge_compliance_for`'s one number. Each is held to the
  // bracket its count of edges gives (the head of this file).
  f64 fixed_young[3] = {};
  f64 fixed_shear[3] = {};
  f64 converted_young[3] = {};
  f64 converted_shear[3] = {};
  const std::string k_names[2] = {"1e-4", "edge_compliance_for"};
  for (u32 series = 0; series < 2; ++series) {
    for (u32 i = 0; i < 3; ++i) {
      const f32 h = spacing_of(k_cells[i]);
      const f32 volume = volume_compliance_for(k_preservation, h);
      const f32 one = series == 0 ? 1.0e-4f : edge_compliance_for(k_preservation, h);
      const LatticeVolume lattice = build_lattice_volume(k_cells[i] + 1, h, one, volume);
      const patch::Cubic cubic = patch::cubic_of(LatticeEdgeCompliance{one, one, one},
                                                 static_cast<f64>(volume), static_cast<f64>(h));
      const Moduli moduli = measure(lattice, h, cubic, Loads::Continuum, false);
      MESSAGE("C51 one number (" << k_names[series] << "), " << k_cells[i] << " cells: E "
                                 << moduli.young << " Pa (counted " << cubic.young() << "), G "
                                 << moduli.shear << " Pa (counted " << cubic.c44 << "), "
                                 << moduli.steps << " steps");
      REQUIRE(moduli.settled);
      (series == 0 ? fixed_young : converted_young)[i] = moduli.young;
      (series == 0 ? fixed_shear : converted_shear)[i] = moduli.shear;
      const f64 n = static_cast<f64>(k_cells[i] + 1);
      const f64 skin = (n / (n - 1.0)) * (n / (n - 1.0));
      CHECK(moduli.young >= cubic.young() * (1.0 - k_beta));
      CHECK(moduli.young <= cubic.young() * skin * (1.0 + k_beta));
      CHECK(moduli.shear >= cubic.c44 * (1.0 - k_beta));
      CHECK(moduli.shear <= cubic.c44 * skin * (1.0 + k_beta));
    }
  }
  // 1e-4 at a 5 cm cell is at least twice the material it is at 20 cm: four times by the cell,
  // less what the skin gives the coarse block, (3/2)^2 against (9/8)^2.
  CHECK(fixed_young[2] >= 2.0 * fixed_young[0]);
  CHECK(fixed_shear[2] >= 2.0 * fixed_shear[0]);
  // The conversion's one number takes the cell out and leaves the skin, which is why the proof
  // above goes through the per-kind builder: better than the constant, not the material.
  CHECK(spread(converted_young) < spread(fixed_young));
  CHECK(spread(converted_shear) < spread(fixed_shear));
  MESSAGE("C51 spread over the three cell sizes (largest over smallest, less one): 1e-4 E "
          << spread(fixed_young) << " G " << spread(fixed_shear) << "; edge_compliance_for E "
          << spread(converted_young) << " G " << spread(converted_shear));
}

TEST_CASE("physics: what is left of the patch test is the solve's sub-step term (C51)") {
  // The 4-cell block at the fixture's beta and at four times it (a quarter of the density): the
  // measured moduli fall further below the authored ones, and stay inside beta. At tissue's own
  // density and the default tick beta is 0.087 for a 5 cm cell and 0.35 for a 2.5 cm one, which is
  // what the page's note on the solve says a cage should expect.
  const f32 h = spacing_of(4);
  const f32 volume = volume_compliance_for(k_preservation, h);
  const LatticeEdgeCompliance kinds = lattice_edge_compliance_for(k_preservation, h);
  const LatticeVolume lattice = build_lattice_volume(5, h, kinds, volume);
  const patch::Cubic cubic = patch::cubic_of(kinds, static_cast<f64>(volume), static_cast<f64>(h));
  const Moduli fine = measure(lattice, h, cubic, Loads::Lattice, true, k_beta);
  const Moduli coarse = measure(lattice, h, cubic, Loads::Lattice, true, 4.0 * k_beta);
  MESSAGE("C51 solve term, 4 cells: beta "
          << k_beta << " E " << fine.young / cubic.young() << " G " << fine.shear / cubic.c44
          << "; beta " << 4.0 * k_beta << " E " << coarse.young / cubic.young() << " G "
          << coarse.shear / cubic.c44 << " (measured over counted)");
  REQUIRE(fine.settled);
  REQUIRE(coarse.settled);
  CHECK(coarse.young < fine.young);
  CHECK(coarse.shear < fine.shear);
  CHECK(std::abs(coarse.young / cubic.young() - 1.0) <= 4.0 * k_beta);
  CHECK(std::abs(coarse.shear / cubic.c44 - 1.0) <= 4.0 * k_beta);
}
