// The baked edges on the card (roadmap W229 and W251; docs/subsystems/water_live.md, "The edges"):
// the reference's outflow-only, flux, stage and critical edges in the step on
// the device, held to domain/water_state's reference and to the closed forms its cases hold it to
// (domain/water_state/tests/edge_tests.cpp). The bounds against the reference are W175's argument
// (water_live_device_tests.cpp's head): S steps of single precision add at most S x 2^-23 of the
// water involved.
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
using water_live::Ops;
using water_live::StepOptions;
using water_state::Config;
using water_state::Edge;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_ulp_f32 = 1.0 / 16777216.0;  // 2^-24
constexpr f32 k_no_limit = std::numeric_limits<f32>::infinity();

std::string ops_name(Ops ops) { return ops == Ops::fixed ? "fixed" : "native"; }

bool open_device(gfx::Device& device) {
  std::string error;
  if (device.create(gfx::DeviceOptions{}, &error)) return true;
  MESSAGE("no Vulkan device: " << error);
  return false;
}

u32 mix(u32 x, u32 y) {
  u32 h = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
  h ^= h >> 15;
  h *= 0x2c1b3c6du;
  h ^= h >> 12;
  return h;
}

// ---- the four kinds together (the reference's build_four) ---------------------------------------

struct Four {
  Config config;
  std::vector<f64> bed, manning, source, h;
  std::array<f64, water_state::k_edge_count> discharge{}, level{};
};

Four four_case() {
  Four f;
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
  f.level[3] = f.bed[(f.config.ny - 1) * f.config.nx + f.config.nx / 2] + 0.02;
  return f;
}

void load(DeviceStep& step, gfx::Device& device, const Config& config, const std::vector<f64>& bed,
          const std::vector<f64>& manning, const std::vector<f64>& source,
          const std::vector<f64>& h, const std::vector<f64>& hu,
          const std::array<f64, water_state::k_edge_count>& discharge,
          const std::array<f64, water_state::k_edge_count>& level, const StepOptions& options) {
  std::string error;
  REQUIRE_MESSAGE(step.create(device, config, options, &error), error);
  const std::vector<f64> zero(h.size(), 0.0);
  REQUIRE_MESSAGE(step.set_bed(bed, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(manning, &error), error);
  REQUIRE_MESSAGE(step.set_source(source, 1, false, &error), error);
  REQUIRE_MESSAGE(step.set_edges(discharge, level, 0.0, &error), error);
  REQUIRE_MESSAGE(step.write_state(h, hu.empty() ? zero : hu, zero, &error), error);
}

// ---- the straight channel (the reference's case)
// -------------------------------------------------

constexpr f64 k_cell_m = 0.25;
constexpr u32 k_across = 14;
constexpr u32 k_along = 400;
constexpr f64 k_discharge = 0.10;
constexpr f64 k_manning = 0.04;
constexpr f64 k_q = k_discharge / 3.5;

f64 normal_depth(f64 slope) { return std::pow(k_q * k_manning / std::sqrt(slope), 0.6); }
f64 critical_depth() { return std::cbrt(k_q * k_q / k_g); }
f64 stream_bound(f64 h) { return 0.05 * h > 0.001 ? 0.05 * h : 0.001; }

// The M2 drawdown to a brink, as the reference's case integrates it (edge_tests.cpp, Drawdown).
struct Drawdown {
  std::vector<f64> depth, distance;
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

struct CardChannel {
  f64 worst = 0.0;  // the largest |h - expected| over the cells held, m
  bool within = true;
  f64 out_m3_s = 0.0;
  f64 mid_m3_s = 0.0;
  f64 brink = 0.0;  // 2/3 of the last cells' specific energy, over the section
};

// The channel on the card from `start`, 300 s, then 60 s read; every cell more than `skip_m` from
// the east end held against `expected` within W176's bound carried to a stream.
template <class Start, class Expected>
CardChannel run_card_channel(gfx::Device& device, f64 slope, Edge east, f64 skip_m, Start start,
                             Expected expected) {
  Config config;
  config.nx = k_along;
  config.ny = k_across;
  config.cell_m = k_cell_m;
  config.gravity = k_g;
  config.edges.west = Edge::flux;
  config.edges.east = east;
  const u32 cells = k_along * k_across;
  std::vector<f64> bed(cells), manning(cells, k_manning), h(cells), hu(cells, k_q);
  const f64 length = k_along * k_cell_m;
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_along; ++x) {
      const f64 d = length - (x + 0.5) * k_cell_m;
      bed[y * k_along + x] = slope * d;
      h[y * k_along + x] = start(d);
    }
  std::array<f64, water_state::k_edge_count> discharge{k_discharge, 0.0, 0.0, 0.0};
  std::array<f64, water_state::k_edge_count> level{};
  level[1] = bed[k_along - 1] + start(0.5 * k_cell_m);
  DeviceStep step;
  load(step, device, config, bed, manning, {}, h, hu, discharge, level, StepOptions{});
  std::string error;
  REQUIRE(step.advance(300.0, &error) > 0u);
  water_live::Ledger before;
  REQUIRE(step.read_ledger(before, &error));
  REQUIRE(step.advance(60.0, &error) > 0u);
  water_live::Ledger after;
  REQUIRE(step.read_ledger(after, &error));
  std::vector<f64> hv(cells);
  REQUIRE(step.read_state(h, hu, hv, &error));
  CardChannel r;
  r.out_m3_s = (after.open_edge_m3[1] - before.open_edge_m3[1]) / 60.0;
  for (u32 y = 0; y < k_across; ++y) {
    r.mid_m3_s += hu[y * k_along + k_along / 2] * k_cell_m;
    const u32 i = y * k_along + k_along - 1;
    const f64 u = hu[i] / h[i];
    r.brink += 2.0 * (h[i] + u * u / (2.0 * k_g)) / 3.0 / k_across;
  }
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_along; ++x) {
      const f64 d = length - (x + 0.5) * k_cell_m;
      if (d < skip_m) continue;
      const f64 off = std::fabs(h[y * k_along + x] - expected(d));
      if (off > stream_bound(expected(d))) r.within = false;
      r.worst = off > r.worst ? off : r.worst;
    }
  return r;
}

}  // namespace

