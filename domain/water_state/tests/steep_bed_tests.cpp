// The reference on a steep bed (roadmap W260; docs/experiments/steep-slope-form.md, section 7's
// cases 1 to 3 and "The mend"). The study found that the hydrostatic reconstruction drives a sheet
// on a plane by g dz (h - dz / 2) a cell, and by g h^2 / 2 under a sheet thinner than the bed's
// fall dz across a cell, where the plane drives it by g h dz. These cases measure that and hold the
// mend: the still lake on a steep bank, the uniform sheet at six slopes against Manning's normal
// depth (its discharge through a source and through W251's flux edge), and a dam break down a
// frictionless slope, held against its own equations' exact solution and reported against the
// steep-slope form's.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;

// ---- case 1: still water against a steep bank ------------------------------------------------

struct Rest {
  u32 moved = 0;       // cells whose depth or momentum moved by a bit
  u32 wet_dry = 0;     // dry cells that are no longer exactly dry
  f64 drift = 0.0;     // the wet surface's largest departure from where it started, m
  f64 fastest = 0.0;   // m/s
  f64 roundoff = 0.0;  // m^3
};

// A lake of level `eta` in a basin whose two banks rise at 45 degrees, one cell of 0.25 m a cell
// (x from column 16, y from row 12), and a dry steep slope beyond the shore up to 12 m. `rise` is
// the bank's step: 0.25 (a binary fraction) or a step no binary fraction holds.
Rest run_rest(f64 rise, f64 eta) {
  Config config;
  config.nx = 64;
  config.ny = 24;
  config.cell_m = 0.25;
  config.gravity = k_g;
  Solver solver(config);
  std::vector<f64> bed(solver.cell_count());
  std::vector<f64> before(solver.cell_count());
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const f64 bx = x >= 16 ? static_cast<f64>(x - 15) * rise : 0.0;
      const f64 by = y >= 12 ? static_cast<f64>(y - 11) * rise : 0.0;
      const f64 z = bx > by ? bx : by;
      const u32 i = solver.index(x, y);
      bed[i] = z;
      const f64 h = eta - z;
      solver.depth()[i] = h > 0.0 ? h : 0.0;
      before[i] = solver.depth()[i];
    }
  }
  Inputs in;
  in.bed_m = bed;
  solver.advance(in, 20.0);
  Rest r;
  for (u32 i = 0; i < solver.cell_count(); ++i) {
    const f64 h = solver.depth()[i];
    if (h != before[i] || solver.momentum_x()[i] != 0.0 || solver.momentum_y()[i] != 0.0) ++r.moved;
    if (before[i] == 0.0 && h != 0.0) ++r.wet_dry;
    if (before[i] > 0.0) {
      const f64 d = std::fabs(h + bed[i] - eta);
      r.drift = d > r.drift ? d : r.drift;
    }
    r.fastest = solver.speed()[i] > r.fastest ? solver.speed()[i] : r.fastest;
  }
  r.roundoff = solver.ledger().roundoff_m3;
  return r;
}

// ---- case 2: a uniform sheet down a plane ----------------------------------------------------

struct Sheet {
  f64 normal = 0.0;     // Manning's normal depth, (q n / sqrt(s))^(3/5), m
  f64 depth = 0.0;      // the settled mean depth over the reach's middle third, m
  f64 discharge = 0.0;  // the cells' mean momentum there, m^2/s
  f64 outflow = 0.0;    // what left through the open end over the last 10 s, per metre and second
  f64 inflow = 0.0;     // what came in through the west edge over the same 10 s, the same units
  u64 steps = 0;
};

