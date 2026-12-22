// The foam a front makes (roadmap W193; docs/subsystems/water_state.md, "A front, and the foam it
// makes"): a carried quantity fed by what the step loses at a bore or a jump, where the water
// enters it fast enough to take air in, and by nothing else. Each case's bound is stated beside it
// with the reason for it.
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::FoamWater;
using water_state::Inputs;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_plume_m = 0.25;  // in fresh water a decay of one second (foam_config)

void add_foam(Config& config, FoamWater water = FoamWater::fresh) {
  config.gravity = k_g;
  config.carried = 1;
  config.carried_config[0] = water_state::foam_config(config, water, k_plume_m);
}

// What the account leaves over: the amount held, what left by the edges and what decayed, less what
// there was and what was made, each a number the solver gives.
f64 account_left(const Solver& solver, f64 initial) {
  const water_state::CarriedLedger& a = solver.ledger().carried[0];
  return solver.carried_total(0) + a.open_edge_out + a.decayed -
         (initial + a.source + a.from_dissipation + a.exchange);
}

// A dam a metre deep breaking onto still water 0.2 m deep, along x or along y: 40 m of 0.1 m cells,
// the dam at 15 m. Its bore stands 0.508 m deep (2.5 times what it runs into) and takes that water
// in at 2.96 m/s, three times the foam's gate.
constexpr u32 k_dam_cells = 400;
constexpr f64 k_dam_cell_m = 0.1;
constexpr f64 k_dam_at_m = 15.0;
constexpr f64 k_dam_high = 1.0;
constexpr f64 k_dam_low = 0.2;

Config dam_config(bool along_y = false) {
  Config config;
  config.nx = along_y ? 1 : k_dam_cells;
  config.ny = along_y ? k_dam_cells : 1;
  config.cell_m = k_dam_cell_m;
  add_foam(config);
  return config;
}

void fill_dam(Solver& solver) {
  for (u32 i = 0; i < k_dam_cells; ++i)
    solver.depth()[i] = (i + 0.5) * k_dam_cell_m <= k_dam_at_m ? k_dam_high : k_dam_low;
}

// Where Stoker's bore stands at time t (SWASHES 4.1.1, as water_state_tests.cpp's stoker_cm).
f64 dam_bore_at(f64 t) {
  const f64 sl = std::sqrt(k_g * k_dam_high);
  const auto f = [&](f64 c) {
    const f64 a = sl - c;
    const f64 b = c * c - k_g * k_dam_low;
    return -8.0 * k_g * k_dam_low * c * c * a * a + b * b * (c * c + k_g * k_dam_low);
  };
  f64 lo = std::sqrt(k_g * k_dam_low);
  f64 hi = sl;
  const bool low_sign = f(lo) > 0.0;
  for (int i = 0; i < 200; ++i) {
    const f64 mid = 0.5 * (lo + hi);
    if ((f(mid) > 0.0) == low_sign)
      lo = mid;
    else
      hi = mid;
  }
  const f64 cm = 0.5 * (lo + hi);
  return k_dam_at_m + t * 2.0 * cm * cm * (sl - cm) / (cm * cm - k_g * k_dam_low);
}

}  // namespace

TEST_CASE("water_state: the foam's numbers are the page's") {
  // docs/experiments/water-state-grounding.md, "The foam's numbers". The amount a joule makes is
  // the depth of air 0.4 J a square metre holds a plume's depth down, share / (rho g d).
  Config config;
  config.gravity = k_g;
  const water_state::CarriedConfig fresh =
      water_state::foam_config(config, FoamWater::fresh, k_plume_m);
  const water_state::CarriedConfig salt =
      water_state::foam_config(config, FoamWater::salt, k_plume_m);
  CHECK(fresh.fronts_only);
  CHECK(fresh.min_speed_m_per_s == 1.0);
  CHECK(fresh.decay_s == 1.0);
  CHECK(salt.decay_s == 2.6);
  CHECK(fresh.per_joule * 1000.0 * k_g * k_plume_m == doctest::Approx(0.4).epsilon(1e-12));
  CHECK(salt.per_joule == fresh.per_joule);
  // Twice the plume's depth: half the air a joule, and twice the time to clear in fresh water.
  const water_state::CarriedConfig deep =
      water_state::foam_config(config, FoamWater::fresh, 2.0 * k_plume_m);
  CHECK(deep.per_joule == doctest::Approx(0.5 * fresh.per_joule).epsilon(1e-12));
  CHECK(deep.decay_s == 2.0);
}

