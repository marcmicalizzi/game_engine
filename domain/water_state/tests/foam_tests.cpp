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

// A dam a metre deep breaking onto still water 0.2 m deep, along x or along y: 40 m of 0.1 m cells
// unless a case asks for others, the dam at 15 m. Its bore stands 0.508 m deep (2.5 times what it
// runs into) and takes that water in at 2.96 m/s, three times the speed that takes air in.
constexpr f64 k_dam_length_m = 40.0;
constexpr f64 k_dam_cell_m = 0.1;
constexpr f64 k_dam_at_m = 15.0;
constexpr f64 k_dam_high = 1.0;
constexpr f64 k_dam_low = 0.2;

Config dam_config(bool along_y = false, f64 cell_m = k_dam_cell_m) {
  const u32 cells = static_cast<u32>(k_dam_length_m / cell_m + 0.5);
  Config config;
  config.nx = along_y ? 1 : cells;
  config.ny = along_y ? cells : 1;
  config.cell_m = cell_m;
  add_foam(config);
  return config;
}

void fill_dam(Solver& solver) {
  const f64 cell_m = solver.config().cell_m;
  for (u32 i = 0; i < solver.cell_count(); ++i)
    solver.depth()[i] = (i + 0.5) * cell_m <= k_dam_at_m ? k_dam_high : k_dam_low;
}

// One step of a one-row run over a flat bed with no friction and no source, and the energy (J) it
// lost in the cells that each reading of the foam's source would feed, worked out again from the
// state before the step and the depth after it. Nothing but the transport moves such water, so the
// depth after the step is the transport's and the dissipation it gives out is the scheme's loss.
struct FrontLoss {
  f64 dt = 0.0;
  f64 found = 0.0;     // beside a front whose water enters at `gate` or faster
  f64 rising = 0.0;    // and rising as a breaking wave: ADR-0080's gate, the default
  f64 standing = 0.0;  // that, or beside a front that stands: with ADR-0091's term
  std::vector<u8> beside;  // the cells of `found`
};