// A plane 20 m long at gradient s, cells of `cell` m in one row, Manning's n everywhere. The
// discharge q enters as a source over the first cell behind a closed wall, so the faces carry
// exactly q once the reach has settled and no cell is held: a held cell under subcritical water
// gives whatever the scheme draws from it (the study, section 3). With `through_edge` it enters
// through a flux edge on the west instead (W251), whose ghost keeps the characteristic leaving
// the edge cell: an edge built for a subcritical inflow, met here by a supercritical one. The
// water leaves through an open end. The steps are a 60 Hz tick's at 0.25 m, halved with the cell
// (the reference's stable step is longer on every row here), so the error is measured at a fixed
// ratio of the step to the cell, as the live water steps.
Sheet run_sheet(f64 s, f64 q, f64 n, f64 cell, bool through_edge = false) {
  constexpr f64 length = 20.0;
  Config config;
  config.nx = static_cast<u32>(length / cell + 0.5);
  config.ny = 1;
  config.cell_m = cell;
  config.gravity = k_g;
  config.edges.east = Edge::open;
  if (through_edge) config.edges.west = Edge::flux;
  Solver solver(config);
  const u32 nx = config.nx;
  std::vector<f64> bed(nx), manning(nx, n), source(nx, 0.0);
  Sheet r;
  r.normal = std::pow(q * n / std::sqrt(s), 0.6);
  for (u32 x = 0; x < nx; ++x) {
    bed[x] = -s * cell * static_cast<f64>(x);
    solver.depth()[x] = r.normal;
    solver.momentum_x()[x] = x == 0 && !through_edge ? 0.0 : q;
  }
  Inputs in;
  if (through_edge)
    in.edge_discharge_m3_per_s[0] = q * cell;  // the edge is one cell long
  else
    source[0] = q / cell;
  in.bed_m = bed;
  in.manning = manning;
  in.source_m_per_s = source;
  const f64 cap = (1.0 / 60.0) * (cell / 0.25);
  const f64 settle = 6.0 * length / (q / r.normal) + 20.0;
  constexpr f64 window = 10.0;
  f64 t = 0.0;
  f64 out_at = 0.0;
  f64 in_at = 0.0;
  f64 marked_at = -1.0;
  while (t < settle + window) {
    if (marked_at < 0.0 && t >= settle) {
      out_at = solver.ledger().edge_out_m3[1];
      in_at = solver.ledger().edge_out_m3[0];
      marked_at = t;
    }
    const f64 dt = solver.step(in, cap);
    if (!(dt > 0.0)) break;
    t += dt;
    ++r.steps;
  }
  r.outflow = (solver.ledger().edge_out_m3[1] - out_at) / (t - marked_at) / cell;
  r.inflow = (in_at - solver.ledger().edge_out_m3[0]) / (t - marked_at) / cell;
  const u32 a = nx / 3;
  const u32 b = 2 * nx / 3;
  for (u32 x = a; x < b; ++x) {
    r.depth += solver.depth()[x];
    r.discharge += solver.momentum_x()[x];
  }
  r.depth /= static_cast<f64>(b - a);
  r.discharge /= static_cast<f64>(b - a);
  return r;
}

struct SheetRow {
  const char* name;
  f64 s;
  f64 q;
  f64 n;
};

// The study's rows (section 3's table) at 0.03, 0.10, 0.37 and 45 degrees, and 20 and 30 degrees
// at the forest stream's discharge, a smooth face's Manning: every row supercritical at its normal
// depth (Froude numbers 1.08 to 7.6), as a sheet on a smooth steep face is.
const SheetRow k_rows[] = {
    {"0.03", 0.03, 0.0286, 0.03},
    {"0.10", 0.10, 0.0286, 0.05},
    {"0.37", 0.37, 0.021, 0.05},
    {"20 deg", 0.36397023426620234, 0.0286, 0.03},
    {"30 deg", 0.57735026918962573, 0.0286, 0.025},
    {"45 deg", 1.0, 0.0286, 0.02},
};

// ---- case 3: a dam break down a frictionless slope -------------------------------------------

struct SlopeDam {
  f64 l1_own = 0.0;    // against the conventional equations' own solution, relative
  f64 l1_steep = 0.0;  // against the steep-slope form's, relative
  f64 front = 0.0;     // the farthest cell deeper than 1 mm, metres along the bed
  f64 front_own = 0.0;
  f64 front_steep = 0.0;
};

