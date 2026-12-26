// The baked edges' cases (roadmap W229 and W251; docs/subsystems/water_state.md, "Edges" and "The
// baked edges' cases"): a live reach meets the baked answer through an outflow-only, a flux, a
// stage or a critical edge, one sum an edge. Each closed form is cited at the helper that evaluates
// it, each bound is the row's, and a case that reports rather than holds says so.
#include <core/jobs/job_system.h>
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;

// ---- the straight channel (W251) ----------------------------------------------------------------
//
// The forest stream as the mixed tier's design gives it (water_state.md, "The mixed tier, held to
// one forest stream"): 3.5 m wide, 0.10 m^3/s, Manning's n 0.04, on 0.25 m cells (14 across), 100 m
// long, walls at its banks. The step's friction is the bed's alone, so the section's closed form is
// the wide channel's: q = h^(5/3) S^(1/2) / n per metre of width (Manning's law with the hydraulic
// radius the depth, Chow 1959, ch. 5; as the grounding page writes the friction).
constexpr f64 k_width_m = 3.5;
constexpr f64 k_cell_m = 0.25;
constexpr u32 k_across = 14;
constexpr u32 k_along = 400;
constexpr f64 k_discharge = 0.10;
constexpr f64 k_manning = 0.04;
constexpr f64 k_q = k_discharge / k_width_m;  // m^2/s

// Manning's normal depth on a wide channel: h = (q n / sqrt(S))^(3/5).
f64 normal_depth(f64 slope) { return std::pow(k_q * k_manning / std::sqrt(slope), 0.6); }

// Critical depth: (q^2 / g)^(1/3) (Chow 1959, ch. 3), 0.0437 m on the forest stream.
f64 critical_depth() { return std::cbrt(k_q * k_q / k_g); }

// W176's bound carried to a stream (ADR-0083, decision 5): max(0.05 h, 1 mm).
f64 stream_bound(f64 h) { return 0.05 * h > 0.001 ? 0.05 * h : 0.001; }

// The hydrostatic drawdown to a brink: the gradually varied flow's M2 profile (Chow 1959, ch. 9),
// dx/dh = (1 - q^2 / (g h^3)) / (S0 - Sf(h)), Sf = n^2 q^2 / h^(10/3), from critical depth at the
// brink upstream towards the normal depth, as the distance upstream of the brink against the depth
// (the direct-integration form). Integrated by Simpson's rule on a fine grid in h, finite at the
// brink (the numerator is 0 there) and stopped short of the normal depth, where it diverges.
struct Drawdown {
  std::vector<f64> depth;
  std::vector<f64> distance;
  // The depth at a distance upstream of the brink, by linear interpolation in the table.
  f64 at(f64 d) const {
    if (d <= distance.front()) return depth.front();
    const auto it = std::lower_bound(distance.begin(), distance.end(), d);
    if (it == distance.end()) return depth.back();
    const usize i = static_cast<usize>(it - distance.begin());
    const f64 t = (d - distance[i - 1]) / (distance[i] - distance[i - 1]);
    return depth[i - 1] + t * (depth[i] - depth[i - 1]);
  }
};

Drawdown drawdown(f64 slope) {
  const f64 hc = critical_depth();
  const f64 hn = normal_depth(slope);
  const auto integrand = [&](f64 h) {
    const f64 fr2 = k_q * k_q / (k_g * h * h * h);
    const f64 sf = k_manning * k_manning * k_q * k_q / std::pow(h, 10.0 / 3.0);
    return (1.0 - fr2) / (sf - slope);
  };
  Drawdown d;
  const u32 steps = 200000;
  const f64 top = hn * (1.0 - 1e-6);
  const f64 dh = (top - hc) / steps;
  d.depth.push_back(hc);
  d.distance.push_back(0.0);
  f64 x = 0.0;
  for (u32 i = 0; i < steps; ++i) {
    const f64 a = hc + i * dh;
    x += dh / 6.0 * (integrand(a) + 4.0 * integrand(a + 0.5 * dh) + integrand(a + dh));
    d.depth.push_back(a + dh);
    d.distance.push_back(x);
  }
  return d;
}

// The backwater behind a level held over the normal depth: the same equation's M1 profile (Chow
// 1959, ch. 9), dh/dd = -(S0 - Sf(h)) / (1 - q^2 / (g h^3)) with d the distance upstream, from the
// depth the stage edge holds at the last cell's centre (its ghost stands on that cell's bed),
// integrated upstream by the classical fourth-order Runge-Kutta in steps of 1 cm. The depth falls
// upstream towards h_n, which it reaches only asymptotically, far beyond the 100 m.
f64 backwater_slope(f64 slope, f64 h) {
  const f64 fr2 = k_q * k_q / (k_g * h * h * h);
  const f64 sf = k_manning * k_manning * k_q * k_q / std::pow(h, 10.0 / 3.0);
  return -(slope - sf) / (1.0 - fr2);
}

