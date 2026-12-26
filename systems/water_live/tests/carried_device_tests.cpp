// The carried quantities on the card (roadmap W193; docs/subsystems/water_live.md, "Carried
// quantities"): the foam and the dissipation that feeds it held to domain/water_state's reference
// on its own cases, and a grid that carries nothing held to the same water as one that carries.
//
// A plane of amounts is held to the bound the depth and the momenta are
// (water_live_device_tests.cpp, at the head): S x 2^-23 of what there is after S steps. The
// dissipation is a new quantity with a bound of its own: it is a difference of energies over the
// step's length, so single precision leaves an absolute rounding of about rho E 2^-24 / dt in it, E
// the energy over the density a cell holds and dt the step, once for each operation that makes it,
// some sixty with those of its four faces. The steps here are all 1/128 s, under the stable step
// and exact in both precisions, so both forms take the same steps and dt never runs short.
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::DeviceStep;
using water_live::Ops;
using water_live::StepOptions;
using water_live_test::open_device;
using water_state::Config;
using water_state::Edge;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_rho = 1000.0;
constexpr f64 k_ulp_f32 = 1.0 / 16777216.0;  // 2^-24
constexpr f32 k_dt = 1.0f / 128.0f;

const char* ops_name(Ops ops) { return ops == Ops::fixed ? "fixed" : "native"; }

struct Flow {
  Config config;
  std::vector<f64> bed, manning, h;
  std::vector<f64> hu;  // empty: still
  std::array<f64, water_state::k_edge_count> level{};
};

void add_foam(Config& config) {
  config.gravity = k_g;
  config.carried = 1;
  config.carried_config[0] = water_state::foam_config(config, water_state::FoamWater::fresh, 0.25);
}

// foam_tests.cpp's dam at twice the size, two metres onto 0.4 m in 200 cells of 0.2 m along either
// axis: the same flow cell for cell, so its bore opens the same gate, and one whose stable step is
// over 1/128 s.
constexpr f64 k_dam_high = 2.0;
constexpr f64 k_dam_low = 0.4;

Flow dam(bool along_y) {
  Flow f;
  constexpr u32 n = 200;
  f.config.nx = along_y ? 1 : n;
  f.config.ny = along_y ? n : 1;
  f.config.cell_m = 0.2;
  add_foam(f.config);
  f.bed.assign(n, 0.0);
  f.h.resize(n);
  for (u32 i = 0; i < n; ++i)
    f.h[i] = (i + 0.5) * f.config.cell_m <= 15.0 ? k_dam_high : k_dam_low;
  return f;
}

void load(DeviceStep& step, const gfx::Device& device, const Flow& f, Ops ops) {
  std::string error;
  StepOptions options;
  options.ops = ops;
  const std::vector<f64> zero(f.h.size(), 0.0);
  REQUIRE_MESSAGE(step.create(device, f.config, options, &error), error);
  REQUIRE_MESSAGE(step.set_bed(f.bed, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(f.manning, &error), error);
  if (f.config.edges.east == Edge::stage) {
    REQUIRE_MESSAGE(step.set_edges({}, f.level, 0.0, &error), error);
  }
  REQUIRE_MESSAGE(step.write_state(f.h, f.hu.empty() ? zero : f.hu, zero, &error), error);
}

void run_reference(Solver& solver, const Flow& f, u32 steps) {
  Inputs in;
  in.bed_m = f.bed;
  in.manning = f.manning;
  in.edge_level_m = f.level;
  for (u32 s = 0; s < steps; ++s)
    REQUIRE(solver.step(in, static_cast<f64>(k_dt)) == static_cast<f64>(k_dt));
}

f64 l1(std::span<const f64> got, std::span<const f64> want) {
  f64 off = 0.0;
  f64 all = 0.0;
  for (usize i = 0; i < want.size(); ++i) {
    off += std::fabs(got[i] - want[i]);
    all += std::fabs(want[i]);
  }
  return off / all;
}

f64 most_off(std::span<const f64> got, std::span<const f64> want) {
  f64 m = 0.0;
  for (usize i = 0; i < want.size(); ++i)
    m = std::max(m, std::fabs(got[i] - want[i]));
  return m;
}

// The dissipation's rounding, W/m^2, for water at most h_max deep (the head of this file).
f64 dissipation_bound(f64 h_max) {
  return 64.0 * k_rho * 0.5 * k_g * h_max * h_max * k_ulp_f32 / static_cast<f64>(k_dt);
}

}  // namespace