// A reservoir 0.1 m thick normal to the bed from 4 m up the bed to the dam, released at rest down
// a plane of angle theta with no friction, after 1.5 s. Both exact solutions are Ritter's in a
// frame moving down the bed (the study, case 3): the conventional equations' with gravity g, the
// vertical depth and the horizontal axis, in a frame accelerating at g tan(theta); the steep
// form's with gravity g cos(theta), the normal thickness and the along-bed axis, at g sin(theta).
// Measured where the reservoir's upstream end has not reached by then.
SlopeDam run_slope_dam(f64 theta, f64 cell) {
  constexpr f64 h0 = 0.1;
  constexpr f64 t = 1.5;
  const f64 c = std::cos(theta);
  const f64 s = std::sin(theta);
  const f64 tn = s / c;
  const f64 up = 4.0 * c;       // the reservoir's horizontal length
  const f64 length = 28.0 * c;  // to 24 m down the bed: the conventional front at 45 degrees
  Config config;
  config.nx = static_cast<u32>(length / cell + 0.5);
  config.ny = 1;
  config.cell_m = cell;
  config.gravity = k_g;
  config.edges.east = Edge::open;
  Solver solver(config);
  const u32 nx = config.nx;
  std::vector<f64> bed(nx);
  const f64 d0 = h0 / c;  // the reservoir's vertical depth
  for (u32 x = 0; x < nx; ++x) {
    const f64 px = (x + 0.5) * cell;
    bed[x] = -tn * px;
    solver.depth()[x] = px < up ? d0 : 0.0;
  }
  Inputs in;
  in.bed_m = bed;
  solver.advance(in, t);
  // The conventional solution in X = x - up (horizontal from the dam), vertical depth d.
  const f64 co = std::sqrt(k_g * d0);
  const f64 shift_o = 0.5 * k_g * tn * t * t;
  // The steep form's in xi = X / cos(theta) (along the bed), normal thickness h.
  const f64 cs = std::sqrt(k_g * h0 * c);
  const f64 shift_s = 0.5 * k_g * s * t * t;
  SlopeDam r;
  r.front_own = (shift_o + 2.0 * co * t) / c;
  r.front_steep = shift_s + 2.0 * cs * t;
  const f64 from_o = -up + shift_o + co * t;  // the upstream end's news, horizontally
  const f64 from_s = -up / c + shift_s + cs * t;
  f64 e_o = 0.0, n_o = 0.0, e_s = 0.0, n_s = 0.0;
  for (u32 x = 0; x < nx; ++x) {
    const f64 X = (x + 0.5) * cell - up;
    const f64 d = solver.depth()[x];
    if (d > 0.001) r.front = X / c;
    if (X >= from_o) {
      const f64 rel = X - shift_o;
      f64 exact = 0.0;
      if (rel <= -co * t)
        exact = d0;
      else if (rel <= 2.0 * co * t)
        exact = (2.0 * co - rel / t) * (2.0 * co - rel / t) / (9.0 * k_g);
      e_o += std::fabs(d - exact);
      n_o += exact;
    }
    const f64 xi = X / c;
    if (xi >= from_s) {
      const f64 rel = xi - shift_s;
      f64 exact = 0.0;
      if (rel <= -cs * t)
        exact = h0;
      else if (rel <= 2.0 * cs * t)
        exact = (2.0 * cs - rel / t) * (2.0 * cs - rel / t) / (9.0 * k_g * c);
      e_s += std::fabs(d * c - exact);
      n_s += exact;
    }
  }
  r.l1_own = e_o / n_o;
  r.l1_steep = e_s / n_s;
  return r;
}

// ---- the push's cap: risers taller than a cell (ADR-0086) -----------------------------------

// A lake of level `eta` over a bed of stairs in x and in y, 0.25 m cells, each riser `rise` high
// inside one face and four cells of tread: a riser of 0.75 m is three cells' width, past the
// push's cap. The treads under the level are wet on both sides of their risers; the ones above it
// are dry, a shoreline at a riser.
Rest run_stairs(f64 rise, f64 eta) {
  Config config;
  config.nx = 48;
  config.ny = 24;
  config.cell_m = 0.25;
  config.gravity = k_g;
  Solver solver(config);
  std::vector<f64> bed(solver.cell_count());
  std::vector<f64> before(solver.cell_count());
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const f64 bx = static_cast<f64>(x / 4) * rise;
      const f64 by = static_cast<f64>(y / 4) * rise;
      const f64 z = bx > by ? bx : by;
      const u32 i = solver.index(x, y);
      bed[i] = z;
      const f64 h = eta - z;
      solver.depth()[i] = h > 0.0 ? h : 0.0;
      before[i] = solver.depth()[i];
    }
  }
  Inputs in;
  in.bed_m = bed;
  solver.advance(in, 20.0);
  Rest r;
  for (u32 i = 0; i < solver.cell_count(); ++i) {
    const f64 h = solver.depth()[i];
    if (h != before[i] || solver.momentum_x()[i] != 0.0 || solver.momentum_y()[i] != 0.0) ++r.moved;
    if (before[i] == 0.0 && h != 0.0) ++r.wet_dry;
    if (before[i] > 0.0) {
      const f64 d = std::fabs(h + bed[i] - eta);
      r.drift = d > r.drift ? d : r.drift;
    }
    r.fastest = solver.speed()[i] > r.fastest ? solver.speed()[i] : r.fastest;
  }
  r.roundoff = solver.ledger().roundoff_m3;
  return r;
}

