#pragma once

// The deformable-volume *policy* numbers of ADR-0029: the per-tick budgets, the cage sizing
// limits the content validator will read, and the conversion from an authored dimensionless
// volume preservation to the compliance a tetrahedron's volume constraint takes.
//
// A separate header from soft_body.h because none of this is backend surface. The content
// pipeline (plan 07 §7.10) reads the sizing limits and the conversion at build time and does not
// want a `World`; the deformation system's LOD tiers (plan 05 §5.14) read the budget report and
// do not want Jolt. Nothing here allocates, touches the backend, or depends on more than
// core/base.
//
// The numbers come from E19 (docs/experiments/e19-lattice-cage.md), which measured them, and the
// reasoning is in ADR-0029 and docs/subsystems/physics.md. Change one and the ADR is what has to
// be revisited, not this file on its own.

#include <core/base/types.h>

namespace engine::physics {

// --- the per-tick budget (ADR-0029 decision 1) -----------------------------------------------
//
// Wall clock on the performance pool per 60 Hz tick, *not* a sum of per-worker CPU time: E19
// measured eight cages running 6.45x faster together than one after another, so a CPU-time sum
// would price the arrangement the engine actually wants as if it were the worst one.
//
// Ambient covers every non-hero T0 volume plus all of T1 and keeps ADR-0026's original figure.
// The hero allowance is for at most one volume flagged `SoftBodyDesc::hero` — the cavity
// interaction of plan 13 §13.7 is the case it exists for — and is on top, so the worst case is
// 4 ms of a 16.7 ms tick. Over budget, the tiers demote ambient volumes farthest-first; the hero
// is never demoted by the budget, because a hero that degrades under its own cost is the one
// failure the allowance exists to prevent.
inline constexpr f32 k_deformable_ambient_budget_ms = 1.5f;
inline constexpr f32 k_deformable_hero_budget_ms = 2.5f;

// --- cage sizing (ADR-0029 decision 2) -------------------------------------------------------
//
// One backend solve group is 256 vertices (`k_soft_body_constraint_batch`), and E19 measured
// that a cage wider than one group does not scale — it is *slower* on eight workers than on one,
// by 1.3x to 1.8x, because the solve jobs that find no group to claim spin rather than idle.
// So the default T0 cage is one group wide, and a wider one is an authoring decision that has to
// be made deliberately rather than by raising a number until the picture looks better.
inline constexpr u32 k_cage_elements_default = 256;
// Above this the content validator refuses outright: 800 is plan 07 §7.10's upper nominal and
// three solve groups, and past it the parallel penalty and the inversion risk both grow while
// the picture does not.
inline constexpr u32 k_cage_elements_max = 800;
// Sub-steps are the stability knob and iterations are not (E19): at 512 elements one sub-step
// took a permanent set at 8 and at 16 iterations while two sub-steps recovered at every
// iteration count. Both cost the same per unit of work, so a budget is better spent on the
// second sub-step than on doubling iterations.
inline constexpr u32 k_cage_iterations_default = 8;
inline constexpr u32 k_cage_sub_steps_default = 2;

// What the content validator does with a cage of `elements` particles. The rule is one line:
// wider than one solve group is a warning on an ambient volume and allowed on a hero, and wider
// than `k_cage_elements_max` is refused for either.
enum class CageSizeVerdict : u8 { Ok, Wide, Refused };

constexpr CageSizeVerdict cage_size_verdict(u32 elements, bool hero) noexcept {
  if (elements > k_cage_elements_max) return CageSizeVerdict::Refused;
  if (!hero && elements > k_cage_elements_default) return CageSizeVerdict::Wide;
  return CageSizeVerdict::Ok;
}

// --- volume preservation -> compliance (ADR-0029 decision 3) ---------------------------------
//
// **A volume constraint's compliance is not an edge constraint's, and it is not scale-free.**
// Giving both the same number is what made E19's first cages take a permanent set at two thirds
// of their volume: XPBD weighs a constraint's compliance against the sum of inverse masses times
// the squared constraint gradient, the gradient of an edge is a unit vector and the gradient of
// a tetrahedron's volume is an *area*, and at a 6 cm cell those are four orders of magnitude
// apart. The same 1e-4 that makes a stiff edge switches the volume constraint off.
//
// The conversion below comes from the energy rather than from that ratio, which is what makes it
// a material property instead of a tuning constant. The backend's constraint is on six times the
// tetrahedron's volume (C = 6V - 6V0) and XPBD's energy is C^2 / 2a, while a material of bulk
// modulus K storing the same volumetric strain holds K (dV)^2 / 2V0. Equating them:
//
//     a = 36 * V0 / K,  and a Kuhn tetrahedron of a cubic cell of side h has V0 = h^3 / 6
//     => a = 6 * h^3 / K
//
// so **compliance goes as the cube of the cell size** at a fixed material. (E19's own rule of
// thumb — "half the element size wants half the compliance" — came from the conditioning ratio
// above rather than from the energy, and is the wrong law: it is h, not h^3. The energy argument
// is the one to trust, because it is the one that makes the same authored number mean the same
// material at any cage resolution, which is the whole point of generating cages.)
//
// The authored knob is dimensionless. `volume_preservation` (plan 07 §7.10, default 0.8) scales
// the material's own bulk modulus: K = (E / 3) * p / (1 - p), where E is the layer's stiffness.
// p = 1/2 is K = E/3, the bulk modulus of a material with Poisson's ratio 0 (a cork: it resists
// volume change but does not bulge); p -> 1 is incompressible and a hard constraint; p -> 0 has
// no volume preservation at all. That gives the 0..1 weight the plan promises with endpoints
// that mean what they say.
//
// Sanity check against E19, which found 1e-8 by hand: at its 5.71 cm cell, 1e-8 is p = 0.63 at
// the plan's default 200 kPa stiffness, and its edge compliance of 1e-4 is a Young's modulus of
// 175 kPa at the same cell. The hand-tuned numbers and the plan's defaults were already the same
// material; nothing knew it because nothing had written the conversion down.

// plan 07 §7.10 `material.stiffness`, in pascals. Muscle; fat is about 20 kPa and cartilage
// about 5 MPa.
inline constexpr f32 k_default_stiffness_pa = 200.0e3f;

// What a volume constraint that preserves nothing gets. Large enough that the backend's own
// `denom` is dominated by it and the correction is zero to a float, so leaving such a constraint
// in the cage is harmless; a generator that can drop it should drop it instead.
inline constexpr f32 k_volume_compliance_none = 1.0e6f;

// The compliance for one tetrahedron of a cubic cell of side `cell_size_m`. `preservation` is
// plan 07 §7.10's `material.volume_preservation` in [0, 1]; `stiffness_pa` is the layer's
// `material.stiffness`. Returns 0 (a hard constraint) at preservation 1.
constexpr f32 volume_compliance_for(f32 preservation, f32 cell_size_m,
                                    f32 stiffness_pa = k_default_stiffness_pa) noexcept {
  if (!(cell_size_m > 0.0f) || !(stiffness_pa > 0.0f)) return k_volume_compliance_none;
  if (!(preservation > 0.0f)) return k_volume_compliance_none;
  if (preservation >= 1.0f) return 0.0f;
  // K = (E / 3) * p / (1 - p); a = 6 * h^3 / K = 18 * h^3 * (1 - p) / (E * p).
  const f32 cell_cubed = cell_size_m * cell_size_m * cell_size_m;
  const f32 compliance = 18.0f * cell_cubed * (1.0f - preservation) / (stiffness_pa * preservation);
  return compliance > k_volume_compliance_none ? k_volume_compliance_none : compliance;
}

// --- stiffness -> edge compliance (ADR-0029 decision 3; roadmap C51, 2026-12-23) ---------------
//
// The edge counterpart of the conversion above, for **the lattice `build_lattice_volume` makes**,
// and measured on it by a patch test (tests/edge_compliance_tests.cpp; the derivation at length
// and the measured table are in docs/subsystems/physics.md, "An edge's compliance from a
// material").
//
// An edge of stiffness k = 1/a and rest length l0 under a small strain e (symmetric, 3x3) along
// its unit direction d stores k l0^2 (d.e.d)^2 / 2, so a lattice's elastic constants are a count
// of its edges. A cell of side h of that lattice owns, after sharing with its neighbours, three
// axis edges (twelve, each shared by four cells), six face diagonals (**both** diagonals of each
// of six faces, each shared by two cells) and four body diagonals (**all four**, its own). With
// stiffnesses ka, kf and kb for the three kinds and the volume constraints' bulk modulus Kv
// (the K of `volume_compliance_for`, which adds to both C11 and C12 and nothing to C44), the
// cubic constants are
//
//     C11 = (ka + 2 kf + 4 kb / 3) / h + Kv
//     C12 = (     kf + 4 kb / 3) / h + Kv
//     C44 = (     kf + 4 kb / 3) / h            (C12 - Kv = C44: Cauchy's relation, central forces)
//
// The lattice is isotropic when C11 - C12 = 2 C44, which is ka = kf + 8 kb / 3, and its shear
// modulus is then C44. Two things follow.
//
//   - **One compliance for every edge cannot be isotropic**: ka = kf = kb = k gives
//     C11 - C12 = 2 k / h against 2 C44 = 14 k / 3h, a Zener ratio of 7/3. The shear modulus along
//     the axes is 7k / 3h and across the diagonals k / h. What one number can do is put the *mean*
//     over the five independent shears, (3 * 7/3 + 2 * 1) / 5 = 9/5 of k / h, on the material's
//     shear modulus mu: **a = 9 / (5 mu h)**, an edge coefficient of 5 mu / 9. That is the rule
//     tissue's declared energy calibrates by (its edges sum to 15/2 of mu V0 a cell, as these do),
//     and it is `edge_compliance_for`. The coefficient tissue.md offered as the candidate, 5 mu /
//     2, is the same rule on a different mesh: the axis edge of the Kuhn mesh alone, which has one
//     diagonal a face and one a cell. This lattice has every one, so its single coefficient is
//     **9/2 times smaller**.
//   - **One compliance per kind can**: kf = kb = 3 mu h / 7 and ka = 11 mu h / 7, which is
//     `lattice_edge_compliance_for` and what the patch test measures to be the authored material
//     at every cell size. (kf = kb is a choice; the isotropic family has one free ratio.)
//
// And the edge of a block is not the middle of it. The counts above are per cell, so an axis edge
// on a face carries half an interior one's stiffness and one on the block's own edge a quarter;
// a builder that gives every edge the same number leaves a skin as stiff as the interior's share
// of four cells, and the block's modulus then depends on how many cells it was cut into. The
// builder's per-kind form (`build_lattice_volume` taking a `LatticeEdgeCompliance`, soft_body.h)
// scales each edge's compliance by the cells that share it; its one-number form does not, and is
// unchanged.
//
// **Which mu.** The authored stiffness is a Young's modulus E, and the lattice's bulk modulus is
// the volume constraints' Kv = (E / 3) p / (1 - p) *plus* the edges' own 5 mu / 3 (a central-force
// network has Poisson's ratio 1/4 by itself; `volume_compliance_for` does not subtract that share,
// tissue's cage does). So mu is the root of E = 9 K mu / (3 K + mu) with K = Kv + 5 mu / 3:
//
//     5 mu^2 + (3 Kv - 2 E) mu - E Kv = 0
//
// which runs from mu = 2E/5 with no volume preservation (Poisson's ratio 1/4, the edges alone)
// to E/3 at preservation 1 (incompressible), 0.354 E at the default 0.8. With that mu the built
// lattice's Young's modulus is the authored stiffness, which is what the patch test pulls on.
//
// **What the paragraph above this section got wrong.** "An edge compliance of 1e-4 is a Young's
// modulus of 175 kPa at the same cell" reads an edge as a rod of the cell's cross-section,
// a = 1 / (E h). That is the axis edges alone. Counting the diagonals, 1e-4 at 5.71 cm is a mean
// shear modulus of 315 kPa, and with E19's hand-tuned 1e-8 volume compliance a Young's modulus of
// about 810 kPa on the mean and 480 kPa pulled along an axis; `edge_compliance_for` at 175 kPa and
// that cell is 4.5 to 5.4 times 1e-4, by the preservation (C51's cases hold the factor). The
// hand-tuned numbers and the plan's default were not the same material.

// What an edge that holds nothing gets, as `k_volume_compliance_none` is for a volume.
inline constexpr f32 k_edge_compliance_none = 1.0e6f;

namespace detail {

// A square root the compiler can fold, in double: Newton's iteration from above, a fixed count, so
// every toolchain computes the same bits and no C library is asked (a compliance decides bytes).
// For x in [1/4, 16], which is all `edge_shear_share` gives it.
constexpr f64 edge_sqrt(f64 x) noexcept {
  f64 root = 4.0;
  for (u32 i = 0; i < 12; ++i)
    root = 0.5 * (root + x / root);
  return root;
}

}  // namespace detail

// mu / E for the lattice: the edges' shear modulus as a share of the authored stiffness, the root
// derived above. `preservation` as `volume_compliance_for` reads it; at or below 0 the volume
// constraints hold nothing and the share is 2/5, at or above 1 it is 1/3.
constexpr f64 edge_shear_share(f32 preservation) noexcept {
  if (!(preservation > 0.0f)) return 0.4;
  if (preservation >= 1.0f) return 1.0 / 3.0;
  // With Kv = (E / 3) p / (1 - p) the quadratic is 5 (1-p) m^2 + (3p - 2) m - p / 3 = 0 in
  // m = mu / E. The root is written the way that does not cancel on each side of p = 2/3.
  const f64 p = static_cast<f64>(preservation);
  const f64 b = 3.0 * p - 2.0;
  const f64 root = detail::edge_sqrt(b * b + (20.0 / 3.0) * p * (1.0 - p));
  if (b < 0.0) return (root - b) / (10.0 * (1.0 - p));
  return (2.0 * p / 3.0) / (root + b);
}

// One compliance for every edge of a lattice of cubic cells of side `cell_size_m`: the mean
// calibration, a = 9 / (5 mu h). It makes the lattice's mean shear modulus the material's and
// leaves the Zener ratio of 7/3 and the stiff skin described above; a lattice that should *be*
// the material takes `lattice_edge_compliance_for`. Compliance goes as **1 / h** at a fixed
// material (the volume one goes as h^3).
constexpr f32 edge_compliance_for(f32 preservation, f32 cell_size_m,
                                  f32 stiffness_pa = k_default_stiffness_pa) noexcept {
  if (!(cell_size_m > 0.0f) || !(stiffness_pa > 0.0f)) return k_edge_compliance_none;
  const f64 shear = edge_shear_share(preservation) * static_cast<f64>(stiffness_pa);
  const f64 compliance = 9.0 / (5.0 * shear * static_cast<f64>(cell_size_m));
  return compliance > static_cast<f64>(k_edge_compliance_none) ? k_edge_compliance_none
                                                               : static_cast<f32>(compliance);
}

// One compliance per kind of edge, for an edge in the lattice's interior (the per-kind builder
// scales the ones on its boundary). 12 bytes; a builder's argument, kept per nothing.
struct LatticeEdgeCompliance {
  f32 axis = 0.0f;           // along a cell's side, length h
  f32 face_diagonal = 0.0f;  // across a cell's face, length h * sqrt(2)
  f32 body_diagonal = 0.0f;  // through a cell, length h * sqrt(3)
};

// The isotropic calibration: axis 7 / (11 mu h), both diagonals 7 / (3 mu h). Guards as
// `edge_compliance_for`, every kind alike.
constexpr LatticeEdgeCompliance lattice_edge_compliance_for(
    f32 preservation, f32 cell_size_m, f32 stiffness_pa = k_default_stiffness_pa) noexcept {
  const f32 none = k_edge_compliance_none;
  if (!(cell_size_m > 0.0f) || !(stiffness_pa > 0.0f))
    return LatticeEdgeCompliance{none, none, none};
  const f64 shear = edge_shear_share(preservation) * static_cast<f64>(stiffness_pa);
  const f64 unit = 1.0 / (shear * static_cast<f64>(cell_size_m));
  const f64 axis = (7.0 / 11.0) * unit;
  const f64 diagonal = (7.0 / 3.0) * unit;
  const f64 cap = static_cast<f64>(none);
  return LatticeEdgeCompliance{axis > cap ? none : static_cast<f32>(axis),
                               diagonal > cap ? none : static_cast<f32>(diagonal),
                               diagonal > cap ? none : static_cast<f32>(diagonal)};
}

// --- the budget report (ADR-0029 decision 1) -------------------------------------------------
//
// What `World::step` measured and what the tier logic above this module acts on. The ambient
// overrun is the actionable number: the tiers demote ambient volumes farthest-first until it is
// zero. A hero overrun is a content problem — the hero is never demoted by the budget — so it is
// reported separately rather than folded into one figure that would invite the wrong response.
struct SoftBodyBudget {
  f32 ambient_ms = 0.0f;  // wall clock in the backend's soft-body phase, ambient volumes' share
  f32 hero_ms = 0.0f;     // the same for the volume flagged `hero`, if there is one
  f32 ambient_over_ms = 0.0f;  // how far past k_deformable_ambient_budget_ms; 0 when inside
  f32 hero_over_ms = 0.0f;     // how far past k_deformable_hero_budget_ms; 0 when inside
  u32 hero_count = 0;          // volumes flagged hero. More than one is an authoring error
  // The most sweeps any cage's strain clamp needed last step, and whether one of them ran out of
  // them. The clamp is a projection that sweeps until nothing is outside the limit, so this is
  // how hard the limit is being fought: 1 is a cage inside its material, and a cage that keeps
  // hitting the cap is one whose press is driving it past what the limit permits and whose cost
  // is a multiple of its edge count every tick. It is in the budget report rather than in a log
  // because it is a cost, and the tick that pays it is the one the budget is about.
  u32 strain_clamp_sweeps = 0;
  bool strain_clamp_saturated = false;
  bool over_budget = false;  // either overrun is non-zero
};

}  // namespace engine::physics