TEST_CASE("water_live: a bore's foam and dissipation on the card are the reference's") {
  // The dam along x and along y, 256 steps (2 s), both forms of the arithmetic. The foam's bound
  // takes it that both sides open and close a cell's gate on the same step; one that turns a step
  // apart is about 1e-4 of the foam, over the bound, so a small excess here is looked for there
  // first and the bound stays.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_steps = 256;
  for (const bool along_y : {false, true}) {
    CAPTURE(along_y);
    const Flow f = dam(along_y);
    Solver reference(f.config);
    std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
    // The gate is open to the end, so what is compared is a bore being fed and not one fading.
    run_reference(reference, f, k_steps - 32);
    const f64 made_before = reference.ledger().carried[0].from_dissipation;
    run_reference(reference, f, 32);
    REQUIRE(reference.ledger().carried[0].from_dissipation > made_before);
    for (const Ops ops : {Ops::native, Ops::fixed}) {
      CAPTURE(ops_name(ops));
      DeviceStep step;
      load(step, device, f, ops);
      CHECK(step.state_planes() == 6u);
      std::string error;
      REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
      const usize cells = f.h.size();
      std::vector<f64> h(cells), hu(cells), hv(cells), foam(cells), lost(cells);
      REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
      REQUIRE_MESSAGE(step.read_carried(0, foam, &error), error);
      REQUIRE_MESSAGE(step.read_dissipation(lost, &error), error);
      const f64 off_h = l1(h, reference.depth());
      const f64 off_foam = l1(foam, reference.carried(0));
      const f64 off_lost = most_off(lost, reference.dissipation());
      MESSAGE("dam along " << (along_y ? "y" : "x") << " (" << ops_name(ops) << "): depth off "
                           << off_h << ", foam " << off_foam << " (relative L1), dissipation "
                           << off_lost << " W/m2 at most, bound "
                           << dissipation_bound(k_dam_high));
      CHECK(off_h <= k_steps * 2.0 * k_ulp_f32);
      CHECK(off_foam <= k_steps * 2.0 * k_ulp_f32);
      CHECK(off_lost <= dissipation_bound(k_dam_high));
    }
  }
}

TEST_CASE("water_live: a standing jump's foam on the card is the reference's, term or no term") {
  // foam_tests.cpp's standing jump, 0.2 m at 4.43 m/s into 0.8 m held at the east edge, on 0.2 m
  // cells for three seconds, carrying the foam as ADR-0080 decided it and the foam with ADR-0091's
  // proposed term. The first is fed for the instants the jump takes to settle and then only fades;
  // the second is fed throughout. Both are held to the dam's bound.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_steps = 384;
  constexpr f64 h1 = 0.2;
  constexpr f64 h2 = 0.8;
  Flow f;
  constexpr u32 n = 200;
  f.config.nx = n;
  f.config.ny = 1;
  f.config.cell_m = 0.2;
  f.config.edges.west = Edge::open;
  f.config.edges.east = Edge::stage;
  add_foam(f.config);
  f.config.carried = 2;
  f.config.carried_config[1] = f.config.carried_config[0];
  f.config.carried_config[1].standing_fronts = true;
  f.level[1] = h2;
  f.bed.assign(n, 0.0);
  f.h.resize(n);
  for (u32 x = 0; x < n; ++x)
    f.h[x] = x < n / 2 ? h1 : h2;
  f.hu.assign(n, h1 * std::sqrt(k_g * h2 * (h1 + h2) / (2.0 * h1)));
  Solver reference(f.config);
  std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
  std::copy(f.hu.begin(), f.hu.end(), reference.momentum_x().begin());
  run_reference(reference, f, k_steps);
  REQUIRE(reference.carried_total(0) > 0.0);
  REQUIRE(reference.carried_total(1) > reference.carried_total(0));
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    DeviceStep step;
    load(step, device, f, ops);
    std::string error;
    REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
    for (u32 k = 0; k < 2; ++k) {
      CAPTURE(k);
      std::vector<f64> foam(f.h.size());
      REQUIRE_MESSAGE(step.read_carried(k, foam, &error), error);
      const f64 off = l1(foam, reference.carried(k));
      MESSAGE("standing jump (" << ops_name(ops) << "), quantity " << k << ": off " << off
                                << " (relative L1)");
      CHECK(off <= k_steps * 2.0 * k_ulp_f32);
    }
  }
}