TEST_CASE("water_live: the baked edges on the card are the reference's") {
  // The four kinds together (a flux edge, a critical edge, an outflow-only edge and a stage edge,
  // with a spring, a drain and Manning's friction), 20 s, through the reference and through the
  // card in both arithmetics and both forms of the faces. Each edge's own sum and the volume are
  // held to the reference's at S x 2^-23 of the water involved, the card's own balance at
  // S x 2^-24, and the depth and the momenta cell by cell in L1 at S x 2^-23, as W175's count is.
  gfx::Device device;
  if (!open_device(device)) return;
  const Four f = four_case();
  Solver reference(f.config);
  std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
  Inputs in;
  in.bed_m = f.bed;
  in.manning = f.manning;
  in.source_m_per_s = f.source;
  in.edge_discharge_m3_per_s = f.discharge;
  in.edge_level_m = f.level;
  const f64 initial = reference.surface_volume_m3();
  reference.advance(in, 20.0);
  const auto& rl = reference.ledger();
  const f64 involved = initial + std::fabs(rl.source_m3) + std::fabs(rl.edge_out_m3[0]) +
                       std::fabs(rl.edge_out_m3[1]) + std::fabs(rl.edge_out_m3[2]) +
                       std::fabs(rl.edge_out_m3[3]);
  MESSAGE("reference: " << rl.steps << " steps; west " << rl.edge_out_m3[0] << ", east "
                        << rl.edge_out_m3[1] << ", south " << rl.edge_out_m3[2] << ", north "
                        << rl.edge_out_m3[3] << " m3; volume " << reference.surface_volume_m3());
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
    load(step, device, f.config, f.bed, f.manning, f.source, f.h, {}, f.discharge, f.level,
         options);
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
    CHECK(l.open_edge_m3[2] >= 0.0);  // the outflow-only edge took nothing in
    f64 dh = 0.0, du = 0.0, nh = 0.0, nu = 0.0;
    for (u32 i = 0; i < cells; ++i) {
      dh += std::fabs(h[i] - reference.depth()[i]);
      du += std::fabs(hu[i] - reference.momentum_x()[i]);
      nh += std::fabs(reference.depth()[i]);
      nu += std::fabs(reference.momentum_x()[i]);
    }
    MESSAGE("  cell by cell: L1 h " << dh / nh << ", hu " << du / nu);
    CHECK(dh / nh <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
    CHECK(du / nu <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
  }
}

TEST_CASE("water_live: an outflow-only edge takes nothing in on the card") {
  // W229's case on the card: a spring along the west edge's cells on a flat bed, 3 s, one step at a
  // time with the ledger read after each. The outflow-only edge's sum never falls; an open edge in
  // the same run takes water in (the defect, there to be removed).
  gfx::Device device;
  if (!open_device(device)) return;
  for (const Edge west : {Edge::open, Edge::outflow}) {
    CAPTURE(static_cast<u32>(west));
    Config config;
    config.nx = 32;
    config.ny = 8;
    config.cell_m = 0.25;
    config.gravity = k_g;
    config.edges.west = west;
    std::vector<f64> bed(256, 0.0), source(256, 0.0), h(256, 0.05);
    for (u32 y = 0; y < 8; ++y)
      source[y * 32] = 0.01;
    DeviceStep step;
    load(step, device, config, bed, {}, source, h, {}, {}, {}, StepOptions{});
    std::string error;
    f64 time = 0.0;
    f64 last = 0.0;
    f64 lowest = 0.0;
    bool never_in = true;
    u32 steps = 0;
    while (time < 3.0 && steps < 10000) {
      REQUIRE(step.run_steps(1, k_no_limit, &error));
      water_live::Ledger l;
      REQUIRE(step.read_ledger(l, &error));
      time = l.time_s;
      ++steps;
      if (l.open_edge_m3[0] < last) never_in = false;
      last = l.open_edge_m3[0];
      lowest = std::min(lowest, last);
    }
    MESSAGE(std::string_view{west == Edge::open ? "open" : "outflow-only"}
            << ": " << steps << " steps, took in " << -lowest << " m3");
    if (west == Edge::open) {
      CHECK(lowest < 0.0);
    } else {
      CHECK(never_in);
      CHECK(lowest == 0.0);
    }
  }
}

TEST_CASE("water_live: a pool at rest behind stage edges stays at rest to the bit on the card") {
  // The reference's pool: 0.5 m over a bed of binary fractions with an island, stage edges west,
  // east and north at its level, 20 s. Every height is exact in single precision too, so each
  // ghost is its cell to the bit and not one bit of the state moves; every edge's sum is zero.
  gfx::Device device;
  if (!open_device(device)) return;
  Config config;
  config.nx = 32;
  config.ny = 24;
  config.cell_m = 0.25;
  config.gravity = k_g;
  config.edges.west = Edge::stage;
  config.edges.east = Edge::stage;
  config.edges.north = Edge::stage;
  const f64 level = 0.5;
  std::vector<f64> bed(32 * 24), manning(32 * 24, 0.03), h(32 * 24);
  for (u32 y = 0; y < 24; ++y)
    for (u32 x = 0; x < 32; ++x) {
      const u32 i = y * 32 + x;
      bed[i] = static_cast<f64>(mix(x, y) % 24) / 64.0;
      if (x >= 12 && x < 16 && y >= 8 && y < 12) bed[i] = 0.625;
      h[i] = level - bed[i] > 0.0 ? level - bed[i] : 0.0;
    }
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    StepOptions options;
    options.ops = ops;
    DeviceStep step;
    load(step, device, config, bed, manning, {}, h, {}, {}, {level, level, 0.0, level}, options);
    std::string error;
    const u64 before = step.state_hash(&error);
    const u64 steps = step.advance(20.0, &error);
    MESSAGE(ops_name(ops) << ": " << steps << " steps");
    CHECK(steps > 100u);
    CHECK(step.state_hash(&error) == before);
    water_live::Ledger l;
    REQUIRE(step.read_ledger(l, &error));
    for (u32 e = 0; e < water_live::k_edge_count; ++e)
      CHECK(l.open_edge_m3[e] == 0.0);
  }
}

