// A value a run (roadmap W316; docs/subsystems/water_state.md, "A value a run"): each run of a
// side's list may carry its own discharge or level, so two streams leaving one side of a domain
// each bring their own station's water. A side given one run's value steps the bytes of the side
// given the same value; values that do not fit the list are refused; two flux runs of different
// discharge on one side each pass their own.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeRun;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_cell = 0.25;
constexpr f64 k_slope = 2e-3;
constexpr f64 k_bank = 0.3;
constexpr f64 k_stage = 0.10;  // over the bed of the outlet's cells
constexpr f64 k_nan = std::numeric_limits<f64>::quiet_NaN();

// ---- W280's stream, its north side's discharge and its south side's level given a run ----------
//
// edge_runs_tests.cpp's stream: a groove four cells wide down the middle of a 40 x 32 grid, a flux
// run between walls on the north side, a stage run between outflow-only banks on the south.
constexpr u32 k_nx = 40;
constexpr u32 k_ny = 32;
constexpr u32 k_groove = 18;
constexpr f64 k_stream_q = 0.02;

f64 stream_bed(u32 x, u32 y) {
  const bool groove = x >= k_groove && x < k_groove + 4;
  return k_slope * (y + 0.5) * k_cell + (groove ? 0.0 : k_bank);
}

struct Run {
  u64 hash = 0;
  u64 steps = 0;
  water_state::Ledger ledger;
};

// 20 s of the stream from full to the stage's level and still, with `in`'s edge values.
Run run_stream(const Config& config, const Inputs& edges) {
  Solver solver(config);
  std::vector<f64> bed(k_nx * k_ny), manning(k_nx * k_ny, 0.03);
  const f64 level = stream_bed(k_groove, 0) + k_stage;
  for (u32 y = 0; y < k_ny; ++y)
    for (u32 x = 0; x < k_nx; ++x) {
      const u32 i = y * k_nx + x;
      bed[i] = stream_bed(x, y);
      const f64 d = level - bed[i];
      solver.depth()[i] = d > 0.0 ? d : 0.0;
    }
  Inputs in = edges;
  in.bed_m = bed;
  in.manning = manning;
  Run r;
  r.steps = solver.advance(in, 20.0);
  r.hash = solver.state_hash();
  r.ledger = solver.ledger();
  return r;
}

// ---- two streams leaving one side --------------------------------------------------------------
//
// A 32 x 32 grid of 0.25 m cells holding two grooves four cells wide, each an L: it comes in over
// four cells of the north side (a flux run of its own between walls), runs south to row 8, and
// turns to leave over four cells of its own side, the west groove through the west side and the
// east one through the east (a stage run each, at k_stage over the outlet's bed, between walls).
// Each groove's bed falls at k_slope along its path to its outlet; the bank between and around
// them stands k_bank over the bed of the outlets. The south side is a wall. The layout mirrors
// itself across x -> 31 - x, so the two outlets stand at one level.
constexpr u32 k_side = 32;

bool in_west_groove(u32 x, u32 y) { return y >= 4 && ((x >= 6 && x < 10) || (y < 8 && x < 10)); }

bool in_groove(u32 x, u32 y) { return in_west_groove(x, y) || in_west_groove(k_side - 1 - x, y); }

// The path's length from the outlet, in cells, of a cell of a groove: the leg along x from the
// outlet's face, then the leg along y from the turn.
f64 path_cells(u32 x, u32 y) {
  const u32 xa = x < k_side / 2 ? x : k_side - 1 - x;  // the west groove's x for either groove
  if (y < 8) return xa + 0.5;
  return 10.0 + (y - 8) + 0.5;
}

f64 two_bed(u32 x, u32 y) { return in_groove(x, y) ? k_slope * path_cells(x, y) * k_cell : k_bank; }

const std::vector<EdgeRun> k_two_north{EdgeRun{Edge::closed, 6}, EdgeRun{Edge::flux, 4},
                                       EdgeRun{Edge::closed, 12}, EdgeRun{Edge::flux, 4},
                                       EdgeRun{Edge::closed, 6}};