TEST_CASE(
    "water_live: an advance leaves the foam and the dissipation where its last step put them") {
  // An advance records whole batches, and the steps after its time runs out have no length: they
  // copy the state from one buffer to the other, the carried planes with it. Were they left out the
  // amount would be an earlier step's.
  gfx::Device device;
  if (!open_device(device)) return;
  const Flow f = dam(false);
  Solver reference(f.config);
  std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
  Inputs in;
  in.bed_m = f.bed;
  reference.advance(in, 1.0);
  DeviceStep step;
  load(step, device, f, Ops::native);
  std::string error;
  const u64 steps = step.advance(1.0, &error);
  REQUIRE_MESSAGE(steps > 0, error);
  std::vector<f64> foam(f.h.size()), lost(f.h.size());
  REQUIRE_MESSAGE(step.read_carried(0, foam, &error), error);
  REQUIRE_MESSAGE(step.read_dissipation(lost, &error), error);
  CHECK(l1(foam, reference.carried(0)) <= static_cast<f64>(steps) * 2.0 * k_ulp_f32);
  CHECK(*std::max_element(lost.begin(), lost.end()) > 0.0);
}

TEST_CASE("water_live: the bed friction's work on the card is the reference's") {
  // A sheet 0.1 m deep let go on a plane of 2 %, Manning's n 0.03, for a second: no front, so the
  // foam stays dark, while a second quantity fed by the whole dissipation counts the friction's
  // work. That quantity is held in every cell to the dissipation's rounding made each step and the
  // S x 2^-23 of what is there; it has no gate, since rounding may open one a step early.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_steps = 128;
  constexpr f64 k_per_joule = 1e-3;
  Flow f;
  f.config.nx = 96;
  f.config.ny = 1;
  f.config.cell_m = 0.5;
  f.config.edges.east = Edge::open;
  add_foam(f.config);
  f.config.carried = 2;
  f.config.carried_config[1].per_joule = k_per_joule;
  f.bed.resize(f.config.nx);
  for (u32 x = 0; x < f.config.nx; ++x)
    f.bed[x] = 0.02 * f.config.cell_m * (f.config.nx - x);
  f.manning.assign(f.config.nx, 0.03);
  f.h.assign(f.config.nx, 0.1);
  Solver reference(f.config);
  std::copy(f.h.begin(), f.h.end(), reference.depth().begin());
  run_reference(reference, f, k_steps);
  REQUIRE(reference.ledger().friction_work_j > 0.0);
  CHECK(reference.ledger().carried[0].from_dissipation == 0.0);
  CHECK(reference.carried_total(0) == 0.0);
  const f64 rounding = dissipation_bound(0.1);
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    DeviceStep step;
    load(step, device, f, ops);
    std::string error;
    REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
    std::vector<f64> foam(f.h.size()), fed(f.h.size()), lost(f.h.size());
    REQUIRE(step.read_carried(0, foam, &error));
    REQUIRE(step.read_carried(1, fed, &error));
    REQUIRE(step.read_dissipation(lost, &error));
    const std::span<const f64> want = reference.carried(1);
    const f64 most = *std::max_element(want.begin(), want.end());
    const f64 off_fed = most_off(fed, want);
    const f64 off_lost = most_off(lost, reference.dissipation());
    MESSAGE("sheet (" << ops_name(ops) << "): dissipation off " << off_lost << " W/m2 of "
                      << reference.dissipation()[48] << ", the fed quantity " << off_fed << " of "
                      << most);
    CHECK(*std::max_element(foam.begin(), foam.end()) == 0.0);
    CHECK(off_lost <= rounding);
    CHECK(off_fed <=
          k_steps * (k_per_joule * rounding * static_cast<f64>(k_dt) + 2.0 * k_ulp_f32 * most));
  }
}