TEST_CASE(
    "water_live: a channel on the card settles on Manning's normal depth and on the "
    "drawdown to a brink") {
  // The reference's first and third closed-form cases on the card: the forest stream's channel at
  // 2e-4 between a flux edge and a stage edge at the normal depth's level, every cell within
  // max(0.05 h, 1 mm) of the normal depth and the discharge within 0.5 %; and ending at a critical
  // edge, the brink's depth within max(0.05 h_c, 1 mm) of critical depth, every cell, the last one
  // included, within the bound of the drawdown (both hydrostatic, so nothing is left out at the
  // brink, as on the CPU), the discharge within 0.5 %.
  gfx::Device device;
  if (!open_device(device)) return;
  const f64 slope = 2e-4;
  const f64 hn = normal_depth(slope);
  const CardChannel normal = run_card_channel(
      device, slope, Edge::stage, 0.0, [&](f64) { return hn; }, [&](f64) { return hn; });
  MESSAGE("normal depth " << hn << " m: worst departure " << normal.worst * 1000.0 << " mm; out "
                          << normal.out_m3_s << ", mid " << normal.mid_m3_s << " m3/s");
  CHECK(normal.within);
  CHECK(std::fabs(normal.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(normal.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
  const f64 hc = critical_depth();
  const Drawdown profile = drawdown(slope);
  const CardChannel brink = run_card_channel(
      device, slope, Edge::critical, 0.0, [&](f64 d) { return profile.at(d); },
      [&](f64 d) { return profile.at(d); });
  MESSAGE("critical depth " << hc << " m: the brink's " << brink.brink << " m; worst departure "
                            << brink.worst * 1000.0 << " mm; out " << brink.out_m3_s << ", mid "
                            << brink.mid_m3_s << " m3/s");
  CHECK(std::fabs(brink.brink - hc) <= stream_bound(hc));
  CHECK(brink.within);
  CHECK(std::fabs(brink.out_m3_s - k_discharge) <= 0.005 * k_discharge);
  CHECK(std::fabs(brink.mid_m3_s - k_discharge) <= 0.005 * k_discharge);
}
