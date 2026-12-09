// An edge's kind chosen cell by cell (roadmap W280; docs/subsystems/water_state.md, "Edges"): each
// side's kinds as a run-length list, so a stream meets the baked answer over a few cells of a long
// side and the rest of it is a dry bank. A side named by one kind is a list of one run and steps
// the same bytes; a stream leaves through four cells of a long side and the bank takes nothing in.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeRun;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// The six kinds over a sloping, lumpy bed with a spring and a drain: every edge a different kind
// (the reference's four kinds together, with an open edge in the wall's place), 40 x 24 cells.
struct Lumpy {
  Config config;
  std::vector<f64> bed, manning, source;
  std::array<f64, water_state::k_edge_count> discharge{}, level{};
};

Lumpy lumpy() {
  Lumpy f;
  f.config.nx = 40;
  f.config.ny = 24;
  f.config.cell_m = 0.25;
  f.config.gravity = k_g;
  f.config.edges.west = Edge::flux;
  f.config.edges.east = Edge::critical;
  f.config.edges.south = Edge::outflow;
  f.config.edges.north = Edge::stage;
  const u32 cells = f.config.nx * f.config.ny;
  f.bed.assign(cells, 0.0);
  f.manning.assign(cells, 0.03);
  f.source.assign(cells, 0.0);
  for (u32 y = 0; y < f.config.ny; ++y)
    for (u32 x = 0; x < f.config.nx; ++x)
      f.bed[y * f.config.nx + x] = 0.0025 * (f.config.nx - x) +
                                   0.004 * (f.config.ny - y) * (y < 6 ? 1.0 : 0.0) +
                                   0.001 * static_cast<f64>(mix(x, y) % 5);
  f.source[10 * f.config.nx + 12] = 0.002;
  f.source[18 * f.config.nx + 30] = -0.004;
  f.discharge[0] = 0.05;
  f.level[3] = f.bed[(f.config.ny - 1) * f.config.nx + f.config.nx / 2] + 0.02;
  return f;
}

// 20 s of the lumpy case from half of it under 0.1 m of water; the state's hash and the ledger.
struct Run {
  u64 hash = 0;
  u64 steps = 0;
  water_state::Ledger ledger;
};

Run run_lumpy(const Config& config, const Lumpy& f) {
  Solver solver(config);
  for (u32 y = 0; y < config.ny; ++y)
    for (u32 x = 0; x < config.nx / 2; ++x)
      solver.depth()[y * config.nx + x] = 0.1;
  Inputs in;
  in.bed_m = f.bed;
  in.manning = f.manning;
  in.source_m_per_s = f.source;
  in.edge_discharge_m3_per_s = f.discharge;
  in.edge_level_m = f.level;
  Run r;
  r.steps = solver.advance(in, 20.0);
  r.hash = solver.state_hash();
  r.ledger = solver.ledger();
  return r;
}

// ---- the stream that leaves through four cells of a long side (W280) ---------------------------
//
// A groove four cells wide down the middle of a 40 x 32 grid of 0.25 m cells, falling south at
// 2e-3, its banks 0.3 m over its bed. The discharge comes in over the groove's four cells of the
// north side (a flux run between walls) and leaves over its four cells of the south side (a stage
// run at 0.10 m over the groove's bed there) between two outflow-only runs, the dry bank. West and
// east are walls. The layout mirrors itself across the groove's axis (x -> 39 - x), runs included.
constexpr u32 k_nx = 40;
constexpr u32 k_ny = 32;
constexpr u32 k_groove = 18;  // the groove's first column; it is four wide
constexpr f64 k_cell = 0.25;
constexpr f64 k_slope = 2e-3;
constexpr f64 k_bank = 0.3;
constexpr f64 k_stream_q = 0.02;  // m^3/s
constexpr f64 k_stage = 0.10;     // over the groove's bed at the south edge

bool in_groove(u32 x) { return x >= k_groove && x < k_groove + 4; }

f64 stream_bed(u32 x, u32 y) {
  return k_slope * (y + 0.5) * k_cell + (in_groove(x) ? 0.0 : k_bank);
}

}  // namespace

