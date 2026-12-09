// A mixed area's reach on the card (roadmap W252, W311; docs/subsystems/water_live.md, "A mixed
// area"): the generated stream shaped like the forest's, started from its stations' answer, stepped
// between its flux edge and the critical edge onto its steep reach. It settles within W176's bound
// carried to a stream (max(0.05 E, 1 mm), E the station's depth) of its stations' levels, and the
// time it takes is reported against a 16 m tile's crossing time (7 to 13 s by the design); each
// edge's ledger is reported against what the baked answer assumed crossed it, and the reach's
// account (its volume's change against the edges' net) is held closed. The reach is still
// draining storage at 180 s, so the critical edge's rate against the inflow is held only by the
// long form, after an 1800 s settle, which runs when ENGINE_WATER_LIVE_LONG_CASES is 1, through
// CTest so that its timeout ends it.

#include "mixed_stream.h"
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <systems/water_live/mixed_area.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

using namespace engine;
using water_live_test::MixedStream;

namespace {

// W311's long form, off unless the variable is 1 (as vertical_drop_tests.cpp's).
bool mixed_long_cases() {
  bool on = false;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_WATER_LIVE_LONG_CASES") == 0 && v != nullptr)
    on = std::string(v) == "1";
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_WATER_LIVE_LONG_CASES");
  on = v != nullptr && std::string(v) == "1";
#endif
  return on;
}

// What the reach did over the last 60 s of a run.
struct Measured {
  bool settled = false;
  f64 settled_s = -1.0;
  f64 worst_m = 0.0;
  f64 crossed[water_state::k_edge_count] = {};  // net out through each edge, m^3
  f64 volume_change_m3 = 0.0;                   // the reach's storage, end less start
  f64 roundoff_m3 = 0.0;                        // depth the clamp added
  f64 account_m3 = 0.0;   // volume change + net out - roundoff: zero to the rounding
  f64 account_bound_m3 = 0.0;
  f64 steps = 0.0;
};

constexpr f64 k_measure_s = 60.0;

// Started from the stations, stepped `settle_s` with a check every 2 s, then 60 s more, measured.
// Both cases call it.
void run_reach(gfx::Device& device, f64 settle_s, Measured& out) {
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
  const f64 cell = static_cast<f64>(domain.grid.cell_m);
  const f64 area_m2 = cell * cell;
  water_state::Config config;
  config.nx = nx;
  config.ny = ny;
  config.cell_m = cell;
  config.gravity = MixedStream::k_g;
  config.edges = domain.edges;
  water_live::DeviceStep step;
  REQUIRE_MESSAGE(step.create(device, config, water_live::StepOptions{}, &error), error);
  const std::vector<f64> manning(cells, domain.manning);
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
  // Checks every 2 s: settled at the first check from which every later one is within.
  constexpr f64 k_every_s = 2.0;
  const u32 checks = static_cast<u32>(std::lround(settle_s / k_every_s));
  for (u32 k = 1; k <= checks; ++k) {
    REQUIRE(step.advance(k_every_s, &error) > 0u);
    REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
    const bool in = within(out.worst_m);
    if (!in) out.settled_s = -1.0;
    if (in && out.settled_s < 0.0) out.settled_s = k * k_every_s;
  }
  // The storage at both ends of the measured span, the cells wet at either and the deepest water.
  f64 volume_before = 0.0, deepest = 0.0;
  std::vector<u8> wet(cells, 0);
  for (u32 i = 0; i < cells; ++i) {
    volume_before += h[i] * area_m2;
    deepest = h[i] > deepest ? h[i] : deepest;
    if (h[i] > 0.0) wet[i] = 1;
  }
  water_live::Ledger before;
  REQUIRE(step.read_ledger(before, &error));
  REQUIRE(step.advance(k_measure_s, &error) > 0u);
  water_live::Ledger after;
  REQUIRE(step.read_ledger(after, &error));
  REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
  out.settled = within(out.worst_m);
  f64 volume_after = 0.0;
  f64 wet_cells = 0.0;
  for (u32 i = 0; i < cells; ++i) {
    volume_after += h[i] * area_m2;
    deepest = h[i] > deepest ? h[i] : deepest;
    if (h[i] > 0.0) wet[i] = 1;
    wet_cells += wet[i];
  }
  f64 net_out = 0.0, through = 0.0;
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    out.crossed[e] = after.open_edge_m3[e] - before.open_edge_m3[e];
    net_out += out.crossed[e];
    through += std::fabs(out.crossed[e]);
  }
  out.steps = static_cast<f64>(after.steps - before.steps);
  out.volume_change_m3 = volume_after - volume_before;
  out.roundoff_m3 = after.roundoff_m3 - before.roundoff_m3;
  out.account_m3 = out.volume_change_m3 + net_out - out.roundoff_m3;
  // From the arithmetic: every face's flux is one value on both sides, so the fluxes telescope and
  // what moves the account is each wet cell's own update rounding its depth (half an ulp of the
  // deepest water a cell a step, water_live_device_tests.cpp's closed basin) and each step's edge
  // sums rounded to float (an ulp of what crossed, as the flux edge's check).
  out.account_bound_m3 = out.steps * 0x1p-24 * wet_cells * deepest * area_m2 +
                         out.steps * 0x1p-23 * through;
}