const std::vector<EdgeRun> k_two_outlet{EdgeRun{Edge::closed, 4}, EdgeRun{Edge::stage, 4},
                                        EdgeRun{Edge::closed, 24}};

}  // namespace

TEST_CASE("water_state: a run's own value steps the bytes of its side's one value") {
  // The stream twice: its north discharge and its south level as the sides' one values, then as
  // the values of the runs that read them (the other runs' values NaN, and the sides' one values
  // NaN, since none of them is read). A side of one flux run shares its run's discharge over that
  // run's cells in the order it shared the side's, so the two are one state to the bit and one
  // ledger. Then the same with the north side as a list of one flux run of the whole side.
  Config config;
  config.nx = k_nx;
  config.ny = k_ny;
  config.cell_m = k_cell;
  config.gravity = k_g;
  const std::vector<EdgeRun> north{EdgeRun{Edge::closed, k_groove}, EdgeRun{Edge::flux, 4},
                                   EdgeRun{Edge::closed, k_groove}};
  const std::vector<EdgeRun> south{EdgeRun{Edge::outflow, k_groove}, EdgeRun{Edge::stage, 4},
                                   EdgeRun{Edge::outflow, k_groove}};
  const std::vector<EdgeRun> whole{EdgeRun{Edge::flux, k_nx}};
  config.edge_runs[2] = south;
  const f64 level = stream_bed(k_groove, 0) + k_stage;
  const std::vector<f64> run_q{k_nan, k_stream_q, k_nan};
  const std::vector<f64> run_level{k_nan, level, k_nan};
  const std::vector<f64> whole_q{k_stream_q};

  Inputs by_side;
  by_side.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_stream_q};
  by_side.edge_level_m = {0.0, 0.0, level, 0.0};
  Inputs by_run;
  by_run.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_nan};
  by_run.edge_level_m = {0.0, 0.0, k_nan, 0.0};
  by_run.edge_run_level_m[2] = run_level;

  for (u32 form = 0; form < 2; ++form) {
    CAPTURE(form);  // 0: the north side's flux run between walls; 1: one run of the whole side
    config.edge_runs[3] = form == 0 ? north : whole;
    by_run.edge_run_discharge_m3_per_s[3] = form == 0 ? run_q : whole_q;
    const Run a = run_stream(config, by_side);
    const Run b = run_stream(config, by_run);
    MESSAGE(a.steps << " steps; north " << a.ledger.edge_out_m3[3] << ", south "
                    << a.ledger.edge_out_m3[2] << " m^3");
    CHECK(a.steps > 100u);
    CHECK(b.steps == a.steps);
    CHECK(b.hash == a.hash);
    for (u32 e = 0; e < water_state::k_edge_count; ++e)
      CHECK(b.ledger.edge_out_m3[e] == a.ledger.edge_out_m3[e]);
    CHECK(b.ledger.open_edge_out_m3 == a.ledger.open_edge_out_m3);
  }
}

