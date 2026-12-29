// Manning's friction taken fully implicitly over a step (roadmap W264; docs/subsystems/
// water_state.md, "The step", item 7; docs/experiments/steep-slope-form.md, "What is left"). The
// reference's default holds the speed in the friction at its value after transport, so a settled
// sheet's speed satisfies u (u + dt g s) = u_M^2 and runs short by about dt g s / 2u, which at the
// reference's own stable step is several percent. Config::friction_full_implicit takes the speed at
// the step's end, solved in closed form, so the drive and the friction balance exactly at any dt.
#include <core/math/deterministic.h>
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

struct Sheet {
  f64 normal = 0.0;     // Manning's normal depth, (q n / sqrt(s))^(3/5), m
  f64 depth = 0.0;      // the settled mean depth over the reach's middle third, m
  f64 discharge = 0.0;  // the cells' mean momentum there, m^2/s
  f64 outflow = 0.0;    // what left through the open end over the last 10 s, per metre, m^2/s
  f64 longest = 0.0;    // the longest step taken, s
  u64 steps = 0;
};

// steep_bed_tests.cpp's uniform sheet (a plane 20 m long at gradient s, one row of cells, q as a
// source over the first cell behind a wall, an open end), stepped at the reference's own stable
// step rather than a 60 Hz tick's, with the friction's form chosen.
Sheet run_sheet(f64 s, f64 q, f64 n, f64 cell, bool full_implicit) {
  constexpr f64 length = 20.0;
  Config config;
  config.nx = static_cast<u32>(length / cell + 0.5);
  config.ny = 1;
  config.cell_m = cell;
  config.gravity = k_g;
  config.edges.east = Edge::open;
  config.friction_full_implicit = full_implicit;
  Solver solver(config);
  const u32 nx = config.nx;
  std::vector<f64> bed(nx), manning(nx, n), source(nx, 0.0);
  Sheet r;
  r.normal = std::pow(q * n / std::sqrt(s), 0.6);
  for (u32 x = 0; x < nx; ++x) {
    bed[x] = -s * cell * static_cast<f64>(x);
    solver.depth()[x] = r.normal;
    solver.momentum_x()[x] = x == 0 ? 0.0 : q;
  }
  source[0] = q / cell;
  Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  in.source_m_per_s = source;
  const f64 settle = 6.0 * length / (q / r.normal) + 20.0;
  constexpr f64 window = 10.0;
  f64 t = 0.0;
  f64 out_at = 0.0;
  f64 marked_at = -1.0;
  while (t < settle + window) {
    if (marked_at < 0.0 && t >= settle) {
      out_at = solver.ledger().edge_out_m3[1];
      marked_at = t;
    }
    const f64 dt = solver.step(in, 1.0);  // the stable step rules: no row's is near a second
    if (!(dt > 0.0)) break;
    r.longest = dt > r.longest ? dt : r.longest;
    t += dt;
    ++r.steps;
  }
  r.outflow = (solver.ledger().edge_out_m3[1] - out_at) / (t - marked_at) / cell;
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

// steep_bed_tests.cpp's six rows: every one supercritical at its normal depth.
const SheetRow k_rows[] = {
    {"0.03", 0.03, 0.0286, 0.03},
    {"0.10", 0.10, 0.0286, 0.05},
    {"0.37", 0.37, 0.021, 0.05},
    {"20 deg", 0.36397023426620234, 0.0286, 0.03},
    {"30 deg", 0.57735026918962573, 0.0286, 0.025},
    {"45 deg", 1.0, 0.0286, 0.02},
};

}  // namespace