// The report every form prints: the settle, each edge's ledger against the baked answer, and the
// account with the drain it carries.
void report(const Measured& m) {
  const f64 c = std::sqrt(MixedStream::k_g * MixedStream::normal_depth(MixedStream::k_slope));
  const f64 u = MixedStream::k_q / MixedStream::normal_depth(MixedStream::k_slope);
  MESSAGE("settled at " << m.settled_s << " s of the stream's time (a 16 m tile's crossing "
                        << 16.0 / (c + u) << " to " << 16.0 / (c - u) << " s); worst "
                        << m.worst_m * 1000.0 << " mm off its stations at the end");
  const f64 assumed = MixedStream::k_discharge * k_measure_s;
  for (u32 e = 0; e < water_state::k_edge_count; ++e) {
    const f64 baked =
        e == water_live::k_edge_west ? -assumed : (e == water_live::k_edge_east ? assumed : 0.0);
    MESSAGE(std::string(water_live::k_edge_names[e])
            << " edge: " << m.crossed[e] << " m3 out over " << k_measure_s
            << " s; the baked answer's " << baked << "; balance " << m.crossed[e] - baked);
  }
  MESSAGE("the reach's storage changed by " << m.volume_change_m3 << " m3 over " << k_measure_s
                                            << " s (the drain), the edges' net out "
                                            << m.crossed[0] + m.crossed[1] + m.crossed[2] +
                                                   m.crossed[3]
                                            << " m3, round-off clamped " << m.roundoff_m3
                                            << " m3; the account closes to " << m.account_m3
                                            << " m3 of a bound " << m.account_bound_m3 << " m3 ("
                                            << m.steps << " steps); the critical edge passes "
                                            << m.crossed[water_live::k_edge_east] / assumed
                                            << " of the inflow");
}

}  // namespace

TEST_CASE("water_live: a mixed area's reach settles on its stations on the card") {
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  Measured m;
  run_reach(device, 120.0, m);
  report(m);
  CHECK(m.settled);
  CHECK(m.settled_s > 0.0);
  // The flux edge's sum is its discharge to the card's rounding (S x 2^-23 of the water, S the
  // steps); nothing crosses the banks; and the reach's account closes: what left its storage is
  // what the edges passed, to the rounding. How fast the reach still drains is reported, not held
  // (the long form below holds the critical edge's rate once the drain has died away).
  const f64 assumed = MixedStream::k_discharge * k_measure_s;
  CHECK(std::fabs(m.crossed[water_live::k_edge_west] + assumed) <= m.steps * 0x1p-23 * assumed);
  CHECK(std::fabs(m.crossed[water_live::k_edge_south]) <= 1e-9);
  CHECK(std::fabs(m.crossed[water_live::k_edge_north]) <= 1e-9);
  CHECK(std::fabs(m.account_m3) <= m.account_bound_m3);
}

TEST_CASE("water_live: a mixed area's reach passes its stations' discharge once it has settled") {
  // W311's long form: after an 1800 s settle the critical edge passes the stations' discharge
  // within W251's 0.5 % at its brink, the account still closed. ENGINE_WATER_LIVE_LONG_CASES=1,
  // through CTest with a timeout (docs/subsystems/water_live.md, "A mixed area").
  if (!mixed_long_cases()) {
    MESSAGE("the long form runs when ENGINE_WATER_LIVE_LONG_CASES is 1");
    return;
  }
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  Measured m;
  run_reach(device, 1800.0, m);
  report(m);
  const f64 assumed = MixedStream::k_discharge * k_measure_s;
  CHECK(m.settled);
  CHECK(std::fabs(m.crossed[water_live::k_edge_west] + assumed) <= m.steps * 0x1p-23 * assumed);
  CHECK(std::fabs(m.crossed[water_live::k_edge_east] - assumed) <= 0.005 * assumed);
  CHECK(std::fabs(m.account_m3) <= m.account_bound_m3);
}