struct Brink {
  f64 fastest = 0.0;  // the fastest cell after the first tick, m/s
  u64 steps = 0;      // the steps the tick took
  f64 fall_dt = 0.0;  // the stable step after a second, s
};

// A film `film` m deep at rest on a plateau `riser` m above a dry floor, the riser inside one face
// of 0.25 m cells, one row of 16 cells, the plateau the western half: one 60 Hz tick, then on to a
// second.
Brink run_brink(f64 riser, f64 film) {
  Config config;
  config.nx = 16;
  config.ny = 1;
  config.cell_m = 0.25;
  config.gravity = k_g;
  Solver solver(config);
  std::vector<f64> bed(solver.cell_count());
  for (u32 x = 0; x < config.nx; ++x) {
    bed[x] = x < 8 ? riser : 0.0;
    solver.depth()[x] = x < 8 ? film : 0.0;
  }
  Inputs in;
  in.bed_m = bed;
  Brink r;
  r.steps = solver.advance(in, 1.0 / 60.0);
  for (u32 i = 0; i < solver.cell_count(); ++i)
    r.fastest = solver.speed()[i] > r.fastest ? solver.speed()[i] : r.fastest;
  solver.advance(in, 1.0 - 1.0 / 60.0);
  r.fall_dt = solver.stable_step();
  return r;
}

}  // namespace

TEST_CASE("water_state: a lake at rest against a steep bank stays exactly at rest") {
  // Case 1. The banks rise one cell's width a cell, 45 degrees, and the slope above the shore is
  // dry up to 12 m. Where every height is a binary fraction not one bit of depth or momentum may
  // move in 20 s (the bounds of the lakes in water_state_tests.cpp); over a bank whose step no
  // binary fraction holds, the surface stays within 1e-13 m and no speed passes 1e-11 m/s. The
  // dry slope stays dry to the bit in both.
  const Rest exact = run_rest(0.25, 1.0);
  const Rest inexact = run_rest(0.2371, 0.9137);
  MESSAGE("steep bank, binary fractions: moved " << exact.moved << ", dry cells wetted "
                                                 << exact.wet_dry);
  MESSAGE("steep bank, inexact: surface drift " << inexact.drift << " m, fastest "
                                                << inexact.fastest << " m/s, dry cells wetted "
                                                << inexact.wet_dry);
  CHECK(exact.moved == 0u);
  CHECK(exact.wet_dry == 0u);
  CHECK(exact.roundoff == 0.0);
  CHECK(inexact.drift <= 1e-13);
  CHECK(inexact.fastest <= 1e-11);
  CHECK(inexact.wet_dry == 0u);
}