struct Backwater {
  f64 start_m = 0.5 * k_cell_m;  // the first entry's distance upstream of the east end
  f64 step_m = 0.01;
  std::vector<f64> depth;
  f64 at(f64 d) const {
    const f64 s = (d - start_m) / step_m;
    if (s <= 0.0) return depth.front();
    const usize i = static_cast<usize>(s);
    if (i + 1 >= depth.size()) return depth.back();
    const f64 t = s - static_cast<f64>(i);
    return depth[i] + t * (depth[i + 1] - depth[i]);
  }
};

Backwater backwater(f64 slope, f64 end_depth) {
  Backwater b;
  const u32 steps = static_cast<u32>(k_along * k_cell_m / b.step_m) + 1;
  const f64 s = b.step_m;
  f64 h = end_depth;
  b.depth.push_back(h);
  for (u32 i = 0; i < steps; ++i) {
    const f64 k1 = backwater_slope(slope, h);
    const f64 k2 = backwater_slope(slope, h + 0.5 * s * k1);
    const f64 k3 = backwater_slope(slope, h + 0.5 * s * k2);
    const f64 k4 = backwater_slope(slope, h + s * k3);
    h += s / 6.0 * (k1 + 2.0 * k2 + 2.0 * k3 + k4);
    b.depth.push_back(h);
  }
  return b;
}

struct Channel {
  Config config;
  std::vector<f64> bed;
  std::vector<f64> manning;
  Inputs in;
  std::unique_ptr<Solver> solver;
};

// The channel falling east at `slope`, the bed at cell centres S (L - x); a flux edge of the
// discharge at the west end, `east` at the other, walls along both banks. It starts from the baked
// answer (as a woken tile does, water_state.md, "How the stream's own stations start a live
// reach"): `start(d)` the depth at distance d upstream of the east end, at q / h.
template <class Start>
void build_channel(Channel& c, f64 slope, Edge east, Start start) {
  c.config.nx = k_along;
  c.config.ny = k_across;
  c.config.cell_m = k_cell_m;
  c.config.gravity = k_g;
  c.config.edges.west = Edge::flux;
  c.config.edges.east = east;
  c.solver = std::make_unique<Solver>(c.config);
  const u32 cells = k_along * k_across;
  c.bed.assign(cells, 0.0);
  c.manning.assign(cells, k_manning);
  const f64 length = k_along * k_cell_m;
  auto h = c.solver->depth();
  auto hu = c.solver->momentum_x();
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_along; ++x) {
      const u32 i = y * k_along + x;
      const f64 d = length - (x + 0.5) * k_cell_m;
      c.bed[i] = slope * d;
      h[i] = start(d);
      hu[i] = k_q;
    }
  c.in.bed_m = c.bed;
  c.in.manning = c.manning;
  c.in.edge_discharge_m3_per_s[0] = k_discharge;
}

struct ChannelResult {
  f64 worst_departure = 0.0;  // the largest |h - expected| over the cells held, m
  f64 worst_at_m = 0.0;       // its distance upstream of the east end
  f64 worst_bound = 0.0;      // the bound there
  bool within = true;         // every cell held within its bound
  f64 out_m3_s = 0.0;         // the east edge's own sum over the window, a second
  f64 in_m3_s = 0.0;          // the west edge's, into the channel
  f64 mid_m3_s = 0.0;         // the discharge through the middle section, sum of hu dy
  f64 drift_m = 0.0;          // the largest change of depth over the window
  f64 account = 0.0;          // surface + out - initial - source
  f64 initial = 0.0;
};