TEST_CASE(
    "water_state: a front's speed is the water's into it, whoever watches and from any side") {
  // A jump from 0.2 m to 0.8 m: the momentum balance across it (Belanger) gives the speed at which
  // the shallow water enters, sqrt(g h2 (h1 + h2) / (2 h1)) = 4.429 m/s, and mass the deep side's.
  constexpr f64 h1 = 0.2;
  constexpr f64 h2 = 0.8;
  constexpr f64 dry = 1e-9;
  constexpr f64 rise = water_state::k_front_rise;
  const f64 enter = std::sqrt(k_g * h2 * (h1 + h2) / (2.0 * h1));
  const f64 leave = enter * h1 / h2;
  const auto speed = [&](f64 hl, f64 ul, f64 hr, f64 ur) {
    return water_state::front_speed(k_g, dry, rise, hl, ul, hr, ur);
  };
  // Standing, carried along by 3 m/s either way, and with its sides exchanged.
  for (const f64 drift : {0.0, 3.0, -3.0, -enter}) {
    CAPTURE(drift);
    CHECK(speed(h1, enter + drift, h2, leave + drift) == doctest::Approx(enter).epsilon(1e-12));
    CHECK(speed(h2, -leave + drift, h1, -enter + drift) == doctest::Approx(enter).epsilon(1e-12));
  }
  // No front: still water of two depths, water drawing apart, the same depth both sides (a wall's
  // mirrored ghost, however hard the water strikes it), a dry side, a rise under the least one, and
  // water that meets deeper water slower than its own waves run.
  CHECK(speed(h1, 0.0, h2, 0.0) == 0.0);
  CHECK(speed(h1, -enter, h2, -leave) == 0.0);
  CHECK(speed(h1, enter, h1, -enter) == 0.0);
  CHECK(speed(0.0, enter, h2, 0.0) == 0.0);
  CHECK(speed(1.0, 4.0, 1.0 + 0.9 * rise, 0.0) == 0.0);
  CHECK(speed(1.0, 0.5, 1.5, 0.0) == 0.0);
}

TEST_CASE("water_state: a still pool makes no foam at any tick") {
  // Two pools at two levels with a dry wall between them, each over a stepped bed, 600 steps. Every
  // height is a binary fraction, so the lake stays at rest to the bit (water_state_tests.cpp) and
  // the bound is zero: a face between a deep cell and a shallow one is no front.
  Config config;
  config.nx = 48;
  config.ny = 32;
  config.cell_m = 0.5;
  add_foam(config);
  Solver solver(config);
  std::vector<f64> bed(solver.cell_count());
  for (u32 y = 0; y < config.ny; ++y) {
    for (u32 x = 0; x < config.nx; ++x) {
      const u32 i = solver.index(x, y);
      const f64 eta = x < 24 ? 1.5 : 0.75;
      bed[i] = x == 23 || x == 24 ? 2.0 : static_cast<f64>((x * 5 + y * 3) % 11) / 16.0;
      solver.depth()[i] = eta > bed[i] ? eta - bed[i] : 0.0;
    }
  }
  Inputs in;
  in.bed_m = bed;
  u32 lit = 0;
  for (u32 n = 0; n < 600; ++n) {
    REQUIRE(solver.step(in, 1.0 / 60.0) > 0.0);
    for (const f64 a : solver.carried(0))
      lit += a != 0.0 ? 1u : 0u;
  }
  CHECK(lit == 0u);
  CHECK(solver.ledger().carried[0].from_dissipation == 0.0);
}