TEST_CASE("water_state: a uniform sheet runs down a plane at Manning's normal depth") {
  // Case 2, the conventional form. Bound: the settled depth within 5 % of Manning's normal depth at
  // 0.25 m cells (ADR-0083's retirement bound, max(0.05 E, 1 mm), whose 5 % binds at these
  // depths), the error falling with the cell at an order of at least 0.5 from 0.25 to 0.125 m, the
  // discharge in the cells' momentum within 1 % of q (a subcritical sheet can carry its discharge
  // by the flux's diffusion instead, the study's rough row), and what leaves the open end within
  // 0.5 % of q (the reach settled). Before W260's mend the reconstruction settled these rows 3.0,
  // 11, 63, 68, 97 and 140 % deep at 0.25 m (msvc-debug, 2026-12-03); with it 0.21 to 1.9 %, which
  // is the implicit friction's lag at this step and halves with it (docs/experiments/
  // steep-slope-form.md, "The cases, before and after").
  for (const SheetRow& row : k_rows) {
    const Sheet coarse = run_sheet(row.s, row.q, row.n, 0.25);
    const Sheet fine = run_sheet(row.s, row.q, row.n, 0.125);
    const f64 e_coarse = std::fabs(coarse.depth / coarse.normal - 1.0);
    const f64 e_fine = std::fabs(fine.depth / fine.normal - 1.0);
    const f64 order = std::log2(e_coarse / e_fine);
    MESSAGE("sheet at " << std::string(row.name) << ": normal " << coarse.normal * 1000.0
                        << " mm; settled " << coarse.depth * 1000.0 << " and "
                        << fine.depth * 1000.0 << " mm at 0.25 and 0.125 m (" << e_coarse * 100.0
                        << " and " << e_fine * 100.0 << " %, order " << order
                        << "); discharge in the cells " << coarse.discharge << ", out "
                        << coarse.outflow << " of " << row.q << " m^2/s; " << coarse.steps
                        << " and " << fine.steps << " steps");
    CHECK(e_coarse <= 0.05);
    CHECK(order >= 0.5);
    CHECK(std::fabs(coarse.discharge / row.q - 1.0) <= 0.01);
    CHECK(std::fabs(coarse.outflow / row.q - 1.0) <= 0.005);
  }
  // The same rows with the discharge entering through W251's flux edge (2026-12-05), as the row
  // asks, held to the same bounds and what the edge took in to the outflow's: the edge is built
  // for a subcritical inflow (its ghost keeps the edge cell's outgoing characteristic), and every
  // row here comes in supercritical.
  for (const SheetRow& row : k_rows) {
    const Sheet coarse = run_sheet(row.s, row.q, row.n, 0.25, true);
    const Sheet fine = run_sheet(row.s, row.q, row.n, 0.125, true);
    const f64 e_coarse = std::fabs(coarse.depth / coarse.normal - 1.0);
    const f64 e_fine = std::fabs(fine.depth / fine.normal - 1.0);
    MESSAGE("sheet at " << std::string(row.name) << " through the flux edge: settled "
                        << coarse.depth * 1000.0 << " and " << fine.depth * 1000.0 << " mm ("
                        << e_coarse * 100.0 << " and " << e_fine * 100.0
                        << " %); discharge in the cells " << coarse.discharge << ", in "
                        << coarse.inflow << ", out " << coarse.outflow << " of " << row.q
                        << " m^2/s");
    CHECK(e_coarse <= 0.05);
    CHECK(std::log2(e_coarse / e_fine) >= 0.5);
    CHECK(std::fabs(coarse.discharge / row.q - 1.0) <= 0.01);
    CHECK(std::fabs(coarse.inflow / row.q - 1.0) <= 0.005);
    CHECK(std::fabs(coarse.outflow / row.q - 1.0) <= 0.005);
  }
  // The rough row beside them, reported: a steep stream as the engine's resistance law has it
  // (Ferguson's, 20 l/s in 0.7 m at 40 % over a 0.3 m D84, 9 cm deep), given as the Manning
  // coefficient that gives the same uniform depth (the study, section 3), subcritical at Froude
  // 0.34. Its bound is the friction law's step (ADR-0084's work list, step 4).
  const f64 q = 0.02 / 0.7;
  const f64 n = std::pow(0.09, 2.0 / 3.0) * std::sqrt(0.40) / (q / 0.09);
  const Sheet rough = run_sheet(0.40, q, n, 0.25);
  const Sheet rough_fine = run_sheet(0.40, q, n, 0.125);
  MESSAGE("rough sheet at 0.40, n " << n << ": normal " << rough.normal * 1000.0 << " mm; settled "
                                    << rough.depth * 1000.0 << " and " << rough_fine.depth * 1000.0
                                    << " mm at 0.25 and 0.125 m; discharge in the cells "
                                    << rough.discharge << ", out " << rough.outflow << " of " << q
                                    << " m^2/s");
}