FrontLoss watched_step(Solver& solver, const Inputs& in, f64 max_dt, f64 gate) {
  const u32 cells = solver.cell_count();
  std::vector<f64> h(cells), u(cells);
  std::vector<u8> stands(cells, 0);
  FrontLoss out;
  out.beside.assign(cells, 0);
  for (u32 x = 0; x < cells; ++x) {
    h[x] = solver.depth()[x];
    u[x] = solver.momentum_x()[x] / h[x];
  }
  for (u32 x = 1; x < cells; ++x) {
    const f64 hl = h[x - 1];
    const f64 hr = h[x];
    const f64 low = std::min(hl, hr);
    const f64 high = std::max(hl, hr);
    if (std::fabs(hl - hr) < water_state::k_front_rise * low || !(u[x - 1] > u[x])) continue;
    // By the front's own frame: it moves at c, and the shallow side's water meets it at |u - c|.
    const f64 c = (hl * u[x - 1] - hr * u[x]) / (hl - hr);
    const f64 shallow = hl < hr ? u[x - 1] : u[x];
    const f64 deep = hl < hr ? u[x] : u[x - 1];
    const f64 enters = std::fabs(shallow - c);
    if (enters < std::sqrt(k_g * low) || enters < gate) continue;
    out.beside[x - 1] = out.beside[x] = 1;
    // Shooting over the ground on the shallow side and not on the deep one.
    if (std::fabs(shallow) >= std::sqrt(k_g * low) && std::fabs(deep) < std::sqrt(k_g * high))
      stands[x - 1] = stands[x] = 1;
  }
  out.dt = solver.step(in, max_dt);
  for (u32 x = 0; x < cells; ++x) {
    if (out.beside[x] == 0) continue;
    const f64 joules = solver.dissipation()[x] * out.dt * solver.cell_area_m2();
    // Kennedy's onset, 0.65 sqrt(g h), h the depth before the step.
    const bool rises = (solver.depth()[x] - h[x]) / out.dt >= 0.65 * std::sqrt(k_g * h[x]);
    out.found += joules;
    if (rises) out.rising += joules;
    if (rises || stands[x] != 0) out.standing += joules;
  }
  return out;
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
  // the depth of air 0.2 J a square metre holds a plume's depth down: holding V cubic metres of air
  // at a depth d takes rho g V d, so a joule of which the share 0.2 goes there holds
  // V = 0.2 / (rho g d), and per_joule times rho g d is the share again.
  Config config;
  config.gravity = k_g;
  const water_state::CarriedConfig fresh =
      water_state::foam_config(config, FoamWater::fresh, k_plume_m);
  const water_state::CarriedConfig salt =
      water_state::foam_config(config, FoamWater::salt, k_plume_m);
  CHECK(fresh.fronts_only);
  CHECK_FALSE(fresh.standing_fronts);  // ADR-0091's term is proposed: nobody has it unasked
  CHECK(water_state::k_breaking_rise == 0.65);
  CHECK(fresh.min_speed_m_per_s == 1.0);
  CHECK(fresh.decay_s == 1.0);
  CHECK(salt.decay_s == 2.6);
  CHECK(fresh.per_joule * 1000.0 * k_g * k_plume_m == doctest::Approx(0.2).epsilon(1e-12));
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

TEST_CASE("water_state: a jump that stands is told from a bore that runs") {
  // The two tests that say which fronts feed the foam. front_stands reads the ground's frame: the
  // jump above, standing, shoots at 4.43 m/s against its waves' 1.40 and leaves at 1.11 against
  // 2.80, from either side; the same front running into still water does not shoot over the ground,
  // and carried along by 3 m/s it shoots on both sides.
  constexpr f64 h1 = 0.2;
  constexpr f64 h2 = 0.8;
  const f64 enter = std::sqrt(k_g * h2 * (h1 + h2) / (2.0 * h1));
  const f64 leave = enter * h1 / h2;
  CHECK(water_state::front_stands(k_g, h1, enter, h2, leave));
  CHECK(water_state::front_stands(k_g, h2, -leave, h1, -enter));
  CHECK_FALSE(water_state::front_stands(k_g, h1, 0.0, h2, leave - enter));
  CHECK_FALSE(water_state::front_stands(k_g, h1, enter + 3.0, h2, leave + 3.0));
  // surface_breaks: a metre of water breaks where it rises at 0.65 sqrt(g h) = 2.036 m/s, a part in
  // a hundred either side of it; water that stands or falls does not.
  const f64 dt = 0.01;
  const f64 onset = 0.65 * std::sqrt(k_g) * dt;
  CHECK(water_state::surface_breaks(k_g, 1.0, 1.0 + 1.01 * onset, dt));
  CHECK_FALSE(water_state::surface_breaks(k_g, 1.0, 1.0 + 0.99 * onset, dt));
  CHECK_FALSE(water_state::surface_breaks(k_g, 1.0, 1.0, dt));
  CHECK_FALSE(water_state::surface_breaks(k_g, 1.0, 0.9, dt));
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
  // Each step's source is worked out again from the state before it and the depth after it
  // (watched_step). The loss in the cells beside a front whose surface rises as a breaking wave's,
  // ADR-0080's gate, times the amount a joule makes is what the account must have gained: to 1e-9,
  // some thousand times the rounding of 317 steps' sums. The gate's own time is the last half
  // second, when the bore has left the dam and runs as it will go on running.
  const Config config = dam_config();
  const water_state::CarriedConfig& foam = config.carried_config[0];
  Solver solver(config);
  fill_dam(solver);
  const u32 cells = solver.cell_count();
  std::vector<f64> bed(cells, 0.0);
  Inputs in;
  in.bed_m = bed;
  f64 fed = 0.0;
  f64 fed_late = 0.0;
  FrontLoss last;
  f64 remaining = 2.0;
  while (remaining > 0.0) {
    last = watched_step(solver, in, remaining, foam.min_speed_m_per_s);
    REQUIRE(last.dt > 0.0);
    fed += last.rising;
    if (remaining <= 0.5) fed_late += last.rising;
    if (last.dt == remaining) break;
    remaining -= last.dt;
  }
  const f64 made = solver.ledger().carried[0].from_dissipation;
  const f64 expected = foam.per_joule * fed;
  REQUIRE(expected > 0.0);
  CHECK(std::fabs(made - expected) <= 1e-9 * expected);
  // The gate lights a bore that moves.
  CHECK(fed_late > 0.0);

  // Where it is. Ahead of the bore's own smear, half a metre, there is none but the smear's tail,
  // held to 1e-6; behind the dam, where the water only draws down, none at all, since foam rides
  // the water and that runs one way.
  const f64 bore = dam_bore_at(2.0);
  f64 held = 0.0;
  f64 ahead = 0.0;
  f64 behind = 0.0;
  f64 lost = 0.0;
  f64 lost_at_fronts = 0.0;
  for (u32 x = 0; x < cells; ++x) {
    const f64 at = (x + 0.5) * k_dam_cell_m;
    const f64 q = solver.carried(0)[x];
    CHECK(q >= 0.0);
    held += q;
    if (at > bore + 0.5) ahead += q;
    if (at < k_dam_at_m - 0.5) behind += q;
    if (std::fabs(at - bore) <= 1.0) {
      lost += solver.dissipation()[x];
      if (last.beside[x] != 0) lost_at_fronts += solver.dissipation()[x];
    }
  }
  MESSAGE("dam: " << made << " m3 of air made; the bore at " << bore << " m; "
                  << lost_at_fronts / lost << " of the loss near it is beside a front");
  CHECK(ahead <= 1e-6 * held);
  CHECK(behind == 0.0);
  // What finds the front finds the most of it: a first-order one is spread over about eight faces,
  // the weakest under the least rise, and four fifths of its loss is to be beside the rest.
  CHECK(lost_at_fronts >= 0.8 * lost);
}

TEST_CASE("water_state: how much of a bore's loss passes the gate, by the cell") {
  // For the owner, with ADR-0091. A first-order step spreads a bore over some cells, so its surface
  // rises over the time the bore takes to cross them and the rise falls as the cell grows, while
  // the gate's onset stays. This is the same dam on 0.1 m cells and on the live scenes' 0.25 m,
  // and the share of the loss beside the front that the gate lets through once the bore runs, from
  // 1.5 s to 2 s. The share is measured and not held: a bore the gate keeps dark on the wide cells
  // is an answer to be read, and no constant moves to change it. What is held on both is that the
  // solver feeds what the gate says and nothing else, and that the standing term adds nothing to a
  // bore running into still water.
  for (const f64 cell_m : {0.1, 0.25}) {
    CAPTURE(cell_m);
    Config config = dam_config(false, cell_m);
    config.carried = 2;
    config.carried_config[1] = config.carried_config[0];
    config.carried_config[1].standing_fronts = true;
    const water_state::CarriedConfig& foam = config.carried_config[0];
    Solver solver(config);
    fill_dam(solver);
    std::vector<f64> bed(solver.cell_count(), 0.0);
    Inputs in;
    in.bed_m = bed;
    f64 fed = 0.0;
    f64 fed_standing = 0.0;
    f64 found_late = 0.0;
    f64 fed_late = 0.0;
    f64 standing_late = 0.0;
    f64 remaining = 2.0;
    while (remaining > 0.0) {
      const FrontLoss s = watched_step(solver, in, remaining, foam.min_speed_m_per_s);
      REQUIRE(s.dt > 0.0);
      fed += s.rising;
      fed_standing += s.standing;
      if (remaining <= 0.5) {
        found_late += s.found;
        fed_late += s.rising;
        standing_late += s.standing;
      }
      if (s.dt == remaining) break;
      remaining -= s.dt;
    }
    REQUIRE(found_late > 0.0);
    MESSAGE("a bore on " << cell_m << " m cells: the gate lets through " << fed_late / found_late
                         << " of the loss beside its front, " << fed_late << " J of "
                         << found_late << " J");
    const f64 made = solver.ledger().carried[0].from_dissipation;
    const f64 made_standing = solver.ledger().carried[1].from_dissipation;
    CHECK(std::fabs(made - foam.per_joule * fed) <= 1e-9 * foam.per_joule * fed);
    CHECK(std::fabs(made_standing - foam.per_joule * fed_standing) <=
          1e-9 * foam.per_joule * fed_standing);
    CHECK(standing_late == fed_late);
  }
}

TEST_CASE("water_state: the foam's account closes and its bytes are one on every toolchain") {
  // Held + out + decayed = made, to 1e-12 of what was made: 317 steps' sums of doubles. Then the
  // state's hash with the foam in it: the pin. Only + - * / and sqrt decide it and core/math's exp
  // gives the decay, so MSVC, GCC and Clang must agree; a deliberate change to the step or to a
  // number of the foam's replaces it, with the reason in the commit.
  Solver solver(dam_config());
  fill_dam(solver);
  std::vector<f64> bed(solver.cell_count(), 0.0);
  Inputs in;
  in.bed_m = bed;
  solver.advance(in, 2.0);
  const f64 made = solver.ledger().carried[0].from_dissipation;
  REQUIRE(made > 0.0);
  CHECK(solver.ledger().carried[0].decayed > 0.0);
  CHECK(std::fabs(account_left(solver, 0.0)) <= 1e-12 * made);
  // W193_PIN_OWED: zero is no hash and this case fails until the number is filled in. It is taken
  // from the MSVC build of this code, then held on Clang and GCC. A port to another language gave
  // 15692517979025891395 for the foam without ADR-0080's gate, on this dam, when the share of the
  // loss that holds air was 0.4: built so, with surface_breaks answering true everywhere, this code
  // gave the same number (MSVC, 2026-12-23).
  constexpr u64 k_w193_pin_owed = 0;
  const u64 hash = solver.state_hash();
  if (hash != k_w193_pin_owed) MESSAGE("the foam's dam break hashes to " << hash << "ull");
  CHECK(hash == k_w193_pin_owed);
  // The same break along y makes the same foam: the faces across y are fronts by the same rule.
  Solver turned(dam_config(true));
  fill_dam(turned);
  turned.advance(in, 2.0);
  CHECK(std::fabs(turned.ledger().carried[0].from_dissipation - made) <= 1e-12 * made);
}

TEST_CASE("water_state: a bore too slow to take air in makes no foam") {
  // The dam above a two hundredth its size, 5 mm onto 1 mm on half-millimetre cells for 2 s over
  // the root of 200: without friction the same flow in small, so a true bore whose surface rises
  // past ADR-0080's gate as the large one's does, but whose water enters at 0.21 m/s against the
  // 1 m/s that takes air in. It loses energy and makes nothing; with that speed taken away it does,
  // so the speed is what kept it dark.
  for (const bool gated : {true, false}) {
    CAPTURE(gated);
    Config config;
    config.nx = 400;
    config.ny = 1;
    config.cell_m = k_dam_cell_m / 200.0;
    add_foam(config);
    if (!gated) config.carried_config[0].min_speed_m_per_s = 0.0;
    Solver solver(config);
    std::vector<f64> bed(config.nx, 0.0);
    for (u32 x = 0; x < config.nx; ++x)
      solver.depth()[x] = (x + 0.5) * k_dam_cell_m <= k_dam_at_m ? 0.005 : 0.001;
    Inputs in;
    in.bed_m = bed;
    solver.advance(in, 2.0 / std::sqrt(200.0));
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

TEST_CASE("water_state: a standing jump is dark under the gate and white with the standing term") {
  // Water 0.2 m deep running at 4.43 m/s (a Froude number of 3.2) into its sequent depth of 0.8 m,
  // held there by the level at the east edge: a jump that stands still and never stops losing
  // energy, while its surface rises nowhere in time. Two quantities ride it, the foam as ADR-0080
  // decided it and the foam with ADR-0091's proposed term, over the two seconds after ten.
  //   - The gate alone makes nothing, to the bit: the consequence ADR-0091 is about, held here so
  //     that the choice between the two can be seen. (The first instants are not dark: the step
  //     from one depth to the other is no steady profile of the scheme's, and it settles.)
  //   - What finds the front finds the whole of its loss: the power lost a metre of width is
  //     rho g q (h2 - h1)^3 / (4 h1 h2), Belanger's, held to 2 %.
  //   - With the term the jump feeds the foam: what the loss in the cells beside the face that
  //     passes from shooting to tranquil pays for, to 1e-9. The scheme holds the jump in two or
  //     three faces and only one of them passes, so that is a share of the whole loss, given in the
  //     message and not held; it is never more than the whole.
  constexpr f64 h1 = 0.2;
  constexpr f64 h2 = 0.8;
  Config config;
  config.nx = 200;
  config.ny = 1;
  config.cell_m = 0.1;
  config.edges.west = Edge::open;
  config.edges.east = Edge::stage;
  add_foam(config);
  config.carried = 2;
  config.carried_config[1] = config.carried_config[0];
  config.carried_config[1].standing_fronts = true;
  const water_state::CarriedConfig& foam = config.carried_config[0];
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
  const f64 gate_before = solver.ledger().carried[0].from_dissipation;
  const f64 standing_before = solver.ledger().carried[1].from_dissipation;
  constexpr f64 seconds = 2.0;
  f64 found = 0.0;
  f64 fed_standing = 0.0;
  f64 remaining = seconds;
  while (remaining > 0.0) {
    const FrontLoss s = watched_step(solver, in, remaining, foam.min_speed_m_per_s);
    REQUIRE(s.dt > 0.0);
    found += s.found;
    fed_standing += s.standing;
    if (s.dt == remaining) break;
    remaining -= s.dt;
  }
  const f64 rise = h2 - h1;
  const f64 power = 1000.0 * k_g * q * rise * rise * rise / (4.0 * h1 * h2) * config.cell_m;
  const f64 whole = power * seconds;
  const f64 gate_made = solver.ledger().carried[0].from_dissipation - gate_before;
  const f64 standing_made = solver.ledger().carried[1].from_dissipation - standing_before;
  MESSAGE("standing jump: " << found / whole << " of the head loss beside its front, "
                            << fed_standing / whole << " of it fed by the standing term");
  CHECK(std::fabs(found - whole) <= 0.02 * whole);
  CHECK(gate_made == 0.0);
  REQUIRE(fed_standing > 0.0);
  CHECK(fed_standing <= found);
  CHECK(std::fabs(standing_made - foam.per_joule * fed_standing) <=
        1e-9 * foam.per_joule * fed_standing);
  // None upstream of the jump: the water there comes in clean and runs one way.
  f64 upstream = 0.0;
  for (u32 x = 0; x < 98; ++x)
    upstream += solver.carried(0)[x] + solver.carried(1)[x];
  CHECK(upstream == 0.0);
}

TEST_CASE("water_state: water that loses energy with no front makes no foam") {
  // Four flows with the speed that takes air in put to zero, so the front's tests alone keep them
  // dark: a sheet running down a plane at twice its waves' speed with all its loss in friction, a
  // stream over a calm sill, a wave that breaks into a bore too weak to be white, and a wave on
  // cells wider than its water is deep that has not broken. Each carries two quantities, ADR-0080's
  // foam and the one with ADR-0091's term, and neither may gain anything.
  const auto run = [](Config config, const std::vector<f64>& bed, const std::vector<f64>& depth,
                      const std::vector<f64>& momentum, f64 manning, f64 level, f64 seconds) {
    add_foam(config);
    config.carried = 2;
    config.carried_config[0].min_speed_m_per_s = 0.0;
    config.carried_config[1] = config.carried_config[0];
    config.carried_config[1].standing_fronts = true;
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
    for (u32 k = 0; k < 2; ++k) {
      CAPTURE(k);
      CHECK(solver.ledger().carried[k].from_dissipation == 0.0);
      CHECK(solver.carried_total(k) == 0.0);
    }
  };
  // A simple wave to the east over still water h0 deep, a bump `high` above it and `wide` across
  // (its half width at 1/e): u = 2 (sqrt(g h) - sqrt(g h0)).
  const auto simple_wave = [](const Config& config, f64 h0, f64 high, f64 at_m, f64 wide,
                              std::vector<f64>& depth, std::vector<f64>& momentum) {
    depth.resize(config.nx);
    momentum.resize(config.nx);
    for (u32 x = 0; x < config.nx; ++x) {
      const f64 s = ((x + 0.5) * config.cell_m - at_m) / wide;
      depth[x] = h0 + high * std::exp(-s * s);
      momentum[x] = depth[x] * 2.0 * (std::sqrt(k_g * depth[x]) - std::sqrt(k_g * h0));
    }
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
  SUBCASE("a wave that breaks into a weak bore") {
    // 0.3 m on a metre, on cells a tenth of the depth. By the characteristics it becomes a shock
    // about 2.7 s into the 8 s, so for most of the run this is a bore, of a depth ratio under 1.3:
    // its rise across any one face stays under the least one and it makes no foam.
    Config config;
    config.nx = 600;
    config.ny = 1;
    config.cell_m = 0.1;
    std::vector<f64> bed(config.nx, 0.0), depth, momentum;
    simple_wave(config, 1.0, 0.3, 20.05, 3.0, depth, momentum);
    run(config, bed, depth, momentum, 0.0, 0.0, 8.0);
  }
  SUBCASE("a smooth wave that has not broken, on cells wider than its water is deep") {
    // 6 cm on 10 cm of water on the live scenes' 0.25 m cells, 2.5 depths a cell. Between two such
    // cells even a gentle face is a rise of a quarter of the depth, and a wave running into still
    // water always meets it faster than that water's own waves, so the face test calls it a front;
    // what keeps it dark is the gate. By the equations its surface rises at (3 - 2 sqrt(h0 / h))
    // times its slope in sqrt(g h), 0.17 at most as it starts, and it breaks after 0.6 s; at 0.3 s,
    // where the run stops, the slope has at most doubled, to 0.34 against the onset's 0.65.
    Config config;
    config.nx = 120;
    config.ny = 1;
    config.cell_m = 0.25;
    std::vector<f64> bed(config.nx, 0.0), depth, momentum;
    simple_wave(config, 0.1, 0.06, 10.125, 0.4, depth, momentum);
    u32 fronts = 0;
    for (u32 x = 1; x < config.nx; ++x) {
      const f64 into = water_state::front_speed(k_g, config.dry_depth_m, config.front_rise,
                                                depth[x - 1], momentum[x - 1] / depth[x - 1],
                                                depth[x], momentum[x] / depth[x]);
      fronts += into > 0.0 ? 1u : 0u;
    }
    REQUIRE(fronts > 0u);  // or this case would not be about the gate
    run(config, bed, depth, momentum, 0.0, 0.0, 0.3);
  }
}
