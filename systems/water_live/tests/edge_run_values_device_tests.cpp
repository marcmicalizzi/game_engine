// A value a run on the card (roadmap W316; docs/subsystems/water_state.md, "A value a run"):
// DeviceStep::set_edges takes the reference's values a run, a side of one flux or one stage run
// folds its run's value into its one value (the same bytes), and a side of two or more reads them
// cell by cell. Held to domain/water_state's reference at W175's bounds, as edges split cell by
// cell are (edge_runs_device_tests.cpp: S steps of single precision add at most S x 2^-23 of the
// water involved).
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;
using water_live::DeviceStep;
using water_live::EdgeRunValues;
using water_live::Ops;
using water_live::StepOptions;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeRun;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_ulp_f32 = 1.0 / 16777216.0;  // 2^-24
constexpr f64 k_nan = std::numeric_limits<f64>::quiet_NaN();

using water_live_test::open_device;

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// One domain, its inputs and its values a run.
struct Domain {
  Config config;
  std::vector<f64> bed, manning, source, h;
  std::array<f64, water_state::k_edge_count> discharge{}, level{};
  std::array<std::vector<f64>, water_state::k_edge_count> run_q, run_level;
  std::array<std::vector<EdgeRun>, water_state::k_edge_count> runs;
};

EdgeRunValues values_of(const Domain& d) {
  EdgeRunValues v;
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    v.discharge_m3_per_s[e] = d.run_q[e];
    v.level_m[e] = d.run_level[e];
  }
  return v;
}

// water_state's edge_run_values_tests.cpp's two streams: a 32 x 32 grid of 0.25 m cells, two
// L-shaped grooves four cells wide coming in over two flux runs of the north side (0.02 and 0.05
// m^3/s, values of their runs) and leaving by a stage run each, the west groove's through the west
// side and the east one's through the east, 0.10 m over the outlets' bed; banks 0.3 m up.
bool in_west_groove(u32 x, u32 y) {
  return y >= 4 && ((x >= 6 && x < 10) || (y < 8 && x < 10));
}

Domain two_streams() {
  Domain d;
  constexpr u32 side = 32;
  d.config.nx = side;
  d.config.ny = side;
  d.config.cell_m = 0.25;
  d.config.gravity = k_g;
  d.runs[0] = {EdgeRun{Edge::closed, 4}, EdgeRun{Edge::stage, 4}, EdgeRun{Edge::closed, 24}};
  d.runs[1] = d.runs[0];
  d.runs[3] = {EdgeRun{Edge::closed, 6}, EdgeRun{Edge::flux, 4}, EdgeRun{Edge::closed, 12},
               EdgeRun{Edge::flux, 4}, EdgeRun{Edge::closed, 6}};
  const u32 cells = side * side;
  d.bed.assign(cells, 0.0);
  d.manning.assign(cells, 0.03);
  d.source.assign(cells, 0.0);
  d.h.assign(cells, 0.0);
  for (u32 y = 0; y < side; ++y)
    for (u32 x = 0; x < side; ++x) {
      const u32 xa = x < side / 2 ? x : side - 1 - x;
      const bool groove = in_west_groove(xa, y);
      const f64 path = y < 8 ? xa + 0.5 : 10.0 + (y - 8) + 0.5;
      d.bed[y * side + x] = groove ? 2e-3 * path * 0.25 : 0.3;
    }
  const f64 level = d.bed[4 * side] + 0.10;
  for (u32 i = 0; i < cells; ++i)
    d.h[i] = level > d.bed[i] ? level - d.bed[i] : 0.0;
  d.discharge = {0.0, 0.0, 0.0, k_nan};  // not read: the north side's runs carry their own
  d.level = {level, level, 0.0, 0.0};
  d.run_q[3] = {k_nan, 0.02, k_nan, 0.05, k_nan};
  return d;
}