TEST_CASE("water_live: a carried concentration makes no new extremum on the card") {
  // The reference's case: a concentration between 0.2 and 0.8 over water that a dam's break sets
  // moving on a bumpy bed in a closed basin. The update is the depth's with the same weights, so a
  // cell's amount stays between 0.2 and 0.8 of its depth but for each step's rounding of the two,
  // half an ulp of the deepest water each: S x 2^-23 x 0.6 m. And what the basin holds stays, to
  // S x 2^-23 of it.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_steps = 1280;
  Flow f;
  f.config.nx = 60;
  f.config.ny = 30;
  f.config.cell_m = 0.25;
  f.config.gravity = k_g;
  f.config.carried = 1;
  const u32 cells = f.config.nx * f.config.ny;
  const auto mix = [](u32 x, u32 y) {
    u32 v = x * 0x9e3779b1u ^ (y + 0x7f4a7c15u) * 0x85ebca77u;
    v ^= v >> 15;
    v *= 0x2c1b3c6du;
    return v ^ (v >> 12);
  };
  std::vector<f64> amount(cells);
  f.bed.resize(cells);
  f.h.resize(cells);
  f64 before = 0.0;
  for (u32 y = 0; y < f.config.ny; ++y) {
    for (u32 x = 0; x < f.config.nx; ++x) {
      const u32 i = y * f.config.nx + x;
      f.bed[i] = 0.05 * static_cast<f64>(mix(x / 2, y / 2) % 13) / 13.0;
      f.h[i] = (x < 20 ? 0.6 : 0.2) - f.bed[i];
      amount[i] = (0.2 + 0.6 * static_cast<f64>(mix(y, x) % 1000) / 999.0) * f.h[i];
      before += static_cast<f64>(static_cast<f32>(amount[i]));
    }
  }
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    DeviceStep step;
    load(step, device, f, ops);
    std::string error;
    REQUIRE_MESSAGE(step.write_carried(0, amount, &error), error);
    REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
    std::vector<f64> h(cells), hu(cells), hv(cells), q(cells);
    REQUIRE(step.read_state(h, hu, hv, &error));
    REQUIRE(step.read_carried(0, q, &error));
    const f64 slack = k_steps * 2.0 * k_ulp_f32 * 0.6;
    u32 out = 0;
    f64 after = 0.0;
    for (u32 i = 0; i < cells; ++i) {
      if (q[i] < 0.2 * h[i] - slack || q[i] > 0.8 * h[i] + slack) ++out;
      after += q[i];
    }
    MESSAGE("carried (" << ops_name(ops) << "): held " << (after - before) / before);
    CHECK(out == 0u);
    CHECK(std::fabs(after - before) <= k_steps * 2.0 * k_ulp_f32 * before);
  }
}