// Run for `settle_s`, then a `window_s` over which the edges' sums are read; then every cell more
// than `skip_m` upstream of the east end is held against `expected(d)` within W176's bound.
template <class Expected>
ChannelResult run_channel(Channel& c, f64 settle_s, f64 window_s, f64 skip_m, Expected expected) {
  ChannelResult r;
  r.initial = c.solver->surface_volume_m3();
  c.solver->advance(c.in, settle_s);
  const std::vector<f64> before(c.solver->depth().begin(), c.solver->depth().end());
  const f64 out0 = c.solver->ledger().edge_out_m3[1];
  const f64 in0 = c.solver->ledger().edge_out_m3[0];
  c.solver->advance(c.in, window_s);
  const auto& ledger = c.solver->ledger();
  r.out_m3_s = (ledger.edge_out_m3[1] - out0) / window_s;
  r.in_m3_s = -(ledger.edge_out_m3[0] - in0) / window_s;
  const auto h = c.solver->depth();
  const auto hu = c.solver->momentum_x();
  for (u32 y = 0; y < k_across; ++y)
    r.mid_m3_s += hu[y * k_along + k_along / 2] * k_cell_m;
  const f64 length = k_along * k_cell_m;
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_along; ++x) {
      const u32 i = y * k_along + x;
      const f64 change = std::fabs(h[i] - before[i]);
      r.drift_m = change > r.drift_m ? change : r.drift_m;
      const f64 d = length - (x + 0.5) * k_cell_m;
      if (d < skip_m) continue;
      const f64 want = expected(d);
      const f64 off = std::fabs(h[i] - want);
      const f64 bound = stream_bound(want);
      if (off > bound) r.within = false;
      if (off > r.worst_departure) {
        r.worst_departure = off;
        r.worst_at_m = d;
        r.worst_bound = bound;
      }
    }
  r.account =
      c.solver->surface_volume_m3() + ledger.open_edge_out_m3 - r.initial - ledger.source_m3;
  return r;
}

// The departure of the settled level from normal depth along the reach, in steps of 10 m from the
// east end, for the page.
template <class Expected>
void report_profile(const Channel& c, Expected expected) {
  const auto h = c.solver->depth();
  const f64 length = k_along * k_cell_m;
  for (u32 x = k_along; x-- > 0;) {
    const f64 d = length - (x + 0.5) * k_cell_m;
    const u32 i = (k_across / 2) * k_along + x;
    const u32 mark = static_cast<u32>(d / k_cell_m);
    if (mark % 40 == 0 || x == k_along - 1 || x == k_along - 2)
      MESSAGE("  " << d << " m upstream: depth " << h[i] << ", expected " << expected(d) << ", off "
                   << (h[i] - expected(d)) * 1000.0 << " mm");
  }
}

// ---- small helpers ----------------------------------------------------------------------------

// An integer hash, so a bed is the same input on every toolchain (no sin or cos making it).
u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// The four kinds together (each edge's sum closes the account, and the bytes): 40 x 24 cells of
// 0.25 m falling east at 1 %, n 0.03, a flux edge of 0.05 m^3/s west, a critical edge east, an
// outflow-only edge south, a stage edge north at 2 cm over the bed's middle; a spring and a drain;
// 0.1 m of water to start over the west half.
struct Four {
  Config config;
  std::vector<f64> bed, manning, source;
  Inputs in;
  std::unique_ptr<Solver> solver;
};

void build_four(Four& f, u32 rows_per_job = 16) {
  f.config.nx = 40;
  f.config.ny = 24;
  f.config.cell_m = 0.25;
  f.config.gravity = k_g;
  f.config.rows_per_job = rows_per_job;
  f.config.edges.west = Edge::flux;
  f.config.edges.east = Edge::critical;
  f.config.edges.south = Edge::outflow;
  f.config.edges.north = Edge::stage;
  f.solver = std::make_unique<Solver>(f.config);
  const u32 cells = f.config.nx * f.config.ny;
  f.bed.assign(cells, 0.0);
  f.manning.assign(cells, 0.03);
  f.source.assign(cells, 0.0);
  auto h = f.solver->depth();
  for (u32 y = 0; y < f.config.ny; ++y)
    for (u32 x = 0; x < f.config.nx; ++x) {
      const u32 i = y * f.config.nx + x;
      // 1 % falling east, a bank rising to the south, and a few millimetres of roughness.
      f.bed[i] = 0.0025 * (f.config.nx - x) + 0.004 * (f.config.ny - y) * (y < 6 ? 1.0 : 0.0) +
                 0.001 * static_cast<f64>(mix(x, y) % 5);
      h[i] = x < f.config.nx / 2 ? 0.1 : 0.0;
    }
  f.source[10 * f.config.nx + 12] = 0.002;
  f.source[18 * f.config.nx + 30] = -0.004;
  f.in.bed_m = f.bed;
  f.in.manning = f.manning;
  f.in.source_m_per_s = f.source;
  f.in.edge_discharge_m3_per_s[0] = 0.05;
  f.in.edge_level_m[3] = f.bed[(f.config.ny - 1) * f.config.nx + f.config.nx / 2] + 0.02;
}

}  // namespace