TEST_CASE("water_state: a side named by one kind steps the bytes of a list of one run") {
  // The lumpy case three ways: each side by Config::edges alone, each side as a list of one run of
  // the same kind, and each side as a list of several runs that are all that kind. A list whose
  // runs are one kind is that kind, so the three are the same state to the bit and the same ledger.
  const Lumpy f = lumpy();
  const Run by_kind = run_lumpy(f.config, f);
  const std::array<Edge, 4> kinds{f.config.edges.west, f.config.edges.east, f.config.edges.south,
                                  f.config.edges.north};
  std::array<std::vector<EdgeRun>, 4> one, several;
  for (u32 e = 0; e < 4; ++e) {
    const u32 count = e < 2 ? f.config.ny : f.config.nx;
    one[e] = {EdgeRun{kinds[e], count}};
    several[e] = {EdgeRun{kinds[e], 3}, EdgeRun{kinds[e], count - 8}, EdgeRun{kinds[e], 5}};
  }
  Config listed = f.config;
  listed.edges = {};  // walls: the lists alone name the kinds
  for (u32 e = 0; e < 4; ++e)
    listed.edge_runs[e] = one[e];
  const Run by_one = run_lumpy(listed, f);
  for (u32 e = 0; e < 4; ++e)
    listed.edge_runs[e] = several[e];
  const Run by_several = run_lumpy(listed, f);
  MESSAGE(by_kind.steps << " steps; west " << by_kind.ledger.edge_out_m3[0] << ", east "
                        << by_kind.ledger.edge_out_m3[1] << " m^3");
  CHECK(by_kind.steps > 100u);
  for (const Run* r : {&by_one, &by_several}) {
    CHECK(r->steps == by_kind.steps);
    CHECK(r->hash == by_kind.hash);
    for (u32 e = 0; e < 4; ++e)
      CHECK(r->ledger.edge_out_m3[e] == by_kind.ledger.edge_out_m3[e]);
    CHECK(r->ledger.open_edge_out_m3 == by_kind.ledger.open_edge_out_m3);
  }
}

TEST_CASE("water_state: an edge's list that does not fit its side is refused") {
  // A list must cover its side exactly with runs of at least one cell and a known kind; otherwise
  // the solver steps nothing and changes nothing, as for inputs that do not fit the grid.
  const Lumpy f = lumpy();
  Inputs in;
  in.bed_m = f.bed;
  in.edge_discharge_m3_per_s = f.discharge;
  in.edge_level_m = f.level;
  const std::vector<std::vector<EdgeRun>> bad = {
      {EdgeRun{Edge::outflow, 10}, EdgeRun{Edge::stage, 13}},       // short by one
      {EdgeRun{Edge::outflow, 10}, EdgeRun{Edge::stage, 15}},       // long by one
      {EdgeRun{Edge::outflow, 24}, EdgeRun{Edge::stage, 0}},        // an empty run
      {EdgeRun{static_cast<Edge>(6), 24}},                          // no such kind
      {EdgeRun{Edge::flux, 4294967295u}, EdgeRun{Edge::flux, 25}},  // wraps in u32
  };
  for (const auto& list : bad) {
    Config config = f.config;
    config.edge_runs[1] = list;  // the east side, 24 cells
    Solver solver(config);
    solver.depth()[5] = 0.1;
    const u64 before = solver.state_hash();
    CHECK(solver.step(in, 1.0) == 0.0);
    CHECK(solver.advance(in, 1.0) == 0u);
    CHECK(solver.state_hash() == before);
  }
  Config good = f.config;
  const std::vector<EdgeRun> fits{EdgeRun{Edge::outflow, 10}, EdgeRun{Edge::stage, 14}};
  good.edge_runs[1] = fits;
  Solver solver(good);
  solver.depth()[5] = 0.1;
  CHECK(solver.step(in, 1.0) > 0.0);
}