TEST_CASE(
    "water_state: a dam's break makes foam at its bore, as much as the bore's loss pays for") {
  // Each step's source is worked out again from the state before it, by the front's own frame: the
  // front between two cells moves at c = (h_l u_l - h_r u_r) / (h_l - h_r), and the shallow side's
  // water meets it at |u - c|. In the cells beside a face where that is past its own waves' speed
  // and the gate's, on a rise of at least k_front_rise, the dissipation the step gives out (no
  // friction here, so the scheme's loss alone) times the amount a joule makes is what the account
  // must have gained: to 1e-9, some thousand times the rounding of 317 steps' sums.
  const Config config = dam_config();
  const water_state::CarriedConfig& foam = config.carried_config[0];
  Solver solver(config);
  fill_dam(solver);
  std::vector<f64> bed(k_dam_cells, 0.0);
  Inputs in;
  in.bed_m = bed;
  std::vector<f64> h(k_dam_cells), u(k_dam_cells);
  std::vector<u8> beside(k_dam_cells);
  f64 expected = 0.0;
  f64 remaining = 2.0;
  while (remaining > 0.0) {
    for (u32 x = 0; x < k_dam_cells; ++x) {
      h[x] = solver.depth()[x];
      u[x] = solver.momentum_x()[x] / h[x];
      beside[x] = 0;
    }
    for (u32 x = 1; x < k_dam_cells; ++x) {
      const f64 hl = h[x - 1];
      const f64 hr = h[x];
      const f64 low = std::min(hl, hr);
      if (std::fabs(hl - hr) < water_state::k_front_rise * low || !(u[x - 1] > u[x])) continue;
      const f64 c = (hl * u[x - 1] - hr * u[x]) / (hl - hr);
      const f64 enters = std::fabs((hl < hr ? u[x - 1] : u[x]) - c);
      if (enters >= std::sqrt(k_g * low) && enters >= foam.min_speed_m_per_s)
        beside[x - 1] = beside[x] = 1;
    }
    const f64 dt = solver.step(in, remaining);
    REQUIRE(dt > 0.0);
    for (u32 x = 0; x < k_dam_cells; ++x)
      if (beside[x] != 0)
        expected += foam.per_joule * solver.dissipation()[x] * dt * solver.cell_area_m2();
    if (dt == remaining) break;
    remaining -= dt;
  }
  const f64 made = solver.ledger().carried[0].from_dissipation;
  REQUIRE(expected > 0.0);
  CHECK(std::fabs(made - expected) <= 1e-9 * expected);

  // Where it is. Ahead of the bore's own smear, half a metre, there is none but the smear's tail (a
  // part in 1e12 in a port of the step's arithmetic; held to 1e-6); behind the dam, where the water
  // only draws down, none at all, since foam rides the water and that runs one way.
  const f64 bore = dam_bore_at(2.0);
  f64 held = 0.0;
  f64 ahead = 0.0;
  f64 behind = 0.0;
  f64 lost = 0.0;
  f64 lost_at_fronts = 0.0;
  for (u32 x = 0; x < k_dam_cells; ++x) {
    const f64 at = (x + 0.5) * k_dam_cell_m;
    const f64 q = solver.carried(0)[x];
    CHECK(q >= 0.0);
    held += q;
    if (at > bore + 0.5) ahead += q;
    if (at < k_dam_at_m - 0.5) behind += q;
    if (std::fabs(at - bore) <= 1.0) {
      lost += solver.dissipation()[x];
      if (beside[x] != 0) lost_at_fronts += solver.dissipation()[x];
    }
  }
  MESSAGE("dam: " << made << " m3 of air made; the bore at " << bore << " m; "
                  << lost_at_fronts / lost << " of the loss within a metre of it feeds the foam");
  CHECK(ahead <= 1e-6 * held);
  CHECK(behind == 0.0);
  // A first-order front is spread over about eight faces, the weakest under the least rise: 0.91 of
  // its loss is taken in the port, held to four fifths.
  CHECK(lost_at_fronts >= 0.8 * lost);
}

TEST_CASE("water_state: the foam's account closes and its bytes are one on every toolchain") {
  // Held + out + decayed = made, to 1e-12 of what was made: 317 steps' sums of doubles. Then the
  // state's hash with the foam in it: the pin. Only + - * / and sqrt decide it and core/math's exp
  // gives the decay, so MSVC, GCC and Clang must agree; a deliberate change to the step or to a
  // number of the foam's replaces it, with the reason in the commit.
  Solver solver(dam_config());
  fill_dam(solver);
  std::vector<f64> bed(k_dam_cells, 0.0);
  Inputs in;
  in.bed_m = bed;
  solver.advance(in, 2.0);
  const f64 made = solver.ledger().carried[0].from_dissipation;
  REQUIRE(made > 0.0);
  CHECK(solver.ledger().carried[0].decayed > 0.0);
  CHECK(std::fabs(account_left(solver, 0.0)) <= 1e-12 * made);
  constexpr u64 k_pinned = 15692517979025891395ull;
  const u64 hash = solver.state_hash();
  if (hash != k_pinned) MESSAGE("replacement: constexpr u64 k_pinned = " << hash << "ull;");
  CHECK(hash == k_pinned);
  // The same break along y makes the same foam: the faces across y are fronts by the same rule.
  Solver turned(dam_config(true));
  fill_dam(turned);
  turned.advance(in, 2.0);
  CHECK(std::fabs(turned.ledger().carried[0].from_dissipation - made) <= 1e-12 * made);
}

