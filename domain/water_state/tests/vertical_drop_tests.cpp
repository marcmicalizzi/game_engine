// The reference over a vertical drop, against a laboratory drop (roadmap W299; docs/experiments/
// vertical-drop-cap.md, "The runs"). ADR-0086 caps the film's push at one cell's
// width from the ramp reading's failure at a riser, not from a measurement; this file runs the
// reference over a straight drop, a horizontal reach ending at a riser many cells tall above a
// horizontal floor, and sets what it computes beside what a free overfall and a straight drop are
// measured to do: the brink's depth (0.715 of the critical depth by theory, 0.71 measured, in
// Chanson's account citing Rouse 1936) and Rand's
// (1955) flow geometry below the drop as Chow (1959) gives it (a secondary account of a secondary
// account). What the depth-averaged equations can hold of those, and what they cannot, is on the
// page (vertical-drop-cap.md, "What the equations can hold at all"); here a quantity is asserted
// only where the committed code meets it, and the rest is printed. Every run is made under the
// three caps of the push's fall the page compares, as cases (W309, Config::push_cap_cells):
// ADR-0086's 45 degrees, 30 degrees and none.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_tick = 1.0 / 60.0;

// The long forms (cells of 0.0625 and 0.03125 m) run only when ENGINE_WATER_DROP_LONG_CASES is 1,
// through CTest so that its timeout ends them (docs/experiments/vertical-drop-cap.md, "The runs").
bool drop_long_cases() {
  bool on = false;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_WATER_DROP_LONG_CASES") == 0 && v != nullptr)
    on = std::string(v) == "1";
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_WATER_DROP_LONG_CASES");
  on = v != nullptr && std::string(v) == "1";
#endif
  return on;
}

// Rand's straight drop (1955) as Chow (1959) gives it, through a secondary page: with the drop
// number D = q^2 / (g h^3), the distance from the wall to where the nappe lands L_d / h =
// 4.30 D^0.27, the pool under the nappe y_p / h = 1.00 D^0.22, the depth where the nappe lands
// y_1 / h = 0.54 D^0.425, and the sequent depth y_2 / h = 1.66 D^0.27.
struct Rand {
  f64 drop_length = 0.0;
  f64 pool = 0.0;
  f64 toe = 0.0;
  f64 sequent = 0.0;
};

Rand rand_drop(f64 d_number, f64 h) {
  Rand r;
  r.drop_length = 4.30 * std::pow(d_number, 0.27) * h;
  r.pool = 1.00 * std::pow(d_number, 0.22) * h;
  r.toe = 0.54 * std::pow(d_number, 0.425) * h;
  r.sequent = 1.66 * std::pow(d_number, 0.27) * h;
  return r;
}

// The sequent depth of a depth y with discharge q a metre in a horizontal rectangular channel
// (Belanger): y / 2 (sqrt(1 + 8 F^2) - 1), F^2 = q^2 / (g y^3).
f64 sequent_of(f64 y, f64 q) {
  const f64 f2 = q * q / (k_g * y * y * y);
  return 0.5 * y * (std::sqrt(1.0 + 8.0 * f2) - 1.0);
}

struct Drop {
  f64 yc = 0.0;          // the critical depth (q^2 / g)^(1/3), m
  f64 q = 0.0;           // m^2/s
  f64 up = 0.0;          // the mean depth over the approach from 2 m to 6 m, m
  f64 brink = 0.0;       // the depth in the last cell above the riser, m
  f64 brink_face = 0.0;  // that depth carried linearly from the last two cells to the riser, m
  f64 pool = 0.0;        // the depth in the first cell below the riser, m
  f64 toe = 0.0;         // the mean depth from 10 m to 20 m below the riser, m
  f64 toe_q = 0.0;       // the cells' mean momentum there, m^2/s
  f64 resume = 0.0;      // the first cell centre below the riser within 5 % of `toe`, m
  f64 outflow = 0.0;     // what left through the open end over the last second, per metre, m^2/s
  f64 change = 0.0;      // the largest change of a cell's depth over the last tick, m
  u32 ticks = 0;         // the ticks taken to reach steady flow (or the cap)
  bool steady = false;
};