// edge_runs_device_tests.cpp's split case, its west side two flux runs of one kind given 0.02 and
// 0.06 m^3/s: a side of runs all one kind that carries values a run takes the split side's path.
Domain one_kind_two_runs() {
  Domain d;
  d.config.nx = 40;
  d.config.ny = 24;
  d.config.cell_m = 0.25;
  d.config.gravity = k_g;
  d.config.edges.north = Edge::stage;
  d.runs[0] = {EdgeRun{Edge::flux, 10}, EdgeRun{Edge::flux, 14}};
  d.runs[1] = {EdgeRun{Edge::outflow, 6}, EdgeRun{Edge::critical, 10}, EdgeRun{Edge::stage, 8}};
  d.runs[2] = {EdgeRun{Edge::open, 8}, EdgeRun{Edge::outflow, 24}, EdgeRun{Edge::closed, 8}};
  const u32 cells = d.config.nx * d.config.ny;
  d.bed.assign(cells, 0.0);
  d.manning.assign(cells, 0.03);
  d.source.assign(cells, 0.0);
  d.h.assign(cells, 0.0);
  for (u32 y = 0; y < d.config.ny; ++y)
    for (u32 x = 0; x < d.config.nx; ++x) {
      const u32 i = y * d.config.nx + x;
      d.bed[i] = 0.0025 * (d.config.nx - x) + 0.004 * (d.config.ny - y) * (y < 6 ? 1.0 : 0.0) +
                 0.001 * static_cast<f64>(mix(x, y) % 5);
      d.h[i] = x < d.config.nx / 2 ? 0.1 : 0.0;
    }
  d.discharge = {k_nan, 0.0, 0.0, 0.0};  // not read: the west side's runs carry their own
  d.level[1] = d.bed[23 * d.config.nx + d.config.nx - 1] + 0.02;
  d.level[3] = d.bed[(d.config.ny - 1) * d.config.nx + d.config.nx / 2] + 0.02;
  d.run_q[0] = {0.02, 0.06};
  return d;
}

// The two kept configurations name the domain's own lists.
Config config_of(const Domain& d) {
  Config c = d.config;
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    c.edge_runs[e] = d.runs[e];
  return c;
}

void load(DeviceStep& step, gfx::Device& device, const Domain& d, const StepOptions& options,
          const EdgeRunValues& runs) {
  std::string error;
  REQUIRE_MESSAGE(step.create(device, config_of(d), options, &error), error);
  const std::vector<f64> zero(d.h.size(), 0.0);
  REQUIRE_MESSAGE(step.set_bed(d.bed, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(d.manning, &error), error);
  REQUIRE_MESSAGE(step.set_source(d.source, 1, false, &error), error);
  REQUIRE_MESSAGE(step.set_edges(d.discharge, d.level, 0.0, runs, &error), error);
  REQUIRE_MESSAGE(step.write_state(d.h, zero, zero, &error), error);
}

std::string ops_name(Ops ops) { return ops == Ops::fixed ? "fixed" : "native"; }

}  // namespace