TEST_CASE("water_state: a uniform sheet stands at Manning's normal depth at the reference's step") {
  // The row's bound: the settled depth within 5 % of the normal depth at 0.25 m cells at the
  // reference's own stable step, with the friction fully implicit (W264); the discharge in the
  // cells within 1 % of q and what leaves the open end within 0.5 % (steep_bed_tests.cpp's). And
  // on every row the fully implicit form nearer the normal depth than the default form at the same
  // step, whose lag is printed beside it: a flag the step did not read would give the two the same
  // bytes and fail that check.
  for (const SheetRow& row : k_rows) {
    const Sheet full = run_sheet(row.s, row.q, row.n, 0.25, true);
    const Sheet lin = run_sheet(row.s, row.q, row.n, 0.25, false);
    const f64 e_full = std::fabs(full.depth / full.normal - 1.0);
    const f64 e_lin = std::fabs(lin.depth / lin.normal - 1.0);
    MESSAGE("sheet at " << std::string(row.name) << " at the stable step (up to "
                        << full.longest * 1000.0 << " ms): normal " << full.normal * 1000.0
                        << " mm; settled " << full.depth * 1000.0 << " mm fully implicit ("
                        << e_full * 100.0 << " %), " << lin.depth * 1000.0
                        << " mm linearly implicit (" << e_lin * 100.0
                        << " %); discharge in the cells " << full.discharge << ", out "
                        << full.outflow << " of " << row.q << " m^2/s; " << full.steps << " steps");
    CHECK(e_full <= 0.05);
    CHECK(e_full < e_lin);
    CHECK(std::fabs(full.discharge / row.q - 1.0) <= 0.01);
    CHECK(std::fabs(full.outflow / row.q - 1.0) <= 0.005);
  }
}

TEST_CASE("water_state: the fully implicit friction slows a flow and never reverses it") {
  // A uniform sheet on a flat bed between two open edges: transport leaves it exactly as it was
  // (every face sees two equal states), so one step is the friction alone. Stiff on purpose (1 cm
  // deep at 2 m/s under n = 1, dt g n^2 |u| / h^(4/3) far above 1). Each form against its closed
  // form: the default (hu)* / (1 + s), the fully implicit (hu)* / ((1 + sqrt(1 + 4 s)) / 2), both
  // to 1e-14 relative; the momentum kept its sign under both and was cut less by the fully
  // implicit form, which divides by the smaller number for every s > 0. On friction alone the
  // default is the exact integral at a fixed depth, so the fully implicit form is the further from
  // it (about 1/sqrt(s) kept against 1/s when stiff): it buys the settled balance, not this decay.
  constexpr f64 h = 0.01;
  constexpr f64 u = 2.0;
  constexpr f64 v = -0.5;
  constexpr f64 n = 1.0;
  f64 kept[2] = {0.0, 0.0};
  for (u32 form = 0; form < 2; ++form) {
    Config config;
    config.nx = 4;
    config.ny = 1;
    config.cell_m = 0.25;
    config.gravity = k_g;
    config.edges.west = Edge::open;
    config.edges.east = Edge::open;
    config.edges.south = Edge::open;
    config.edges.north = Edge::open;
    config.friction_full_implicit = form == 1;
    Solver solver(config);
    std::vector<f64> bed(4, 0.0), manning(4, n);
    for (u32 x = 0; x < 4; ++x) {
      solver.depth()[x] = h;
      solver.momentum_x()[x] = h * u;
      solver.momentum_y()[x] = h * v;
    }
    Inputs in;
    in.bed_m = bed;
    in.manning = manning;
    const f64 dt = solver.step(in, 0.01);
    REQUIRE(dt > 0.0);
    const f64 speed = std::sqrt(u * u + v * v);
    const f64 s = dt * k_g * n * n * speed / (h * det::exp(det::log(h) / 3.0));
    const f64 denom = form == 1 ? 0.5 * (1.0 + std::sqrt(1.0 + 4.0 * s)) : 1.0 + s;
    MESSAGE("form " << std::string(form == 1 ? "fully implicit" : "linearly implicit") << ": dt "
                    << dt << " s, s " << s << ", momentum kept "
                    << solver.momentum_x()[1] / (h * u));
    for (u32 x = 0; x < 4; ++x) {
      CHECK(solver.depth()[x] == h);
      CHECK(std::fabs(solver.momentum_x()[x] / (h * u / denom) - 1.0) <= 1e-14);
      CHECK(std::fabs(solver.momentum_y()[x] / (h * v / denom) - 1.0) <= 1e-14);
      CHECK(solver.momentum_x()[x] > 0.0);
      CHECK(solver.momentum_y()[x] < 0.0);
    }
    kept[form] = solver.momentum_x()[1];
  }
  CHECK(kept[1] > kept[0]);
}
