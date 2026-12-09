// A mixed area's reach on the card (roadmap W252; docs/subsystems/water_live.md, "A mixed area"):
// the generated stream shaped like the forest's, started from its stations' answer, stepped between
// its flux edge and the critical edge onto its steep reach. It settles within W176's bound carried
// to a stream (max(0.05 E, 1 mm), E the station's depth) of its stations' levels, and the time it
// takes is reported against a 16 m tile's crossing time (7 to 13 s by the design); each edge's
// ledger is reported against what the baked answer assumed crossed it.

#include "mixed_stream.h"
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <systems/water_live/mixed_area.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_live_test::MixedStream;

TEST_CASE("water_live: a mixed area's reach settles on its stations on the card") {
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  const MixedStream s = water_live_test::make_mixed_stream();
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  const scene::LiveWater area = water_live_test::mixed_stream_area();
  Vector<water_live::MixedReach> reaches;
  water_live::mixed_reaches(area, waters.channels, reaches);
  water_live::DomainDesc domain;
  water_live::MixedStart start;
  std::string error;
  REQUIRE_MESSAGE(
      water_live::mixed_domain(area, reaches, 0, waters, ground, domain, &start, &error), error);
  REQUIRE(domain.edges.east == water_state::Edge::critical);
  const u32 nx = domain.grid.nx;
  const u32 ny = domain.grid.ny;
  const u32 cells = nx * ny;
  water_state::Config config;
  config.nx = nx;
  config.ny = ny;
  config.cell_m = static_cast<f64>(domain.grid.cell_m);
  config.gravity = MixedStream::k_g;
  config.edges = domain.edges;
  water_live::DeviceStep step;
  REQUIRE_MESSAGE(step.create(device, config, water_live::StepOptions{}, &error), error);
  const std::vector<f64> manning(cells, domain.manning);
  const std::vector<f64> zero(cells, 0.0);
  std::array<f64, water_state::k_edge_count> q{}, level{};
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    q[e] = domain.edge_discharge_m3s[e];
    level[e] = domain.edge_level_m[e];
  }
  REQUIRE_MESSAGE(step.set_bed({domain.bed_m.data(), cells}, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(manning, &error), error);
  REQUIRE_MESSAGE(step.set_edges(q, level, domain.grid.origin.y, &error), error);
  REQUIRE_MESSAGE(step.write_state({domain.depth_m.data(), cells}, {domain.hu_m2s.data(), cells},
                                   {domain.hv_m2s.data(), cells}, &error),
                  error);

  // The stations' level at every wet cell of the start, and its bound. The brink's own column is
  // held to the drawdown itself rather than to the stations' straight line across its last quarter
  // metre, where the depth goes as the root of the distance (W251's case holds the same cell so).
  std::vector<f64> expected(cells, 0.0), bound(cells, 0.0);
  std::vector<u8> held(cells, 0);
  for (u32 y = 0; y < ny; ++y)
    for (u32 x = 0; x < nx; ++x) {
      const u32 i = y * nx + x;
      if (!(domain.depth_m[i] > 0.0)) continue;
      held[i] = 1;
      const f64 d = MixedStream::k_run - (x + 0.5) * MixedStream::k_cell;
      const f64 h = x + 1 == nx ? s.run_depth(d) : domain.depth_m[i];
      expected[i] = domain.bed_m[i] + h;
      bound[i] = 0.05 * h > 0.001 ? 0.05 * h : 0.001;
    }
  std::vector<f64> h(cells), hu(cells), hv(cells);
  const auto within = [&](f64& worst) {
    bool ok = true;
    worst = 0.0;
    for (u32 i = 0; i < cells; ++i) {
      if (held[i] == 0) continue;
      const f64 off = std::fabs(h[i] + domain.bed_m[i] - expected[i]);
      worst = off > worst ? off : worst;
      if (off > bound[i]) ok = false;
    }
    return ok;
  };
  // Checks every 2 s for 120 s: settled at the first check from which every later one is within.
  constexpr u32 k_checks = 60;
  constexpr f64 k_every_s = 2.0;
  f64 settled_s = -1.0;
  f64 worst = 0.0;
  for (u32 k = 1; k <= k_checks; ++k) {
    REQUIRE(step.advance(k_every_s, &error) > 0u);
    REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
    const bool in = within(worst);
    if (!in) settled_s = -1.0;
    if (in && settled_s < 0.0) settled_s = k * k_every_s;
  }
  water_live::Ledger before;
  REQUIRE(step.read_ledger(before, &error));
  constexpr f64 k_measure_s = 60.0;
  REQUIRE(step.advance(k_measure_s, &error) > 0u);
  water_live::Ledger after;
  REQUIRE(step.read_ledger(after, &error));
  REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
  const bool settled = within(worst);
  const f64 c = std::sqrt(MixedStream::k_g * MixedStream::normal_depth(MixedStream::k_slope));
  const f64 u = MixedStream::k_q / MixedStream::normal_depth(MixedStream::k_slope);
  MESSAGE("settled at " << settled_s << " s of the stream's time (a 16 m tile's crossing "
                        << 16.0 / (c + u) << " to " << 16.0 / (c - u) << " s); worst "
                        << worst * 1000.0 << " mm off its stations at the end");
  CHECK(settled);
  CHECK(settled_s > 0.0);
  // Each edge's ledger over the last 60 s against the baked answer's (its station's discharge
  // times the time): equal at the flux edge by construction, the reach's change of storage at the
  // critical edge (bounded by the bound times the wet area, decision 5), nothing over the banks.
  const f64 assumed = MixedStream::k_discharge * k_measure_s;
  f64 crossed[water_state::k_edge_count] = {};
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    crossed[e] = after.open_edge_m3[e] - before.open_edge_m3[e];
    MESSAGE(std::string(water_live::k_edge_names[e])
            << " edge: " << crossed[e] << " m3 out over " << k_measure_s
            << " s; the baked answer's "
            << (e == water_live::k_edge_west ? -assumed
                                             : (e == water_live::k_edge_east ? assumed : 0.0))
            << "; balance "
            << (e == water_live::k_edge_west
                    ? crossed[e] + assumed
                    : (e == water_live::k_edge_east ? crossed[e] - assumed : crossed[e])));
  }
  // The flux edge's sum is its discharge to the card's rounding (S x 2^-23 of the water, S the
  // steps); the critical edge passes the stations' discharge within W251's 0.5 % at its brink.
  const f64 steps = static_cast<f64>(after.steps - before.steps);
  CHECK(std::fabs(crossed[water_live::k_edge_west] + assumed) <= steps * 0x1p-23 * assumed);
  CHECK(std::fabs(crossed[water_live::k_edge_east] - assumed) <= 0.005 * assumed);
  CHECK(std::fabs(crossed[water_live::k_edge_south]) <= 1e-9);
  CHECK(std::fabs(crossed[water_live::k_edge_north]) <= 1e-9);
}
