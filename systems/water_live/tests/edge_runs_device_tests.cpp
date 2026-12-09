// An edge's kind cell by cell on the card (roadmap W305 and W280; docs/subsystems/water_state.md,
// "Edges"): DeviceStep takes the reference's run-length lists, a side of one kind keeps the kind's
// own path, and a side of several is read cell by cell; held to domain/water_state's reference as
// water_live_edge_device_tests.cpp holds the six kinds a side, at W175's bounds (S steps of single
// precision add at most S x 2^-23 of the water involved).
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;
using water_live::DeviceStep;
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

using water_live_test::open_device;

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// Every kind on a side split into runs: west a flux run between walls, east an outflow-only run,
// a critical run and a stage run, south an open run, an outflow-only run and a wall, north a stage
// edge of one kind; a sloping, lumpy bed with a spring and a drain, half of it under 0.1 m.
const std::vector<EdgeRun> k_west{EdgeRun{Edge::closed, 4}, EdgeRun{Edge::flux, 16},
                                  EdgeRun{Edge::closed, 4}};
const std::vector<EdgeRun> k_east{EdgeRun{Edge::outflow, 6}, EdgeRun{Edge::critical, 10},
                                  EdgeRun{Edge::stage, 8}};
const std::vector<EdgeRun> k_south{EdgeRun{Edge::open, 8}, EdgeRun{Edge::outflow, 24},
                                   EdgeRun{Edge::closed, 8}};

struct Split {
  Config config;
  std::vector<f64> bed, manning, source, h;
  std::array<f64, water_state::k_edge_count> discharge{}, level{};
};

Split split_case() {
  Split f;
  f.config.nx = 40;
  f.config.ny = 24;
  f.config.cell_m = 0.25;
  f.config.gravity = k_g;
  f.config.edges.north = Edge::stage;
  f.config.edge_runs[0] = k_west;
  f.config.edge_runs[1] = k_east;
  f.config.edge_runs[2] = k_south;
  const u32 cells = f.config.nx * f.config.ny;
  f.bed.assign(cells, 0.0);
  f.manning.assign(cells, 0.03);
  f.source.assign(cells, 0.0);
  f.h.assign(cells, 0.0);
  for (u32 y = 0; y < f.config.ny; ++y)
    for (u32 x = 0; x < f.config.nx; ++x) {
      const u32 i = y * f.config.nx + x;
      f.bed[i] = 0.0025 * (f.config.nx - x) + 0.004 * (f.config.ny - y) * (y < 6 ? 1.0 : 0.0) +
                 0.001 * static_cast<f64>(mix(x, y) % 5);
      f.h[i] = x < f.config.nx / 2 ? 0.1 : 0.0;
    }
  f.source[10 * f.config.nx + 12] = 0.002;
  f.source[18 * f.config.nx + 30] = -0.004;
  f.discharge[0] = 0.05;
  // The east stage run's level stands 2 cm over its highest cell's bed, the north edge's likewise.
  f.level[1] = f.bed[23 * f.config.nx + f.config.nx - 1] + 0.02;
  f.level[3] = f.bed[(f.config.ny - 1) * f.config.nx + f.config.nx / 2] + 0.02;
  return f;
}

void load(DeviceStep& step, gfx::Device& device, const Split& f, const Config& config,
          const StepOptions& options) {
  std::string error;
  REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
  const std::vector<f64> zero(f.h.size(), 0.0);
  REQUIRE_MESSAGE(step.set_bed(f.bed, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(f.manning, &error), error);
  REQUIRE_MESSAGE(step.set_source(f.source, 1, false, &error), error);
  REQUIRE_MESSAGE(step.set_edges(f.discharge, f.level, 0.0, &error), error);
  REQUIRE_MESSAGE(step.write_state(f.h, zero, zero, &error), error);
}

std::string ops_name(Ops ops) { return ops == Ops::fixed ? "fixed" : "native"; }

}  // namespace