TEST_CASE("water_state: a dam break down a frictionless slope keeps to its own equations") {
  // Case 3: the conventional equations' scheme against its own equations' exact solution (the
  // scheme's error, held) and against the steep-slope form's (the form's: the conventional front
  // runs 1 / cos^2 faster horizontally; reported, the work list's step 5, ADR-0084, and this case
  // is its "before"), at 10, 30 and 45 degrees and two cells. The bounds, set from the measured
  // L1 (2026-12-03): at 0.025 m at most 0.12, where the push gives 0.022, 0.067 and 0.102 and the
  // reconstruction alone 0.21 at 30 degrees and 0.63 at 45; and an order of at least 0.7 from
  // 0.05 to 0.025 m, where the push gives 0.89 to 0.91 and the reconstruction alone 0.67 at 45.
  constexpr f64 k_degree = 3.14159265358979323846 / 180.0;
  for (const f64 deg : {10.0, 30.0, 45.0}) {
    const SlopeDam coarse = run_slope_dam(deg * k_degree, 0.05);
    const SlopeDam fine = run_slope_dam(deg * k_degree, 0.025);
    MESSAGE("slope dam at " << deg << " deg: L1 against its own equations " << coarse.l1_own << ", "
                            << fine.l1_own << "; against the steep form " << coarse.l1_steep << ", "
                            << fine.l1_steep << "; front " << coarse.front << ", " << fine.front
                            << " m along the bed, exact " << coarse.front_own << " (own), "
                            << coarse.front_steep << " (steep form)");
    CHECK(fine.l1_own <= 0.12);
    CHECK(std::log2(coarse.l1_own / fine.l1_own) >= 0.7);
  }
}

TEST_CASE(
    "water_state: a film at a riser taller than a cell gains at most the capped push a tick") {
  // ADR-0086: the push's fall is capped at one cell's width. A 1 cm film at rest on a plateau over
  // a riser of 10 m (40 cells' width) and of 2.5 m (10) inside one face. The brink cell's first
  // tick from rest takes one step (the stable step at rest is 0.45 x 0.25 / (2 sqrt(g h)), 0.18 s,
  // longer than the tick), in which its momentum gains dt/dx times the capped push, at most
  // g h dx, plus the dam break's own pressure across the face, g h^2 / 4 (the central-upwind flux
  // against a dry side gives half the reconstructed pressure), while the cell loses under 1 % of
  // its depth over the brink. So its speed after the tick is at most g dt (1 + h / (4 dx)) / 0.99,
  // 1.02 g dt, and the bound is 1.1 g dt, 0.180 m/s. Uncapped, the push gains g dt dz / dx:
  // 6.5 m/s over the 10 m riser and 1.6 over the 2.5 m one. The fastest is taken over every cell,
  // and the floor cell the brink wets in the same step reads sqrt(g h) / 2 by the same flux,
  // (g h^2 / 4) / (c h / 2), about 0.157 m/s for 1 cm whatever the cap does: 87 % of the bound, so
  // the bound is not to be tightened under that.
  const f64 tick = 1.0 / 60.0;
  const f64 bound = 1.1 * k_g * tick;
  for (const f64 riser : {10.0, 2.5}) {
    const Brink b = run_brink(riser, 0.01);
    MESSAGE("film over a " << riser << " m riser: fastest " << b.fastest << " m/s after one tick ("
                           << b.steps << " step), bound " << bound << "; the stable step after 1 s "
                           << b.fall_dt << " s");
    CHECK(b.steps == 1u);
    CHECK(b.fastest <= bound);
  }
}

TEST_CASE("water_state: still water over stairs of risers taller than a cell stays at rest") {
  // ADR-0086's check that the cap leaves a lake at rest exact. Over a riser past the cap a lake's
  // surface is level, so the lower cell is deeper than the higher by the whole riser, more than the
  // capped fall: the push's two limits are then both the fall and its terms are zero to the bit,
  // as on every lake. Held to the steep bank's bounds (above): not a bit moved where every height
  // is a binary fraction (risers of 0.75 m, three cells), the surface within 1e-13 m and no speed
  // over 1e-11 m/s over risers no binary fraction holds (0.6371 m), the dry treads above the level
  // dry to the bit in both.
  const Rest exact = run_stairs(0.75, 2.0);
  const Rest inexact = run_stairs(0.6371, 1.9137);
  MESSAGE("stairs, binary fractions: moved " << exact.moved << ", dry cells wetted "
                                             << exact.wet_dry);
  MESSAGE("stairs, inexact: surface drift " << inexact.drift << " m, fastest " << inexact.fastest
                                            << " m/s, dry cells wetted " << inexact.wet_dry);
  CHECK(exact.moved == 0u);
  CHECK(exact.wet_dry == 0u);
  CHECK(exact.roundoff == 0.0);
  CHECK(inexact.drift <= 1e-13);
  CHECK(inexact.fastest <= 1e-11);
  CHECK(inexact.wet_dry == 0u);
}