// A frictionless horizontal approach 10 m long at height h, a riser inside one face, and a
// horizontal frictionless floor 30 m long to an open end, one row of cells of `cell` m. The
// discharge enters as a source over the first cell behind a wall, so the approach comes to the
// riser subcritical and passes it at the critical depth the scheme makes there. Started at the
// critical depth and speed on the approach and dry below; stepped a 60 Hz tick at a time.
// Steady: the largest change of any cell's depth over a tick under 1e-6 of the critical depth for
// 120 ticks running, counted in ticks; the cap is 7,200 ticks (120 s of state time).
Drop run_drop(f64 yc_over_h, f64 h, f64 cell, f64 cap_cells) {
  constexpr f64 up_len = 10.0;
  constexpr f64 down_len = 30.0;
  Config config;
  config.nx = static_cast<u32>((up_len + down_len) / cell + 0.5);
  config.ny = 1;
  config.cell_m = cell;
  config.gravity = k_g;
  config.push_cap_cells = cap_cells;
  config.edges.east = Edge::open;
  Solver solver(config);
  const u32 nx = config.nx;
  const u32 nu = static_cast<u32>(up_len / cell + 0.5);  // cells of the approach
  Drop r;
  r.yc = yc_over_h * h;
  r.q = std::sqrt(k_g * r.yc * r.yc * r.yc);
  std::vector<f64> bed(nx), source(nx, 0.0);
  for (u32 x = 0; x < nx; ++x) {
    bed[x] = x < nu ? h : 0.0;
    solver.depth()[x] = x < nu ? r.yc : 0.0;
    solver.momentum_x()[x] = x < nu && x > 0 ? r.q : 0.0;
  }
  source[0] = r.q / cell;
  Inputs in;
  in.bed_m = bed;
  in.source_m_per_s = source;
  constexpr u32 cap = 7200;
  const f64 bound = 1e-6 * r.yc;
  std::vector<f64> last(nx);
  u32 quiet = 0;
  f64 out_at = 0.0;
  for (u32 t = 0; t < cap; ++t) {
    for (u32 x = 0; x < nx; ++x)
      last[x] = solver.depth()[x];
    out_at = solver.ledger().edge_out_m3[1];
    solver.advance(in, k_tick);
    f64 change = 0.0;
    for (u32 x = 0; x < nx; ++x) {
      const f64 d = std::fabs(solver.depth()[x] - last[x]);
      change = d > change ? d : change;
    }
    r.change = change;
    r.ticks = t + 1;
    quiet = change <= bound ? quiet + 1 : 0;
    if (quiet >= 120) {
      r.steady = true;
      break;
    }
  }
  r.outflow = (solver.ledger().edge_out_m3[1] - out_at) / k_tick / cell;
  const auto at = [&](f64 from_riser) { return nu + static_cast<u32>(from_riser / cell); };
  u32 n = 0;
  for (u32 x = static_cast<u32>(2.0 / cell); x < static_cast<u32>(6.0 / cell); ++x, ++n)
    r.up += solver.depth()[x];
  r.up /= static_cast<f64>(n);
  r.brink = solver.depth()[nu - 1];
  r.brink_face = 1.5 * solver.depth()[nu - 1] - 0.5 * solver.depth()[nu - 2];
  r.pool = solver.depth()[nu];
  n = 0;
  for (u32 x = at(10.0); x < at(20.0); ++x, ++n) {
    r.toe += solver.depth()[x];
    r.toe_q += solver.momentum_x()[x];
  }
  r.toe /= static_cast<f64>(n);
  r.toe_q /= static_cast<f64>(n);
  for (u32 x = nu; x < nx; ++x) {
    if (std::fabs(solver.depth()[x] / r.toe - 1.0) <= 0.05) {
      r.resume = (static_cast<f64>(x - nu) + 0.5) * cell;
      break;
    }
  }
  return r;
}

// One run's line: the reference beside the measured drop, every quantity a ratio to its measure.
void report(const char* grid, const char* cap, f64 yc_over_h, f64 h, const Drop& d) {
  const f64 dn = yc_over_h * yc_over_h * yc_over_h;
  const Rand m = rand_drop(dn, h);
  const f64 e0 = h + 1.5 * d.yc;  // the approach's energy over the floor, critical at the brink
  const f64 e1 = d.toe + d.q * d.q / (2.0 * k_g * d.toe * d.toe);
  const f64 e1_rand = m.toe + d.q * d.q / (2.0 * k_g * m.toe * m.toe);
  MESSAGE("drop yc/h " << yc_over_h << " (D " << dn << "), h " << h << " m, cell "
                       << std::string(grid) << " m, cap " << std::string(cap) << ": steady "
                       << d.steady << " after " << d.ticks << " ticks (last change " << d.change
                       << " m); approach " << d.up / d.yc << " yc; brink " << d.brink / d.yc
                       << " yc (to the riser " << d.brink_face / d.yc
                       << ", Chanson's account 0.715); pool " << d.pool << " m (Rand " << m.pool
                       << ", ratio " << d.pool / m.pool << "); toe " << d.toe << " m (Rand "
                       << m.toe << ", ratio " << d.toe / m.toe << "); its sequent "
                       << sequent_of(d.toe, d.q) << " m (Rand " << m.sequent << ", ratio "
                       << sequent_of(d.toe, d.q) / m.sequent << "); shallow from " << d.resume
                       << " m (Rand's landing " << m.drop_length << "); energy lost "
                       << (e0 - e1) / e0 << " (Rand's toe " << (e0 - e1_rand) / e0 << "); q " << d.q
                       << ", in the toe's cells " << d.toe_q << ", out " << d.outflow);
}

constexpr f64 k_drop_h = 2.0;
constexpr f64 k_ratios[] = {0.1, 0.2, 0.4};