TEST_CASE("water_state: values a run that do not fit the side's list are refused") {
  // A side's values a run are none or one a run of its list; a flux run's discharge finite and not
  // negative, a stage run's level finite. Otherwise the solver steps nothing and changes nothing,
  // as for any input that does not fit. A value at a run of another kind is not read, so a NaN
  // there steps.
  Config config;
  config.nx = k_nx;
  config.ny = k_ny;
  config.cell_m = k_cell;
  config.gravity = k_g;
  const std::vector<EdgeRun> north{EdgeRun{Edge::closed, k_groove}, EdgeRun{Edge::flux, 4},
                                   EdgeRun{Edge::closed, k_groove}};
  const std::vector<EdgeRun> south{EdgeRun{Edge::outflow, k_groove}, EdgeRun{Edge::stage, 4},
                                   EdgeRun{Edge::outflow, k_groove}};
  config.edge_runs[2] = south;
  config.edge_runs[3] = north;
  std::vector<f64> bed(k_nx * k_ny);
  for (u32 y = 0; y < k_ny; ++y)
    for (u32 x = 0; x < k_nx; ++x)
      bed[y * k_nx + x] = stream_bed(x, y);
  const f64 level = stream_bed(k_groove, 0) + k_stage;
  const std::vector<f64> fits_q{k_nan, k_stream_q, k_nan};
  const std::vector<f64> short_q{k_nan, k_stream_q};
  const std::vector<f64> negative_q{0.0, -0.01, 0.0};
  const std::vector<f64> nan_q{0.0, k_nan, 0.0};
  const std::vector<f64> infinite_q{0.0, std::numeric_limits<f64>::infinity(), 0.0};
  const std::vector<f64> infinite_level{0.0, std::numeric_limits<f64>::infinity(), 0.0};
  const std::vector<f64> no_list{k_stream_q};
  struct Bad {
    u32 side;
    const std::vector<f64>* discharge;
    const std::vector<f64>* level;
  };
  const Bad bad[] = {
      {3, &short_q, nullptr},         // one value short of the list
      {3, &negative_q, nullptr},      // a flux run's discharge below zero
      {3, &nan_q, nullptr},           // a flux run's discharge not a number
      {3, &infinite_q, nullptr},      // a flux run's discharge unbounded
      {2, nullptr, &infinite_level},  // a stage run's level unbounded
      {0, &no_list, nullptr},         // the west side has no list, so no runs to name
  };
  for (const Bad& b : bad) {
    Inputs in;
    in.bed_m = bed;
    in.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_stream_q};
    in.edge_level_m = {0.0, 0.0, level, 0.0};
    if (b.discharge != nullptr) in.edge_run_discharge_m3_per_s[b.side] = *b.discharge;
    if (b.level != nullptr) in.edge_run_level_m[b.side] = *b.level;
    Solver solver(config);
    solver.depth()[k_ny / 2 * k_nx + k_groove] = 0.1;
    const u64 before = solver.state_hash();
    CHECK(solver.step(in, 1.0) == 0.0);
    CHECK(solver.advance(in, 1.0) == 0u);
    CHECK(solver.state_hash() == before);
  }
  Inputs good;
  good.bed_m = bed;
  good.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_nan};
  good.edge_level_m = {0.0, 0.0, level, 0.0};
  good.edge_run_discharge_m3_per_s[3] = fits_q;
  Solver solver(config);
  solver.depth()[k_ny / 2 * k_nx + k_groove] = 0.1;
  CHECK(solver.step(good, 1.0) > 0.0);
}