TEST_CASE("water_live: edges split cell by cell on the card are the reference's") {
  // The split case (above), 20 s, through the reference and through the card in both arithmetics
  // and both forms of the faces: each edge's own sum and the volume held to the reference's at
  // S x 2^-23 of the water involved, the card's own balance at S x 2^-24, and the depth and the
  // momenta cell by cell in L1 at S x 2^-23, as the six kinds a side are held.
  gfx::Device device;
  if (!open_device(device)) return;
  const Split f = split_case();
  Solver reference(f.config);
  std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
  Inputs in;
  in.bed_m = f.bed;
  in.manning = f.manning;
  in.source_m_per_s = f.source;
  in.edge_discharge_m3_per_s = f.discharge;
  in.edge_level_m = f.level;
  const f64 initial = reference.surface_volume_m3();
  REQUIRE(reference.advance(in, 20.0) > 0u);
  const auto& rl = reference.ledger();
  const f64 involved = initial + std::fabs(rl.source_m3) + std::fabs(rl.edge_out_m3[0]) +
                       std::fabs(rl.edge_out_m3[1]) + std::fabs(rl.edge_out_m3[2]) +
                       std::fabs(rl.edge_out_m3[3]);
  MESSAGE("reference: " << rl.steps << " steps; west " << rl.edge_out_m3[0] << ", east "
                        << rl.edge_out_m3[1] << ", south " << rl.edge_out_m3[2] << ", north "
                        << rl.edge_out_m3[3] << " m3; volume " << reference.surface_volume_m3());
  // Every edge moved water, so no sum is held against a zero it cannot miss.
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    CHECK(rl.edge_out_m3[e] != 0.0);
  struct Form {
    Ops ops;
    bool stored;
  };
  for (const Form form :
       {Form{Ops::native, false}, Form{Ops::fixed, false}, Form{Ops::native, true}}) {
    CAPTURE(ops_name(form.ops));
    CAPTURE(form.stored);
    StepOptions options;
    options.ops = form.ops;
    options.stored_faces = form.stored;
    DeviceStep step;
    load(step, device, f, f.config, options);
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
    volume *= f.config.cell_m * f.config.cell_m;
    const f64 balance = volume + l.open_edge_out_m3 - initial - l.source_m3 - l.roundoff_m3;
    const f64 bound = static_cast<f64>(steps) * 2.0 * k_ulp_f32 * involved;
    MESSAGE("card (" << ops_name(form.ops) << std::string_view{form.stored ? ", stored faces" : ""}
                     << "): " << steps << " steps; west " << l.open_edge_m3[0] << ", east "
                     << l.open_edge_m3[1] << ", south " << l.open_edge_m3[2] << ", north "
                     << l.open_edge_m3[3] << " m3; volume " << volume << "; balance " << balance
                     << "; bound " << bound);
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
    // h and hu are held at the bound water_live_edge_device_tests.cpp holds its baked edges to. hv
    // is reported and not held: that case holds no bound on it, and none is derived for the across
    // momentum here, so a figure from a first run is not what sets one.
    MESSAGE("  cell by cell: L1 h " << dh / nh << ", hu " << du / nu << ", hv (reported) "
                                    << dv / nv);
    CHECK(dh / nh <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
    CHECK(du / nu <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
  }
}

TEST_CASE("water_live: a side named as a list of one kind on the card is the side named by it") {
  // The six kinds a side (each side one kind) three ways on one device: by Config::edges, by a list
  // of one run a side, and by a list of several runs of that kind a side. Each list is that kind,
  // so the card takes the kind's own path and the three states are the same bytes after 10 s; and a
  // list that does not cover its side is refused before anything is made.
  gfx::Device device;
  if (!open_device(device)) return;
  const Split f = split_case();
  Config by_kind = f.config;
  by_kind.edge_runs = {};
  by_kind.edges.west = Edge::flux;
  by_kind.edges.east = Edge::critical;
  by_kind.edges.south = Edge::outflow;
  by_kind.edges.north = Edge::stage;
  const std::array<Edge, 4> kinds{Edge::flux, Edge::critical, Edge::outflow, Edge::stage};
  std::array<std::vector<EdgeRun>, 4> one, several;
  for (u32 e = 0; e < 4; ++e) {
    const u32 count = e < 2 ? f.config.ny : f.config.nx;
    one[e] = {EdgeRun{kinds[e], count}};
    several[e] = {EdgeRun{kinds[e], 7}, EdgeRun{kinds[e], count - 7}};
  }
  Config by_one = by_kind;
  Config by_several = by_kind;
  by_one.edges = {};
  by_several.edges = {};
  for (u32 e = 0; e < 4; ++e) {
    by_one.edge_runs[e] = one[e];
    by_several.edge_runs[e] = several[e];
  }
  std::string error;
  u64 hashes[3] = {};
  u64 steps[3] = {};
  const Config* configs[3] = {&by_kind, &by_one, &by_several};
  for (u32 k = 0; k < 3; ++k) {
    DeviceStep step;
    load(step, device, f, *configs[k], StepOptions{});
    steps[k] = step.advance(10.0, &error);
    REQUIRE_MESSAGE(steps[k] > 0u, error);
    hashes[k] = step.state_hash(&error);
  }
  MESSAGE(steps[0] << " steps");
  CHECK(steps[1] == steps[0]);
  CHECK(steps[2] == steps[0]);
  CHECK(hashes[1] == hashes[0]);
  CHECK(hashes[2] == hashes[0]);
  const std::vector<EdgeRun> short_by_one{EdgeRun{Edge::outflow, 10}, EdgeRun{Edge::stage, 13}};
  Config bad = by_kind;
  bad.edge_runs[1] = short_by_one;
  DeviceStep refused;
  CHECK_FALSE(refused.create(device, bad, StepOptions{}, &error));
  CHECK_FALSE(refused.valid());
}