TEST_CASE(
    "water_state: a stream leaves through four cells of a long side and the bank takes "
    "nothing in") {
  // W280's case (above, "the stream that leaves through four cells"): the groove starts full to the
  // stage's level and still, the bank dry, and the discharge comes in for 240 s. Held:
  //   - the account: the volume's change is what came in over the four north cells less what left
  //     over the four south cells, within 1e-12 of the water involved;
  //   - nothing in through the bank: every cell outside the groove is dry to the bit at
  //     every second (its bed stands 0.3 m over the groove's, over the stage's level), and
  //     the walls pass nothing;
  //   - the stream passes its discharge: over the last 60 s, what left over the four cells
  //     is within 2 % of what came in. A settling check with room: the bed's friction damps
  //     the start's surge over h^(4/3) / (g n^2 |u|), about 26 s at 0.1 m and 0.2 m/s, so
  //     by 180 s what is left of it is about 1e-3 of the surge (read 5e-7 on 2026-12-09);
  //   - the cells' kinds are where the lists put them: the layout mirrors itself across the
  //     groove's axis, so the state does too, within 1e-9 m of depth and 1e-9 m^2/s of
  //     momentum (read 0 to the bit on 2026-12-09).
  Config config;
  config.nx = k_nx;
  config.ny = k_ny;
  config.cell_m = k_cell;
  config.gravity = k_g;
  const u32 bank = k_groove;
  const std::vector<EdgeRun> north{EdgeRun{Edge::closed, bank}, EdgeRun{Edge::flux, 4},
                                   EdgeRun{Edge::closed, bank}};
  const std::vector<EdgeRun> south{EdgeRun{Edge::outflow, bank}, EdgeRun{Edge::stage, 4},
                                   EdgeRun{Edge::outflow, bank}};
  config.edge_runs[2] = south;
  config.edge_runs[3] = north;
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
  Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  in.edge_discharge_m3_per_s = {0.0, 0.0, 0.0, k_stream_q};
  in.edge_level_m = {0.0, 0.0, level, 0.0};
  const f64 initial = solver.surface_volume_m3();
  bool bank_dry = true;
  water_state::Ledger at_180;
  for (u32 second = 0; second < 240; ++second) {
    REQUIRE(solver.advance(in, 1.0) > 0u);
    for (u32 y = 0; y < k_ny; ++y)
      for (u32 x = 0; x < k_nx; ++x)
        if (!in_groove(x) && solver.depth()[y * k_nx + x] != 0.0) bank_dry = false;
    if (second + 1 == 180) at_180 = solver.ledger();
  }
  const auto& l = solver.ledger();
  const f64 volume = solver.surface_volume_m3();
  const f64 came_in = -l.edge_out_m3[3];
  const f64 left = l.edge_out_m3[2];
  const f64 involved = initial + std::fabs(came_in) + std::fabs(left);
  const f64 account = (volume - initial) - (came_in - left) - l.roundoff_m3;
  const f64 in_60 = -(l.edge_out_m3[3] - at_180.edge_out_m3[3]);
  const f64 out_60 = l.edge_out_m3[2] - at_180.edge_out_m3[2];
  f64 mirror_h = 0.0;
  f64 mirror_q = 0.0;
  for (u32 y = 0; y < k_ny; ++y)
    for (u32 x = 0; x < k_nx / 2; ++x) {
      const u32 i = y * k_nx + x;
      const u32 m = y * k_nx + (k_nx - 1 - x);
      mirror_h = std::max(mirror_h, std::fabs(solver.depth()[i] - solver.depth()[m]));
      mirror_q = std::max(mirror_q, std::fabs(solver.momentum_x()[i] + solver.momentum_x()[m]));
      mirror_q = std::max(mirror_q, std::fabs(solver.momentum_y()[i] - solver.momentum_y()[m]));
    }
  MESSAGE(l.steps << " steps; in " << came_in << " m^3, out over the four cells " << left
                  << " m^3, the volume " << initial << " -> " << volume << " m^3; account "
                  << account << " of " << involved << "; the last 60 s in " << in_60 << ", out "
                  << out_60 << " m^3 (" << 100.0 * (out_60 - in_60) / in_60
                  << " %); the mirror's worst " << mirror_h << " m, " << mirror_q << " m^2/s");
  CHECK(std::fabs(account) <= 1e-12 * involved);
  CHECK(bank_dry);
  CHECK(l.edge_out_m3[0] == 0.0);
  CHECK(l.edge_out_m3[1] == 0.0);
  CHECK(left > 0.0);
  CHECK(std::fabs(out_60 - in_60) <= 0.02 * in_60);
  CHECK(mirror_h <= 1e-9);
  CHECK(mirror_q <= 1e-9);
}