TEST_CASE("water_state: a bore too slow to take air in makes no foam") {
  // SWASHES' dam break, 5 mm onto 1 mm: a true bore, two and a half times the depth it runs into,
  // whose water enters at 0.17 m/s against the gate's 1 m/s. It loses energy and makes nothing; the
  // same bore with the gate taken away does, so the gate is what kept it dark.
  for (const bool gated : {true, false}) {
    CAPTURE(gated);
    Config config;
    config.nx = 400;
    config.ny = 1;
    config.cell_m = 10.0 / 400.0;
    add_foam(config);
    if (!gated) config.carried_config[0].min_speed_m_per_s = 0.0;
    Solver solver(config);
    std::vector<f64> bed(config.nx, 0.0);
    for (u32 x = 0; x < config.nx; ++x)
      solver.depth()[x] = (x + 0.5) * config.cell_m <= 5.0 ? 0.005 : 0.001;
    Inputs in;
    in.bed_m = bed;
    solver.advance(in, 6.0);
    CHECK(solver.ledger().scheme_loss_j > 0.0);
    if (gated)
      CHECK(solver.ledger().carried[0].from_dissipation == 0.0);
    else
      CHECK(solver.ledger().carried[0].from_dissipation > 0.0);
  }
}

TEST_CASE("water_state: a patch of foam with no source fades by e in its stated time") {
  // Still water with a patch on it, in fresh water and salt: after decay_s each cell holds 1/e of
  // what it had. The step's factor is exp(-dt / tau) exactly, so the bound is the rounding of one
  // factor a step over some hundred steps, 1e-12.
  for (const FoamWater water : {FoamWater::fresh, FoamWater::salt}) {
    Config config;
    config.nx = 24;
    config.ny = 16;
    config.cell_m = 0.5;
    add_foam(config, water);
    Solver solver(config);
    std::vector<f64> bed(solver.cell_count(), 0.0);
    for (u32 y = 0; y < config.ny; ++y) {
      for (u32 x = 0; x < config.nx; ++x) {
        const u32 i = solver.index(x, y);
        solver.depth()[i] = 1.0;
        if (x >= 8 && x < 14 && y >= 5 && y < 11) solver.carried(0)[i] = 0.02;
      }
    }
    const f64 initial = solver.carried_total(0);
    Inputs in;
    in.bed_m = bed;
    solver.advance(in, config.carried_config[0].decay_s);
    const f64 e = std::exp(1.0);
    CHECK(solver.carried_total(0) == doctest::Approx(initial / e).epsilon(1e-12));
    CHECK(solver.carried(0)[solver.index(10, 7)] == doctest::Approx(0.02 / e).epsilon(1e-12));
    CHECK(solver.carried(0)[solver.index(2, 2)] == 0.0);
    CHECK(std::fabs(account_left(solver, initial)) <= 1e-12 * initial);
  }
}

TEST_CASE("water_state: a standing jump makes foam at the rate of Belanger's head loss") {
  // Water 0.2 m deep running at 4.43 m/s (a Froude number of 3.2) into its sequent depth of 0.8 m,
  // held there by the level at the east edge: a jump that stands still, where the surface rises
  // nowhere in time and the white never stops. The power lost a metre of width is
  // rho g q (h2 - h1)^3 / (4 h1 h2), and the foam made is that times the amount a joule makes. Held
  // to 2 % over the two seconds after ten (0.4 % under in the port: the front's last face, under
  // the least rise).
  constexpr f64 h1 = 0.2;
  constexpr f64 h2 = 0.8;
  Config config;
  config.nx = 200;
  config.ny = 1;
  config.cell_m = 0.1;
  config.edges.west = Edge::open;
  config.edges.east = Edge::stage;
  add_foam(config);
  Solver solver(config);
  std::vector<f64> bed(config.nx, 0.0);
  const f64 q = h1 * std::sqrt(k_g * h2 * (h1 + h2) / (2.0 * h1));
  for (u32 x = 0; x < config.nx; ++x) {
    solver.depth()[x] = x < 100 ? h1 : h2;
    solver.momentum_x()[x] = q;
  }
  Inputs in;
  in.bed_m = bed;
  in.edge_level_m[1] = h2;
  solver.advance(in, 10.0);
  const f64 made10 = solver.ledger().carried[0].from_dissipation;
  solver.advance(in, 2.0);
  const f64 rate = (solver.ledger().carried[0].from_dissipation - made10) / 2.0;
  const f64 rise = h2 - h1;
  const f64 power = 1000.0 * k_g * q * rise * rise * rise / (4.0 * h1 * h2) * config.cell_m;
  const f64 expected = config.carried_config[0].per_joule * power;
  MESSAGE("standing jump: " << rate / expected << " of the head loss's foam");
  CHECK(std::fabs(rate - expected) <= 0.02 * expected);
  // None upstream of the jump: the water there comes in clean and runs one way.
  f64 upstream = 0.0;
  for (u32 x = 0; x < 98; ++x)
    upstream += solver.carried(0)[x];
  CHECK(upstream == 0.0);
}