TEST_CASE("water_state: an outflow-only edge takes nothing in where a source pushes towards it") {
  // W229's case. A spring along the west edge's cells on a flat bed, 32 x 8 cells of 0.25 m, 3 s:
  // the water it makes spreads both ways, so the edge cells' flow points inward, and an open edge's
  // copied ghost brings water in from nothing there (the defect, counted as a negative outflow).
  // An outflow-only edge takes nothing in: its sum never falls in any step, and every face of it
  // carries water out or nothing.
  const auto run = [](Edge west, f64& took_in, bool& never_in, f64& account) {
    Config config;
    config.nx = 32;
    config.ny = 8;
    config.cell_m = 0.25;
    config.gravity = k_g;
    config.edges.west = west;
    Solver solver(config);
    std::vector<f64> bed(256, 0.0);
    std::vector<f64> source(256, 0.0);
    for (u32 y = 0; y < 8; ++y)
      source[y * 32] = 0.01;
    auto h = solver.depth();
    for (u32 i = 0; i < 256; ++i)
      h[i] = 0.05;
    const f64 initial = solver.surface_volume_m3();
    Inputs in;
    in.bed_m = bed;
    in.source_m_per_s = source;
    never_in = true;
    f64 last = 0.0;
    f64 lowest = 0.0;
    f64 remaining = 3.0;
    while (remaining > 0.0) {
      const f64 dt = solver.step(in, remaining);
      if (!(dt > 0.0)) break;
      remaining = dt == remaining ? 0.0 : remaining - dt;
      const f64 now = solver.ledger().edge_out_m3[0];
      if (now < last) never_in = false;
      last = now;
      lowest = now < lowest ? now : lowest;
    }
    took_in = -lowest;
    const auto& l = solver.ledger();
    account = solver.surface_volume_m3() + l.open_edge_out_m3 - initial - l.source_m3;
  };
  f64 open_in = 0.0;
  f64 outflow_in = 0.0;
  bool open_never = true;
  bool outflow_never = true;
  f64 open_account = 0.0;
  f64 outflow_account = 0.0;
  run(Edge::open, open_in, open_never, open_account);
  run(Edge::outflow, outflow_in, outflow_never, outflow_account);
  MESSAGE("an open edge took in " << open_in << " m^3; an outflow-only edge " << outflow_in);
  CHECK(open_in > 0.0);  // the defect W229 names is there to be removed
  CHECK_FALSE(open_never);
  CHECK(outflow_never);
  CHECK(outflow_in == 0.0);
  CHECK(std::fabs(outflow_account) <= 1e-12);
  CHECK(std::fabs(open_account) <= 1e-12);
}

TEST_CASE(
    "water_state: a basin draining through an outflow-only edge drains as through an open one") {
  // A sheet 5 cm deep on a bed falling west at 2 %, 24 x 8 cells of 0.25 m, n 0.03, 20 s: the flow
  // at the west edge points out all the way, so the outflow-only edge is the open edge's copied
  // ghost in every step and the two runs are the same bytes.
  const auto run = [](Edge west, u64& hash, f64& out) {
    Config config;
    config.nx = 24;
    config.ny = 8;
    config.cell_m = 0.25;
    config.gravity = k_g;
    config.edges.west = west;
    Solver solver(config);
    std::vector<f64> bed(192, 0.0);
    std::vector<f64> manning(192, 0.03);
    auto h = solver.depth();
    for (u32 y = 0; y < 8; ++y)
      for (u32 x = 0; x < 24; ++x) {
        bed[y * 24 + x] = 0.005 * x;
        h[y * 24 + x] = 0.05;
      }
    Inputs in;
    in.bed_m = bed;
    in.manning = manning;
    solver.advance(in, 20.0);
    hash = solver.state_hash();
    out = solver.ledger().edge_out_m3[0];
  };
  u64 open_hash = 0;
  u64 outflow_hash = 0;
  f64 open_out = 0.0;
  f64 outflow_out = 0.0;
  run(Edge::open, open_hash, open_out);
  run(Edge::outflow, outflow_hash, outflow_out);
  MESSAGE("drained " << open_out << " m^3 through the open edge, " << outflow_out
                     << " through the outflow-only edge");
  CHECK(open_out > 0.0);
  CHECK(outflow_hash == open_hash);
  CHECK(outflow_out == open_out);
}

TEST_CASE(
    "water_state: a straight channel settles on Manning's normal depth between a flux and a "
    "stage edge") {
  // W251's first case: the forest stream's channel at a slope of 2e-4 (normal depth 0.221 m), the
  // discharge in at a flux edge and out at a stage edge holding the normal depth's level abeam the
  // last cell (the ghost stands on that cell's bed). From the normal depth, 300 s (four gravity
  // waves' crossings of the 100 m and about five of the friction's relaxation times), then 60 s
  // read. Held: every cell's depth within max(0.05 h, 1 mm) of the normal depth (W176's bound
  // carried to a stream), the discharge through the stage edge and through the middle section
  // within 0.5 % of 0.10 m^3/s, the water counted.
  const f64 slope = 2e-4;
  const f64 hn = normal_depth(slope);
  Channel c;
  build_channel(c, slope, Edge::stage, [&](f64) { return hn; });
  c.in.edge_level_m[1] = c.bed[k_along - 1] + hn;
  const ChannelResult r = run_channel(c, 300.0, 60.0, 0.0, [&](f64) { return hn; });
  MESSAGE("normal depth " << hn << " m; worst departure " << r.worst_departure * 1000.0 << " mm at "
                          << r.worst_at_m << " m (bound " << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  report_profile(c, [&](f64) { return hn; });
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.in_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.account) <= 1e-12 * r.initial * 10.0);
}