TEST_CASE("water_state: a side that is half of a wider flux edge takes its cells' half") {
  // W379 (docs/subsystems/water_state.md, "An edge wider than its grid"). The stream's north side
  // told that its four flux cells are half of an edge of eight with twice their conveyance, which
  // brings in twice its discharge: each cell's share is 2 q c / 2 S, and doubling a double twice
  // over leaves its quotient alone, so the state is the stream's to the bit at every step. The sum
  // is taken by the caller, before the step, by the step's own expression. Then the same with the
  // cells dry, where the edge shares evenly: 2 q / 8 is q / 4.
  Config config;
  config.nx = k_nx;
  config.ny = k_ny;
  config.cell_m = k_cell;
  config.gravity = k_g;
  const std::vector<EdgeRun> north{EdgeRun{Edge::closed, k_groove}, EdgeRun{Edge::flux, 4},
                                   EdgeRun{Edge::closed, k_groove}};
  const std::vector<EdgeRun> south{EdgeRun{Edge::outflow, k_groove}, EdgeRun{Edge::stage, 4},
                                   EdgeRun{Edge::outflow, k_groove}};
  config.edge_runs[2] = south;
  config.edge_runs[3] = north;
  const f64 level = stream_bed(k_groove, 0) + k_stage;
  std::vector<f64> bed(k_nx * k_ny), manning(k_nx * k_ny, 0.03);
  for (u32 y = 0; y < k_ny; ++y)
    for (u32 x = 0; x < k_nx; ++x)
      bed[y * k_nx + x] = stream_bed(x, y);
  Inputs plain;
  plain.bed_m = bed;
  plain.manning = manning;
  plain.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_stream_q};
  plain.edge_level_m = {0.0, 0.0, level, 0.0};
  for (const bool dry : {false, true}) {
    CAPTURE(dry);
    Solver one(config);
    Solver half(config);
    for (u32 i = 0; i < k_nx * k_ny; ++i) {
      const f64 h = dry || bed[i] >= level ? 0.0 : level - bed[i];
      one.depth()[i] = h;
      half.depth()[i] = h;
    }
    Inputs in = plain;
    in.edge_discharge_m3_per_s[3] = 2.0 * k_stream_q;
    u32 apart = 0;
    for (u32 s = 0; s < 200; ++s) {
      f64 sum = 0.0;
      for (u32 k = 0; k < 4; ++k) {
        const u32 i = (k_ny - 1) * k_nx + k_groove + k;
        sum += water_state::flux_conveyance(half.depth()[i], manning[i], config.dry_depth_m);
      }
      if (s == 0) CHECK((sum == 0.0) == dry);
      in.edge_whole[3] = water_state::EdgeWhole{2.0 * sum, 8};
      const f64 a = one.step(plain, 1.0);
      const f64 b = half.step(in, 1.0);
      REQUIRE(a > 0.0);
      apart += a != b || one.state_hash() != half.state_hash() ? 1u : 0u;
    }
    CHECK(apart == 0u);
    CHECK(one.ledger().edge_out_m3[3] < 0.0);  // the edge did feed the stream
  }

  // What does not fit is refused and changes nothing; a side with no flux cell reads none of it.
  Solver solver(config);
  solver.depth()[(k_ny - 1) * k_nx + k_groove] = 0.1;
  const u64 before = solver.state_hash();
  const std::vector<f64> run_q{0.0, k_stream_q, 0.0};
  const water_state::EdgeWhole bad[] = {
      {1.0, 3},                                     // fewer cells than the side's own four
      {-1.0, 8},                                    // a negative conveyance
      {k_nan, 8},                                   // not a number
      {std::numeric_limits<f64>::infinity(), 8}};   // unbounded
  for (const water_state::EdgeWhole& whole : bad) {
    Inputs in = plain;
    in.edge_whole[3] = whole;
    CHECK(solver.step(in, 1.0) == 0.0);
  }
  Inputs both = plain;
  both.edge_whole[3] = water_state::EdgeWhole{1.0, 8};
  both.edge_run_discharge_m3_per_s[3] = run_q;  // values a run beside a whole edge
  CHECK(solver.step(both, 1.0) == 0.0);
  CHECK(solver.state_hash() == before);
  Inputs unread = plain;
  unread.edge_whole[2] = water_state::EdgeWhole{k_nan, 1};
  CHECK(solver.step(unread, 1.0) > 0.0);
}