TEST_CASE("water_state: water that loses energy with no front makes no foam") {
  // Three flows with the gate's speed taken away, so the front's test alone keeps them dark: a
  // sheet running down a plane at twice its waves' speed with all its loss in friction, a stream
  // over a calm sill, and a wave of a third of the depth running into still water, whose face the
  // scheme smears and wears down but which is no jump.
  const auto run = [](Config config, const std::vector<f64>& bed, const std::vector<f64>& depth,
                      const std::vector<f64>& momentum, f64 manning, f64 level, f64 seconds) {
    add_foam(config);
    config.carried_config[0].min_speed_m_per_s = 0.0;
    Solver solver(config);
    for (u32 x = 0; x < config.nx; ++x) {
      solver.depth()[x] = depth[x];
      solver.momentum_x()[x] = momentum[x];
    }
    std::vector<f64> n(config.nx, manning);
    Inputs in;
    in.bed_m = bed;
    in.manning = n;
    in.edge_level_m[1] = level;
    REQUIRE(solver.advance(in, seconds) > 0u);
    CHECK(solver.ledger().scheme_loss_j + solver.ledger().friction_work_j > 0.0);
    CHECK(solver.ledger().carried[0].from_dissipation == 0.0);
    CHECK(solver.carried_total(0) == 0.0);
  };
  SUBCASE("a run on a plane") {
    Config config;
    config.nx = 200;
    config.ny = 1;
    config.cell_m = 0.5;
    config.edges.west = Edge::open;
    config.edges.east = Edge::open;
    constexpr f64 slope = 0.05;
    constexpr f64 n = 0.03;
    constexpr f64 h = 0.3;
    const f64 speed = std::cbrt(h * h) * std::sqrt(slope) / n;  // Manning's, 3.3 m/s
    std::vector<f64> bed(config.nx), depth(config.nx, h), momentum(config.nx, h * speed);
    for (u32 x = 0; x < config.nx; ++x)
      bed[x] = (config.nx - x) * config.cell_m * slope;
    run(config, bed, depth, momentum, n, 0.0, 20.0);
  }
  SUBCASE("a calm sill") {
    Config config;
    config.nx = 300;
    config.ny = 1;
    config.cell_m = 0.1;
    config.edges.west = Edge::open;
    config.edges.east = Edge::stage;
    std::vector<f64> bed(config.nx, 0.0), depth(config.nx), momentum(config.nx, 0.5);
    for (u32 x = 0; x < config.nx; ++x) {
      if (x >= 140 && x < 160) bed[x] = 0.2;
      depth[x] = 1.0 - bed[x];
    }
    run(config, bed, depth, momentum, 0.0, 1.0, 60.0);
  }
  SUBCASE("a wave that is no jump") {
    Config config;
    config.nx = 600;
    config.ny = 1;
    config.cell_m = 0.1;
    std::vector<f64> bed(config.nx, 0.0), depth(config.nx), momentum(config.nx);
    for (u32 x = 0; x < config.nx; ++x) {
      const f64 s = (x * config.cell_m - 20.0) / 3.0;
      depth[x] = 1.0 + 0.3 * std::exp(-s * s);
      // A simple wave to the east: u = 2 (sqrt(g h) - sqrt(g h0)).
      momentum[x] = depth[x] * 2.0 * (std::sqrt(k_g * depth[x]) - std::sqrt(k_g));
    }
    run(config, bed, depth, momentum, 0.0, 0.0, 8.0);
  }
}