TEST_CASE("water_live: a still pool makes no foam on the card and a patch fades by e") {
  // A metre of still water on a flat bed with a patch of foam: after the fresh foam's one second
  // the patch holds 1/e of what it had, and no other cell any. The factor a step is exp(-dt / tau)
  // to a few ulps (Vulkan allows the native one 3 + 2|x| ulps, and the division under it 2.5 of a
  // hundredth), so the bound is eight half-ulps a step.
  gfx::Device device;
  if (!open_device(device)) return;
  constexpr u32 k_steps = 128;
  Flow f;
  f.config.nx = 40;
  f.config.ny = 24;
  f.config.cell_m = 0.5;
  add_foam(f.config);
  const u32 cells = f.config.nx * f.config.ny;
  f.bed.assign(cells, 0.0);
  f.h.assign(cells, 1.0);
  std::vector<f64> patch(cells, 0.0);
  for (u32 y = 8; y < 14; ++y)
    for (u32 x = 10; x < 18; ++x)
      patch[y * f.config.nx + x] = 0.03125;
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    DeviceStep step;
    load(step, device, f, ops);
    std::string error;
    std::vector<f64> foam(cells);
    REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
    REQUIRE(step.read_carried(0, foam, &error));
    CHECK(*std::max_element(foam.begin(), foam.end()) == 0.0);
    REQUIRE_MESSAGE(step.write_carried(0, patch, &error), error);
    REQUIRE_MESSAGE(step.run_steps(k_steps, k_dt, &error), error);
    REQUIRE(step.read_carried(0, foam, &error));
    u32 off = 0;
    for (u32 i = 0; i < cells; ++i) {
      const f64 want = patch[i] / std::exp(1.0);
      if (std::fabs(foam[i] - want) > k_steps * 8.0 * k_ulp_f32 * want) ++off;
    }
    CHECK(off == 0u);
  }
}

TEST_CASE(
    "water_live: a grid that carries nothing keeps four planes, and one that carries steps the "
    "same water") {
  // Nothing carried: four planes, a ledger's buffer with nothing behind it. Here the same dam with
  // its foam gives the bytes of the one without in the four planes the two have in common, so
  // carrying changes no water. That a grid with none steps the bytes it stepped before it could
  // carry any is held by no case: the other device cases compare runs of one build with each other
  // and pin no number. It is checked by hand, the hashes "400 steps: gather ..." prints
  // (water_live_device_tests.cpp) from a build of each side on one card.
  gfx::Device device;
  if (!open_device(device)) return;
  const Flow with = dam(false);
  Flow without = with;
  without.config.carried = 0;
  const usize cells = with.h.size();
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(ops_name(ops));
    DeviceStep a;
    DeviceStep b;
    load(a, device, without, ops);
    load(b, device, with, ops);
    const u64 plane = cells * sizeof(f32);
    CHECK(a.state_planes() == water_live::k_state_planes);
    CHECK(a.state_buffer(0).size == water_live::k_state_planes * plane);
    CHECK(a.ledger_buffer().size == sizeof(water_live::WaterLedger));
    CHECK(b.state_buffer(0).size == (water_live::k_state_planes + 2) * plane);
    std::string error;
    REQUIRE_MESSAGE(a.run_steps(200, k_dt, &error), error);
    REQUIRE_MESSAGE(b.run_steps(200, k_dt, &error), error);
    std::vector<f32> pa(a.state_planes() * cells), pb(b.state_planes() * cells);
    REQUIRE(a.read_state_bits(pa, &error));
    REQUIRE(b.read_state_bits(pb, &error));
    CHECK(std::memcmp(pa.data(), pb.data(), pa.size() * sizeof(f32)) == 0);
    std::vector<f64> out(cells);
    CHECK_FALSE(a.read_dissipation(out, &error));
    CHECK_FALSE(a.read_carried(0, out, &error));
    CHECK_FALSE(b.read_carried(1, out, &error));
  }
  // What the card does not carry it refuses at create.
  std::string error;
  DeviceStep refused;
  StepOptions stored;
  stored.stored_faces = true;
  CHECK_FALSE(refused.create(device, with.config, stored, &error));
  CHECK(error.find("stored faces") != std::string::npos);
  Config many = with.config;
  many.carried = water_state::k_max_carried + 1;
  CHECK_FALSE(refused.create(device, many, StepOptions{}, &error));
}