TEST_CASE("water_state: two streams over one side each bring their own discharge") {
  // The two grooves (above, "two streams leaving one side"), each full to its outlet's level and
  // still, the banks dry; the west groove's flux run brings 0.02 m^3/s and the east one's 0.05, as
  // values of the north side's runs (its walls' values NaN, unread), for 240 s. Each groove leaves
  // by a side of its own, so the ledger's west and east sums are the two streams apart. Held:
  //   - the account: the volume's change is what came in over the north side less what left over
  //     the west and the east, within 1e-12 of the water involved, as W280's stream is held;
  //   - nothing in through a bank: every cell outside the grooves is dry to the bit at every second
  //     (its bed stands 0.28 m or more over its groove's, over the stage's 0.10 m and the normal
  //     depth of 0.05 m^3/s in a metre's width at n = 0.03 and 2e-3, (q n / sqrt(S))^(3/5) =
  //     0.13 m), and the south wall passes nothing;
  //   - each stream passes its own run's discharge: over the last 60 s, what left the west within
  //     2 % of 0.02 x 60 m^3 and what left the east within 2 % of 0.05 x 60. At a steady state a
  //     flux run's face passes its share exactly (water_state.md, "Edges"), and the settling is
  //     W280's: friction damps the start's surge over h^(4/3) / (g n^2 |u|), about 26 s in the west
  //     groove (0.1 m at 0.2 m/s) and 20 s in the east (0.13 m at 0.38 m/s), so by 180 s about 1e-3
  //     of it is left in the slower. Made to fail with each run's discharge shared over all eight
  //     of the side's flux cells by conveyance, the west passes 0.511 m^3 of 1.2 and the east
  //     1.723 of 3 over the last 60 s, -57 % and -43 %, 29 and 21 times the bound (2026-12-19);
  //     read as the side's one discharge of 0.07 shared over both runs (the form before W316),
  //     each inlet would take near 0.035, about +75 % and -30 %.
  Config config;
  config.nx = k_side;
  config.ny = k_side;
  config.cell_m = k_cell;
  config.gravity = k_g;
  config.edge_runs[0] = k_two_outlet;
  config.edge_runs[1] = k_two_outlet;
  config.edge_runs[3] = k_two_north;
  constexpr f64 q_west = 0.02;
  constexpr f64 q_east = 0.05;
  const std::vector<f64> run_q{k_nan, q_west, k_nan, q_east, k_nan};
  Solver solver(config);
  const u32 cells = k_side * k_side;
  std::vector<f64> bed(cells), manning(cells, 0.03);
  const f64 level = two_bed(0, 4) + k_stage;
  for (u32 y = 0; y < k_side; ++y)
    for (u32 x = 0; x < k_side; ++x) {
      const u32 i = y * k_side + x;
      bed[i] = two_bed(x, y);
      const f64 d = level - bed[i];
      solver.depth()[i] = d > 0.0 ? d : 0.0;
    }
  Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  in.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_nan};
  in.edge_level_m = {level, level, 0.0, 0.0};
  in.edge_run_discharge_m3_per_s[3] = run_q;
  const f64 initial = solver.surface_volume_m3();
  bool bank_dry = true;
  water_state::Ledger at_180;
  for (u32 second = 0; second < 240; ++second) {
    REQUIRE(solver.advance(in, 1.0) > 0u);
    for (u32 y = 0; y < k_side; ++y)
      for (u32 x = 0; x < k_side; ++x)
        if (!in_groove(x, y) && solver.depth()[y * k_side + x] != 0.0) bank_dry = false;
    if (second + 1 == 180) at_180 = solver.ledger();
  }
  const auto& l = solver.ledger();
  const f64 volume = solver.surface_volume_m3();
  const f64 came_in = -l.edge_out_m3[3];
  const f64 left = l.edge_out_m3[0] + l.edge_out_m3[1];
  const f64 involved = initial + std::fabs(came_in) + std::fabs(left);
  const f64 account = (volume - initial) - (came_in - left) - l.roundoff_m3;
  const f64 west_60 = l.edge_out_m3[0] - at_180.edge_out_m3[0];
  const f64 east_60 = l.edge_out_m3[1] - at_180.edge_out_m3[1];
  MESSAGE(l.steps << " steps; in " << came_in << " m^3, out west " << l.edge_out_m3[0] << ", east "
                  << l.edge_out_m3[1] << " m^3; account " << account << " of " << involved
                  << "; the last 60 s west " << west_60 << " (of " << q_west * 60.0 << "), east "
                  << east_60 << " (of " << q_east * 60.0 << ") m^3");
  CHECK(std::fabs(account) <= 1e-12 * involved);
  CHECK(bank_dry);
  CHECK(l.edge_out_m3[2] == 0.0);
  CHECK(std::fabs(west_60 - q_west * 60.0) <= 0.02 * q_west * 60.0);
  CHECK(std::fabs(east_60 - q_east * 60.0) <= 0.02 * q_east * 60.0);
}