TEST_CASE("water_state: the channel at the forest stream's steepest slope reports its departure") {
  // W251's second case: the same channel at 5e-4 (normal depth 0.168 m), the departure of its
  // settled level from normal depth along the 100 m: the first-order scheme's error over a gently
  // sloping bed, which the mixed tier's design only extrapolated (up to 5 mm over 100 m if every
  // face's error added). Reported along the reach; held to the bound the settle check uses,
  // max(0.05 h, 1 mm), and to the discharge within 0.5 %.
  const f64 slope = 5e-4;
  const f64 hn = normal_depth(slope);
  Channel c;
  build_channel(c, slope, Edge::stage, [&](f64) { return hn; });
  c.in.edge_level_m[1] = c.bed[k_along - 1] + hn;
  const ChannelResult r = run_channel(c, 300.0, 60.0, 0.0, [&](f64) { return hn; });
  MESSAGE("normal depth " << hn << " m; worst departure " << r.worst_departure * 1000.0 << " mm at "
                          << r.worst_at_m << " m (bound " << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  report_profile(c, [&](f64) { return hn; });
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
}

TEST_CASE(
    "water_state: a channel ending at a critical edge settles on the drawdown to critical "
    "depth") {
  // W251's third case: the channel at 2e-4 ending at a brink, a critical edge. The hydrostatic
  // closed form is the M2 drawdown from the normal depth to critical depth at the brink, (q^2 /
  // g)^(1/3) = 0.0437 m (Drawdown, above); the channel starts on it, 300 s, then 60 s read. Held:
  // the depth the edge passes at (2/3 of the last cell's specific energy, the ghost's) within
  // max(0.05 h_c, 1 mm) of critical depth; every cell, the last one included, within max(0.05 h,
  // 1 mm) of the drawdown (the scheme and the closed form are both hydrostatic, so the 4 d_c the
  // mixed tier's settle check leaves out behind a real brink, whose depth is not hydrostatic, is
  // not left out here); the discharge over the brink within 0.5 %. The last cell's departure is
  // printed.
  const f64 slope = 2e-4;
  const f64 hc = critical_depth();
  const Drawdown profile = drawdown(slope);
  Channel c;
  build_channel(c, slope, Edge::critical, [&](f64 d) { return profile.at(d); });
  const ChannelResult r = run_channel(c, 300.0, 60.0, 0.0, [&](f64 d) { return profile.at(d); });
  // The brink's depth: the ghost's, 2/3 of the last cells' specific energy, over the section.
  const auto h = c.solver->depth();
  const auto hu = c.solver->momentum_x();
  f64 brink = 0.0;
  f64 last = 0.0;
  for (u32 y = 0; y < k_across; ++y) {
    const u32 i = y * k_along + k_along - 1;
    const f64 u = hu[i] / h[i];
    brink += 2.0 * (h[i] + u * u / (2.0 * k_g)) / 3.0 / k_across;
    last += h[i] / k_across;
  }
  const f64 last_d = 0.5 * k_cell_m;
  MESSAGE("critical depth " << hc << " m; the brink's depth " << brink << " m, off "
                            << (brink - hc) * 1000.0 << " mm (bound " << stream_bound(hc) * 1000.0
                            << " mm)");
  MESSAGE("the last cell " << last << " m against the drawdown's " << profile.at(last_d) << " m at "
                           << last_d << " m upstream, off " << (last - profile.at(last_d)) * 1000.0
                           << " mm");
  MESSAGE("worst departure " << r.worst_departure * 1000.0 << " mm at " << r.worst_at_m
                             << " m (bound " << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  report_profile(c, [&](f64 d) { return profile.at(d); });
  CHECK(std::fabs(brink - hc) <= stream_bound(hc));
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
}

// The three cases above start on the answer they are held to, so they hold that an edge leaves a
// settled reach alone; on a short mild reach a copying edge does that too. The next three start off
// it and must reach it within the same bounds, so each edge has to do its work. Each settles for
// the time its own slowest mode needs to fall to a tenth of the discharge's bound (derived in the
// case; q = Q / b, and the 60 s read follows as above): 300 s, the first cases' time, is too short
// for a start 5 cm off (measured, 2026-12-04: out 1.5 %, 13 % and 21 % off Q at 300 s, as the modes
// say).

TEST_CASE("water_state: a channel started 5 cm over normal depth settles on it") {
  // The first case's channel (S 2e-4, a flux edge west, a stage edge east at h_n's level) started
  // 5 cm deeper than h_n in every cell, the discharge in each. The stage edge has to let the
  // surplus out and the flux edge keep Q coming in. An open edge in the stage edge's place lets the
  // level float at the outflow, so the surplus leaves only as fast as the reach's own flow carries
  // it. The time: the surplus rings as the reach's gravest gravity mode (a quarter wave, period 4 L
  // / sqrt(g h_n) = 272 s), damped by the friction's linearised rate on q, d(g h S_f)/dq = 2 g h
  // S_0 / q, so its amplitude falls as exp(-t / tau) with tau = q / (g h_n S_0) = 66 s; the start's
  // q' is about sqrt(g h_n) 5 cm = 2.6 q, so a tenth of the 0.5 % bound needs tau ln(3 / 5e-4) =
  // 573 s: 600 s.
  const f64 slope = 2e-4;
  const f64 hn = normal_depth(slope);
  Channel c;
  build_channel(c, slope, Edge::stage, [&](f64) { return hn + 0.05; });
  c.in.edge_level_m[1] = c.bed[k_along - 1] + hn;
  const ChannelResult r = run_channel(c, 600.0, 60.0, 0.0, [&](f64) { return hn; });
  MESSAGE("normal depth " << hn << " m from 5 cm over it; worst departure "
                          << r.worst_departure * 1000.0 << " mm at " << r.worst_at_m << " m (bound "
                          << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.in_m3_s - k_discharge) <= 0.005 * k_discharge);
}

TEST_CASE("water_state: a backwater behind a stage edge passes the flux edge's discharge") {
  // The same channel started at h_n, its stage edge holding a level 5 cm over h_n's: the reach
  // fills to the M1 backwater (Backwater, above) while the flux edge keeps Q coming in. Held: every
  // cell within max(0.05 h, 1 mm) of the M1 profile, and the discharge in, out and at mid-reach
  // within 0.5 % of Q. An open edge in the flux edge's place takes in whatever its cell carries, so
  // the reach's discharge follows the level held downstream rather than the station's Q.
  // The time: as the case above, the gravity mode damped at tau = q / (g h S_f), slowest where the
  // water is deepest and its friction least, at the stage edge: h 0.271 m, S_f 1.01e-4, tau 106 s;
  // tau ln(3 / 5e-4) = 922 s: 960 s.
  const f64 slope = 2e-4;
  const f64 hn = normal_depth(slope);
  const Backwater profile = backwater(slope, hn + 0.05);
  Channel c;
  build_channel(c, slope, Edge::stage, [&](f64) { return hn; });
  c.in.edge_level_m[1] = c.bed[k_along - 1] + hn + 0.05;
  const ChannelResult r = run_channel(c, 960.0, 60.0, 0.0, [&](f64 d) { return profile.at(d); });
  MESSAGE("M1 from " << profile.at(0.5 * k_cell_m) << " m at the stage edge to "
                     << profile.at(k_along * k_cell_m) << " m 100 m upstream; worst departure "
                     << r.worst_departure * 1000.0 << " mm at " << r.worst_at_m << " m (bound "
                     << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.in_m3_s - k_discharge) <= 0.005 * k_discharge);
}