TEST_CASE("water_live: two flux runs of different discharge on one side are the reference's") {
  // Each domain 20 s through the reference and through the card: the two streams in both
  // arithmetics and both forms of the faces, the side of two flux runs of one kind in the native
  // form. Held as the split sides are (edge_runs_device_tests.cpp): each edge's own sum and the
  // volume to the reference's at S x 2^-23 of the water involved, the card's own balance at
  // S x 2^-24, and the depth cell by cell in L1 at S x 2^-23; the momenta are reported, since the
  // streams turn and no bound is derived for either here. Read wrongly, as the side's one
  // discharge shared over both runs (the form before W316, or a card that drops the values), the
  // west stream's inflow moves by tens of percent of itself, and the west edge's sum with it.
  gfx::Device device;
  if (!open_device(device)) return;
  struct Form {
    Ops ops;
    bool stored;
  };
  const Domain domains[2] = {two_streams(), one_kind_two_runs()};
  const char* names[2] = {"two streams", "one kind, two runs"};
  for (u32 which = 0; which < 2; ++which) {
    const Domain& d = domains[which];
    CAPTURE(std::string(names[which]));
    const Config config = config_of(d);
    Solver reference(config);
    std::copy(d.h.begin(), d.h.end(), reference.depth().begin());
    Inputs in;
    in.bed_m = d.bed;
    in.manning = d.manning;
    in.source_m_per_s = d.source;
    in.edge_discharge_m3_per_s = d.discharge;
    in.edge_level_m = d.level;
    for (u32 e = 0; e < water_state::k_edge_count; ++e) {
      in.edge_run_discharge_m3_per_s[e] = d.run_q[e];
      in.edge_run_level_m[e] = d.run_level[e];
    }
    const f64 initial = reference.surface_volume_m3();
    REQUIRE(reference.advance(in, 20.0) > 0u);
    const auto& rl = reference.ledger();
    f64 involved = initial + std::fabs(rl.source_m3);
    for (u32 e = 0; e < water_state::k_edge_count; ++e)
      involved += std::fabs(rl.edge_out_m3[e]);
    MESSAGE(std::string(names[which])
            << ", reference: " << rl.steps << " steps; west " << rl.edge_out_m3[0] << ", east "
            << rl.edge_out_m3[1] << ", south " << rl.edge_out_m3[2] << ", north "
            << rl.edge_out_m3[3] << " m3");
    // The valued side moved water, so its sum is not held against a zero it cannot miss.
    CHECK(rl.edge_out_m3[which == 0 ? 3u : 0u] != 0.0);
    const u32 forms = which == 0 ? 3u : 1u;
    const Form all[3] = {Form{Ops::native, false}, Form{Ops::fixed, false},
                         Form{Ops::native, true}};
    for (u32 f = 0; f < forms; ++f) {
      const Form form = all[f];
      CAPTURE(ops_name(form.ops));
      CAPTURE(form.stored);
      StepOptions options;
      options.ops = form.ops;
      options.stored_faces = form.stored;
      DeviceStep step;
      load(step, device, d, options, values_of(d));
      std::string error;
      const u64 steps = step.advance(20.0, &error);
      REQUIRE_MESSAGE(steps > 0u, error);
      water_live::Ledger l;
      REQUIRE(step.read_ledger(l, &error));
      const u32 cells = step.cell_count();
      std::vector<f64> h(cells), hu(cells), hv(cells);
      REQUIRE(step.read_state(h, hu, hv, &error));
      f64 volume = 0.0;
      for (const f64 v : h)
        volume += v;
      volume *= d.config.cell_m * d.config.cell_m;
      const f64 balance = volume + l.open_edge_out_m3 - initial - l.source_m3 - l.roundoff_m3;
      const f64 bound = static_cast<f64>(steps) * 2.0 * k_ulp_f32 * involved;
      MESSAGE("card (" << ops_name(form.ops)
                       << std::string_view{form.stored ? ", stored faces" : ""} << "): " << steps
                       << " steps; west " << l.open_edge_m3[0] << ", east " << l.open_edge_m3[1]
                       << ", south " << l.open_edge_m3[2] << ", north " << l.open_edge_m3[3]
                       << " m3; balance " << balance << "; bound " << bound);
      CHECK(std::fabs(balance) <= static_cast<f64>(steps) * k_ulp_f32 * involved);
      CHECK(std::fabs(volume - reference.surface_volume_m3()) <= bound);
      for (u32 e = 0; e < water_live::k_edge_count; ++e) {
        CAPTURE(e);
        CHECK(std::fabs(l.open_edge_m3[e] - rl.edge_out_m3[e]) <= bound);
      }
      f64 dh = 0.0, du = 0.0, dv = 0.0, nh = 0.0, nu = 0.0, nv = 0.0;
      for (u32 i = 0; i < cells; ++i) {
        dh += std::fabs(h[i] - reference.depth()[i]);
        du += std::fabs(hu[i] - reference.momentum_x()[i]);
        dv += std::fabs(hv[i] - reference.momentum_y()[i]);
        nh += std::fabs(reference.depth()[i]);
        nu += std::fabs(reference.momentum_x()[i]);
        nv += std::fabs(reference.momentum_y()[i]);
      }
      MESSAGE("  cell by cell: L1 h " << dh / nh << ", hu (reported) " << du / nu
                                      << ", hv (reported) " << dv / nv);
      CHECK(dh / nh <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
    }
  }
}

TEST_CASE("water_live: a run's own value on the card is the bytes of its side's one value") {
  // edge_runs_device_tests.cpp's split case on one device, 10 s, twice: its west discharge and its
  // east level as the sides' one values, then as the values of the runs that read them (the other
  // runs' values and the sides' one values NaN, none read). A side of one flux run (one stage run)
  // folds its run's value into its one value, so the two are one state to the bit. Then values a
  // run that do not fit are refused: one short of the list, a NaN at a flux run, and a value for a
  // side named by Config::edges alone, which has no runs.
  gfx::Device device;
  if (!open_device(device)) return;
  Domain d = one_kind_two_runs();
  d.runs[0] = {EdgeRun{Edge::closed, 4}, EdgeRun{Edge::flux, 16}, EdgeRun{Edge::closed, 4}};
  d.run_q[0].clear();
  d.discharge[0] = 0.05;
  Domain by_run = d;
  by_run.discharge[0] = k_nan;
  by_run.level[1] = k_nan;
  by_run.run_q[0] = {k_nan, 0.05, k_nan};
  by_run.run_level[1] = {k_nan, k_nan, d.level[1]};
  std::string error;
  u64 hashes[2] = {};
  u64 steps[2] = {};
  const Domain* forms[2] = {&d, &by_run};
  for (u32 k = 0; k < 2; ++k) {
    DeviceStep step;
    load(step, device, *forms[k], StepOptions{}, values_of(*forms[k]));
    steps[k] = step.advance(10.0, &error);
    REQUIRE_MESSAGE(steps[k] > 0u, error);
    hashes[k] = step.state_hash(&error);
  }
  MESSAGE(steps[0] << " steps");
  CHECK(steps[1] == steps[0]);
  CHECK(hashes[1] == hashes[0]);

  DeviceStep step;
  REQUIRE_MESSAGE(step.create(device, config_of(d), StepOptions{}, &error), error);
  const std::vector<f64> short_q{k_nan, 0.05};
  const std::vector<f64> nan_q{0.0, k_nan, 0.0};
  const std::vector<f64> no_list{0.01};
  EdgeRunValues bad;
  bad.discharge_m3_per_s[0] = short_q;
  CHECK_FALSE(step.set_edges(d.discharge, d.level, 0.0, bad, &error));
  bad.discharge_m3_per_s[0] = nan_q;
  CHECK_FALSE(step.set_edges(d.discharge, d.level, 0.0, bad, &error));
  bad.discharge_m3_per_s[0] = {};
  bad.level_m[3] = no_list;
  CHECK_FALSE(step.set_edges(d.discharge, d.level, 0.0, bad, &error));
  CHECK(step.set_edges(d.discharge, d.level, 0.0, EdgeRunValues{}, &error));

  // A side of more runs than the edges' pass keeps a sum for (256, one a thread of its workgroup)
  // is refused its values a run: a north side of 258 one-cell runs, flux and closed by turns. The
  // same list with no values a run is the side's one discharge, which it takes.
  Config wide;
  wide.nx = 258;
  wide.ny = 4;
  wide.cell_m = 0.25;
  wide.gravity = k_g;
  std::vector<EdgeRun> many;
  std::vector<f64> many_q;
  for (u32 r = 0; r < wide.nx; ++r) {
    many.push_back(EdgeRun{r % 2 == 0 ? Edge::flux : Edge::closed, 1});
    many_q.push_back(r % 2 == 0 ? 0.01 : k_nan);
  }
  wide.edge_runs[3] = many;
  DeviceStep wide_step;
  REQUIRE_MESSAGE(wide_step.create(device, wide, StepOptions{}, &error), error);
  const std::array<f64, water_state::k_edge_count> wide_q{0.0, 0.0, 0.0, 0.5};
  const std::array<f64, water_state::k_edge_count> wide_level{};
  EdgeRunValues too_many;
  too_many.discharge_m3_per_s[3] = many_q;
  CHECK_FALSE(wide_step.set_edges(wide_q, wide_level, 0.0, too_many, &error));
  CHECK(wide_step.set_edges(wide_q, wide_level, 0.0, EdgeRunValues{}, &error));
}