// The three caps of the push's fall the page compares (W309): ADR-0086's 45 degrees (one cell's
// width, the default), 30 degrees (tan 30 of it) and none.
struct Cap {
  const char* name;
  f64 cells;
};
constexpr Cap k_caps[] = {{"45 degrees", 1.0},
                          {"30 degrees", 0.57735026918962573},
                          {"none", std::numeric_limits<f64>::infinity()}};
constexpr usize k_cap_45 = 0;
constexpr usize k_cap_30 = 1;
constexpr usize k_cap_none = 2;

}  // namespace

TEST_CASE("water_state: flow over a vertical drop, against a measured straight drop") {
  // Three drop numbers (yc/h 0.1, 0.2 and 0.4 over a 2 m riser, D 0.001 to 0.064) at cells of
  // 0.25 and 0.125 m: the riser is 8 and 16 cells' width, past the push's cap at both. What is
  // held, at both grids, and what each bound can catch:
  //   - the flow reaches a steady state by the stated criterion (it can fail: at 1e-7 of the
  //     critical depth a tick it did, 2026-12-07);
  //   - the approach stands at the critical depth within 0.5 %, a chosen bound and not a derived
  //     one (read 0.088 % at 0.25 m), where a free overfall's approach in a horizontal channel is
  //     critical three to four critical depths above the brink (Chanson's account) and a
  //     frictionless reach keeps that depth to the brink;
  //   - the discharge in the cells below the riser and out of the open end within 0.5 % of q
  //     (read within 0.01 %): any volume-conserving step holds these once the flow is steady, so
  //     they test conservation, not the drop.
  // None of them is a measurement of the drop, and none tells the cap's variants apart. They are
  // held under each of the three caps (W309), and beside them what the page found to part the
  // caps, held as orders and not as measures (vertical-drop-cap.md, "Why the two forms part"):
  //   - at each grid and drop number the toe is deepest under the cap at 30 degrees, then at 45,
  //     and shallowest with none (read 1.94, 1.71 and 0.874 of Rand's at 0.25 m and D 0.001; the
  //     closest pair 1.56 and 1.54 at 0.125 m and D 0.064);
  //   - with no cap the push does not depend on the cell: the toe at 0.125 m within 0.5 % of the
  //     toe at 0.25 m, a chosen bound (read the same to three digits);
  //   - under the cap at 45 degrees it does: the toe at 0.125 m at least 2 % deeper than at 0.25 m
  //     (read 17, 9.7 and 3.4 %), the push shrinking with the cell.
  // A cap the push did not read would fail all three. The rest is printed: each quantity beside
  // its measure, the brink, the pool, the toe, the sequent depth and the energy lost.
  CHECK(Config{}.push_cap_cells == 1.0);  // the default is ADR-0086's cap
  for (const f64 ratio : k_ratios) {
    f64 toe[3][2] = {};
    for (usize gi = 0; gi < 2; ++gi) {
      const f64 cell = gi == 0 ? 0.25 : 0.125;
      for (usize c = 0; c < 3; ++c) {
        const Drop d = run_drop(ratio, k_drop_h, cell, k_caps[c].cells);
        report(gi == 0 ? "0.25" : "0.125", k_caps[c].name, ratio, k_drop_h, d);
        CHECK(d.steady);
        CHECK(std::fabs(d.up / d.yc - 1.0) <= 0.005);
        CHECK(std::fabs(d.toe_q / d.q - 1.0) <= 0.005);
        CHECK(std::fabs(d.outflow / d.q - 1.0) <= 0.005);
        toe[c][gi] = d.toe;
      }
      CHECK(toe[k_cap_30][gi] > toe[k_cap_45][gi]);
      CHECK(toe[k_cap_45][gi] > toe[k_cap_none][gi]);
    }
    CHECK(std::fabs(toe[k_cap_none][1] / toe[k_cap_none][0] - 1.0) <= 0.005);
    CHECK(toe[k_cap_45][1] >= 1.02 * toe[k_cap_45][0]);
  }
}

// The same at cells of 0.0625 and 0.03125 m under the three caps, the standing case's first four
// checks only; ENGINE_WATER_DROP_LONG_CASES=1 runs it.
TEST_CASE("water_state: flow over a vertical drop at finer cells (long)" *
          doctest::skip(!drop_long_cases())) {
  for (const f64 cell : {0.0625, 0.03125}) {
    for (const f64 ratio : k_ratios) {
      for (const Cap& cap : k_caps) {
        const Drop d = run_drop(ratio, k_drop_h, cell, cap.cells);
        report(cell == 0.0625 ? "0.0625" : "0.03125", cap.name, ratio, k_drop_h, d);
        CHECK(d.steady);
        CHECK(std::fabs(d.up / d.yc - 1.0) <= 0.005);
        CHECK(std::fabs(d.toe_q / d.q - 1.0) <= 0.005);
        CHECK(std::fabs(d.outflow / d.q - 1.0) <= 0.005);
      }
    }
  }
}