TEST_CASE("water_state: a channel started at normal depth draws down to a critical edge") {
  // The third case's channel started at h_n everywhere instead of on the drawdown: the critical
  // edge has to draw the reach down to h_c at the brink. Held as the third case: the brink's depth
  // within max(0.05 h_c, 1 mm) of h_c, every cell within max(0.05 h, 1 mm) of the drawdown, the
  // discharge 0.5 %. An open edge in its place leaves the uniform flow it started on as it is.
  // The time: the drawdown is 27.7 m^3 below h_n over the 100 m (the M2 curve is still 0.169 m deep
  // at the flux edge), drained through a reach whose friction overdamps its gravity modes, so it
  // relaxes as the diffusive wave, D = q / (2 S_f); at the drawdown's mid-reach depth (0.148 m, S_f
  // 7.6e-4) D = 18.9 m^2/s and the gravest mode (flux one end, a fixed depth the other) decays at
  // tau = 4 L^2 / (pi^2 D) = 215 s (the kinematic advection only shortens it). The drain's residual
  // V0 / tau exp(-t / tau) at a tenth of the 0.5 % bound needs tau ln(V0 / (tau 5e-5)) = 1686 s:
  // 1800 s.
  const f64 slope = 2e-4;
  const f64 hn = normal_depth(slope);
  const f64 hc = critical_depth();
  const Drawdown profile = drawdown(slope);
  Channel c;
  build_channel(c, slope, Edge::critical, [&](f64) { return hn; });
  const ChannelResult r = run_channel(c, 1800.0, 60.0, 0.0, [&](f64 d) { return profile.at(d); });
  const auto h = c.solver->depth();
  const auto hu = c.solver->momentum_x();
  f64 brink = 0.0;
  for (u32 y = 0; y < k_across; ++y) {
    const u32 i = y * k_along + k_along - 1;
    const f64 u = hu[i] / h[i];
    brink += 2.0 * (h[i] + u * u / (2.0 * k_g)) / 3.0 / k_across;
  }
  MESSAGE("from h_n " << hn << " m: the brink's depth " << brink << " m against h_c " << hc
                      << " (bound " << stream_bound(hc) * 1000.0 << " mm); worst departure "
                      << r.worst_departure * 1000.0 << " mm at " << r.worst_at_m << " m (bound "
                      << r.worst_bound * 1000.0 << " mm)");
  MESSAGE("discharge out " << r.out_m3_s << ", in " << r.in_m3_s << ", mid-section " << r.mid_m3_s
                           << " m^3/s; drift over the window " << r.drift_m * 1000.0 << " mm");
  CHECK(std::fabs(brink - hc) <= stream_bound(hc));
  CHECK(r.within);
  CHECK(std::fabs(r.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(r.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
}

TEST_CASE("water_state: a pool at rest behind stage edges stays at rest to the bit") {
  // A pool at 0.5 m over a bumpy bed with dry islands, 32 x 24 cells of 0.25 m, stage edges at the
  // pool's level west, east and north, a wall south, 20 s. Every height is a binary fraction, so
  // every reconstruction is exact and each ghost is its cell to the bit: not one bit of the state
  // moves and every edge's sum is zero.
  Config config;
  config.nx = 32;
  config.ny = 24;
  config.cell_m = 0.25;
  config.gravity = k_g;
  config.edges.west = Edge::stage;
  config.edges.east = Edge::stage;
  config.edges.north = Edge::stage;
  Solver solver(config);
  const f64 level = 0.5;
  std::vector<f64> bed(32 * 24, 0.0);
  std::vector<f64> manning(32 * 24, 0.03);
  auto h = solver.depth();
  for (u32 y = 0; y < 24; ++y)
    for (u32 x = 0; x < 32; ++x) {
      const u32 i = y * 32 + x;
      bed[i] = static_cast<f64>(mix(x, y) % 24) / 64.0;           // 0 to 23/64 m
      if (x >= 12 && x < 16 && y >= 8 && y < 12) bed[i] = 0.625;  // an island
      const f64 d = level - bed[i];
      h[i] = d > 0.0 ? d : 0.0;
    }
  Inputs in;
  in.bed_m = bed;
  in.manning = manning;
  in.edge_level_m = {level, level, 0.0, level};
  const u64 before = solver.state_hash();
  const u64 steps = solver.advance(in, 20.0);
  MESSAGE(steps << " steps");
  CHECK(steps > 100u);
  CHECK(solver.state_hash() == before);
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    CHECK(solver.ledger().edge_out_m3[e] == 0.0);
  CHECK(solver.ledger().open_edge_out_m3 == 0.0);
}

TEST_CASE("water_state: each edge's sum closes the account") {
  // The four kinds together (build_four, above), 60 s: what crossed each edge is its own sum; the
  // four add to the total within the rounding of 60 s of sums; and the account closes with them,
  // surface + each edge's out - initial - sources - the clamp's round-off, within 1e-12 of the
  // water involved. The critical edge passes water out and the outflow-only edge never takes any
  // in; the flux edge's sum against its discharge times the time (the difference is the interior's
  // answer to the edge while it settles) and the stage edge's are reported.
  Four f;
  build_four(f);
  const f64 initial = f.solver->surface_volume_m3();
  f64 south_low = 0.0;
  f64 remaining = 60.0;
  while (remaining > 0.0) {
    const f64 dt = f.solver->step(f.in, remaining);
    REQUIRE(dt > 0.0);
    remaining = dt == remaining ? 0.0 : remaining - dt;
    const f64 s = f.solver->ledger().edge_out_m3[2];
    south_low = s < south_low ? s : south_low;
  }
  const auto& l = f.solver->ledger();
  const f64 each = l.edge_out_m3[0] + l.edge_out_m3[1] + l.edge_out_m3[2] + l.edge_out_m3[3];
  const f64 surface = f.solver->surface_volume_m3();
  const f64 involved = initial + std::fabs(l.source_m3) + std::fabs(l.edge_out_m3[0]) +
                       std::fabs(l.edge_out_m3[1]) + std::fabs(l.edge_out_m3[2]) +
                       std::fabs(l.edge_out_m3[3]);
  const f64 account = surface + each - initial - l.source_m3 - l.roundoff_m3;
  MESSAGE("west (flux) " << l.edge_out_m3[0] << ", east (critical) " << l.edge_out_m3[1]
                         << ", south (outflow-only) " << l.edge_out_m3[2] << ", north (stage) "
                         << l.edge_out_m3[3] << " m^3; total " << l.open_edge_out_m3 << "; account "
                         << account << " of " << involved << "; roundoff " << l.roundoff_m3);
  CHECK(std::fabs(each - l.open_edge_out_m3) <= 1e-13 * involved);
  CHECK(std::fabs(account) <= 1e-12 * involved);
  MESSAGE("the flux edge took in " << -l.edge_out_m3[0] << " m^3 against the " << 0.05 * 60.0
                                   << " m^3 its discharge asked");
  CHECK(l.edge_out_m3[1] > 0.0);
  CHECK(south_low >= 0.0);
}

TEST_CASE(
    "water_state: the baked edges' bytes are the same twice, at any thread count and on "
    "every toolchain") {
  // The four kinds' run, 20 s: once on the calling thread, again, and once on four workers three
  // rows a job, the same state hash all three times; and the pin, taken on MSVC, which GCC and
  // Clang must reproduce (the ghosts are + - * /, sqrt and core/math's cube root, the flux edge's
  // Newton stops at the first step that does not fall, and every edge's sum is taken by rows in row
  // order).
  Four one;
  build_four(one);
  one.solver->advance(one.in, 20.0);
  Four two;
  build_four(two);
  two.solver->advance(two.in, 20.0);
  jobs::JobSystemConfig jc;
  jc.performance_workers = 4;
  jc.efficiency_workers = 1;
  jc.pin_threads = false;
  jobs::JobSystem pool(jc);
  Four many;
  build_four(many, 3);
  many.solver->advance(many.in, 20.0, &pool);
  CHECK(one.solver->state_hash() == two.solver->state_hash());
  CHECK(one.solver->state_hash() == many.solver->state_hash());
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    CHECK(one.solver->ledger().edge_out_m3[e] == many.solver->ledger().edge_out_m3[e]);
  constexpr u64 k_pinned = 9606666158137184278ull;  // MSVC 14.51, 2026-12-05 (W260's push)
  const u64 hash = one.solver->state_hash();
  if (hash != k_pinned) MESSAGE("replacement: constexpr u64 k_pinned = " << hash << "ull;");
  CHECK(hash == k_pinned);
}

TEST_CASE("water_state: a step's length is known before it is taken, its edges' ghosts in it") {
  // W436: a still pool of 0.1 m whose east edge holds 0.4 m outside. The ghost's wave is twice the
  // cells', so the step is shorter than the cells alone allow, and it is the length asked for
  // first, to the bit. Asking changes nothing of the state.
  Config config;
  config.nx = 8;
  config.ny = 4;
  config.cell_m = 0.25;
  config.edges.east = Edge::stage;
  Solver solver(config);
  for (f64& h : solver.depth())
    h = 0.1;
  std::vector<f64> bed(32, 0.0);
  Inputs in;
  CHECK(solver.stable_step(in) == 0.0);  // no bed: the inputs do not fit
  in.bed_m = bed;
  in.edge_level_m[1] = 0.4;
  const u64 before = solver.state_hash();
  const f64 cells = solver.stable_step();
  const f64 with_ghosts = solver.stable_step(in);
  CHECK(solver.state_hash() == before);
  CHECK(with_ghosts > 0.0);
  CHECK(with_ghosts < cells);
  CHECK(solver.step(in, 1.0) == with_ghosts);
}

TEST_CASE(
    "water_state: a step refuses a flux edge's negative discharge and a stage edge's "
    "unbounded level") {
  Config config;
  config.nx = 4;
  config.ny = 3;
  config.edges.west = Edge::flux;
  config.edges.east = Edge::stage;
  Solver solver(config);
  std::vector<f64> bed(12, 0.0);
  Inputs in;
  in.bed_m = bed;
  in.edge_discharge_m3_per_s[0] = -1.0;
  CHECK(solver.step(in, 1.0) == 0.0);
  in.edge_discharge_m3_per_s[0] = 1.0;
  in.edge_level_m[1] = std::numeric_limits<f64>::infinity();
  CHECK(solver.step(in, 1.0) == 0.0);
  in.edge_level_m[1] = 0.1;
  CHECK(solver.step(in, 1.0) > 0.0);
  CHECK(solver.ledger().steps == 1u);
}
