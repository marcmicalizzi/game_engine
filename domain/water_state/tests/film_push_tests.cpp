// The film's push held to its bytes at its edge values (W292;
// docs/experiments/film-push-forms.md, "The branch-free form"). A small grid holding every edge
// the push meets is stepped and its state hash
// pinned: taken with the push's branching form at 14c62071b, and given to the bit by the two forms
// W292 measured and did not keep (both sides' push with the fall clamped at zero, whose side that
// does not fall returns +0; and that with one branch a face skipping where both sides are +0 by
// construction). The form in the tree since W308 (2026-12-22), one push a face taken through a
// select of +0, is held to it. Another form gives this hash, or says which bytes it moves and why.
// A -0 returned by the push anywhere could not move it: no face's momentum flux is ever -0, so
// x - (-0) is x there (docs/experiments/film-push-forms.md). The case holds the push's bits, not
// the sign of a zero.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <vector>

using namespace engine;

namespace {

constexpr u32 k_nx = 6;
constexpr u32 k_ny = 4;

// Beds, m, row y = 0 first. Row 0: a flat face whose beds are +0 and -0 (a fall of +0 one way and
// -0 the other, which the branching form never passes to the push: both its comparisons are
// false), a fall of 0.1 under the cap of one cell's width (0.25 m), a fall of 0.5 past it, a flat
// top, and a fall of 0.9 past it. Row 1 the same beds under a lake at rest, so the faces
// between rows 0 and 1 are flat. Row 2 a plane falling 0.07 a cell to the west. Row 3 risers and
// flats, so the faces between rows 2 and 3 fall both ways.
constexpr f64 k_bed[k_ny][k_nx] = {
    {0.0, -0.0, 0.1, 0.6, 0.6, 1.5},
    {0.0, -0.0, 0.1, 0.6, 0.6, 1.5},
    {0.05, 0.12, 0.19, 0.26, 0.33, 0.40},
    {0.4, 0.4, 0.05, 0.05, 0.9, 0.9},
};

// Depths, m. Row 0: wet over the +0/-0 face, a dry higher cell beside a wet lower one, a wet higher
// cell over a dry lower one past the cap, a dry flat cell, a film past the cap over a dry cell.
// Row 1: a lake at rest at 0.65 m, its last cell a dry island. Row 2: a sheet 2 cm deep down the
// plane. Row 3: depths of zero on either side of a riser, and water over both.
constexpr f64 k_depth[k_ny][k_nx] = {
    {0.3, 0.3, 0.0, 0.05, 0.0, 0.02},
    {0.65, 0.65, 0.55, 0.05, 0.05, 0.0},
    {0.02, 0.02, 0.02, 0.02, 0.02, 0.02},
    {0.0, 0.1, 0.5, 0.0, 0.0, 0.3},
};

// Momenta, m^2/s: zeros of both signs where the water stands, the sheet moving down its plane.
constexpr f64 k_hu[k_ny][k_nx] = {
    {0.0, -0.0, 0.0, 0.01, 0.0, -0.0},
    {-0.0, 0.0, -0.0, 0.0, -0.0, 0.0},
    {-0.005, -0.005, -0.005, -0.005, -0.005, -0.005},
    {0.0, 0.02, -0.0, 0.0, 0.0, -0.01},
};
constexpr f64 k_hv[k_ny][k_nx] = {
    {-0.0, 0.0, 0.0, -0.0, 0.0, 0.0},
    {0.0, -0.0, 0.0, 0.0, 0.0, -0.0},
    {0.0, 0.0, -0.0, 0.0, 0.0, 0.0},
    {0.0, -0.01, 0.0, -0.0, 0.0, 0.02},
};

// The hash of the state after k_steps steps under the branching form (14c62071b). GCC and Clang
// must give the same (ADR-0035); only MSVC has shown it so far.
constexpr u32 k_steps = 24;
constexpr u64 k_branching_hash = 8098017015664784808ull;  // MSVC 14.51, 2026-12-07 (W292)

}  // namespace

TEST_CASE("water_state: the film's push at its edge values gives the branching form's bytes") {
  water_state::Config config;
  config.nx = k_nx;
  config.ny = k_ny;
  config.cell_m = 0.25;
  water_state::Solver solver(config);
  std::vector<f64> bed(solver.cell_count());
  std::vector<f64> manning(solver.cell_count(), 0.03);
  for (u32 y = 0; y < k_ny; ++y) {
    for (u32 x = 0; x < k_nx; ++x) {
      const u32 i = solver.index(x, y);
      bed[i] = k_bed[y][x];
      solver.depth()[i] = k_depth[y][x];
      solver.momentum_x()[i] = k_hu[y][x];
      solver.momentum_y()[i] = k_hv[y][x];
    }
  }
  water_state::Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  for (u32 s = 0; s < k_steps; ++s) REQUIRE(solver.step(in, 0.004) > 0.0);
  const u64 hash = solver.state_hash();
  if (hash != k_branching_hash)
    MESSAGE("replacement: constexpr u64 k_branching_hash = " << hash << "ull;");
  CHECK(hash == k_branching_hash);
}
