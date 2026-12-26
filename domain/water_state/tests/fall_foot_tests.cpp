// A fall's foot (roadmap W255; docs/subsystems/water_state.md, "The foot's momentum", "The toe's
// branch", "A lip that is one run of a side" and "The windows alone"): the horizontal momentum the
// landing water brings, from the brink's speed through the ring to the pool's cells; the push a
// floor's toe has beyond it (W377); the sum of one run of a side; and the ring's windows kept apart
// from its water, which is what the card's ring reads. No driver.
// Each bound has its derivation beside it.
#include <domain/water_state/fall_link.h>
#include <domain/water_state/water_state.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeRun;
using water_state::FallLink;
using water_state::FallLip;
using water_state::FallPlan;
using water_state::FallSlot;
using water_state::FallWindows;
using water_state::Foot;
using water_state::FootToe;
using water_state::FootWall;
using water_state::Inputs;
using water_state::Landing;
using water_state::Solver;

namespace {

constexpr f64 k_g = 9.81;
constexpr f64 k_eps = 0x1p-53;  // the unit round-off of a double
constexpr f64 k_cell = 0.25;
constexpr f64 k_tick = 1.0 / 60.0;

// The two falls of live-falls-grounding.md, "The two cases" (fall_link_tests.cpp has the same).
struct Fall {
  const char* name;
  f64 discharge;  // m^3/s
  f64 width_m;
  u32 across;  // cells of 0.25 m over the width
  f64 drop_m;
  f64 pool_m;
};
constexpr std::array<Fall, 2> k_falls{{{"the forest stream over 2 m", 0.10, 3.5, 14, 2.0, 1.0},
                                       {"a 10 m fall at 1 m^3/s", 1.0, 3.0, 12, 10.0, 1.5}}};

f64 critical_depth(const Fall& f) {
  const f64 q = f.discharge / f.width_m;
  return std::cbrt(q * q / k_g);
}

// A square pool of flat bed with walls all round and no friction, still and `depth` deep.
constexpr u32 k_side = 80;
struct Pool {
  explicit Pool(f64 depth_m) : solver(config()) {
    bed.assign(k_side * k_side, 0.0);
    landing.assign(k_side * k_side, 0.0);
    push_x.assign(k_side * k_side, 0.0);
    push_y.assign(k_side * k_side, 0.0);
    for (f64& h : solver.depth())
      h = depth_m;
    in.bed_m = bed;
    in.landing_m_per_s = landing;
    in.momentum_source_x_m2_per_s2 = push_x;
    in.momentum_source_y_m2_per_s2 = push_y;
  }
  static Config config() {
    Config c;
    c.nx = k_side;
    c.ny = k_side;
    c.cell_m = k_cell;
    c.gravity = k_g;
    return c;
  }
  bool feet(std::span<const Foot> f, f64 tick_s) {
    std::fill(landing.begin(), landing.end(), 0.0);
    std::fill(push_x.begin(), push_x.end(), 0.0);
    std::fill(push_y.begin(), push_y.end(), 0.0);
    const f64 area = k_cell * k_cell;
    return water_state::add_foot_sources(f, tick_s, area, landing) &&
           water_state::add_foot_momentum(f, tick_s, area, push_x, push_y);
  }
  f64 total(std::span<const f64> plane) const {
    f64 sum = 0.0;
    for (const f64 v : plane)
      sum += v;
    return sum * k_cell * k_cell;
  }
  Solver solver;
  std::vector<f64> bed, landing, push_x, push_y;
  Inputs in;
};

// The foot's cells: a column across the flow in the middle of the pool.
std::vector<u32> middle_column(u32 across) {
  std::vector<u32> cells;
  for (u32 k = 0; k < across; ++k)
    cells.push_back((k_side / 2 - across / 2 + k) * k_side + k_side / 2);
  return cells;
}

}  // namespace

TEST_CASE("water_state: fall foot: the brink's speed and the pool that takes the jet") {
  // The grounding's figures: v_b = q / (0.715 d_c), 1.40 sqrt(g d_c): 0.92 m/s on the forest
  // stream, 2.08 m/s on the tall fall; landing v_b sqrt(2H/g) out, 0.58 m and 2.96 m.
  const std::array<f64, 2> speed{0.92, 2.08};
  const std::array<f64, 2> out{0.58, 2.96};
  for (usize i = 0; i < k_falls.size(); ++i) {
    const Fall& f = k_falls[i];
    const f64 q = f.discharge / f.width_m;
    const f64 dc = critical_depth(f);
    const f64 v = water_state::brink_speed_m_per_s(q, k_g);
    CAPTURE(std::string(f.name));
    CHECK(std::fabs(v - speed[i]) < 0.005);
    // The two forms are one function of q; log, exp and cbrt each within a few ulps of theirs.
    CHECK(std::fabs(v - q / (0.715 * dc)) <= 1e-14 * v);
    CHECK(std::fabs(v * water_state::free_fall_delay_s(f.drop_m, k_g) - out[i]) < 0.01);
    // Rand's sequent depth: the forest's 1 m and the tall fall's 1.5 m pools are both deeper.
    const f64 y2 = water_state::plunge_pool_depth_m(f.drop_m, dc);
    CHECK(std::fabs(y2 - 1.66 * f.drop_m * std::pow(dc / f.drop_m, 0.81)) <= 1e-13 * y2);
    CHECK(f.pool_m > y2);
  }
  CHECK(water_state::brink_speed_m_per_s(0.0, k_g) == 0.0);
  CHECK(water_state::brink_speed_m_per_s(-1.0, k_g) == 0.0);
  CHECK(water_state::brink_speed_m_per_s(1.0, 0.0) == 0.0);
  CHECK(water_state::plunge_pool_depth_m(0.0, 0.1) == 0.0);
  CHECK(water_state::plunge_pool_depth_m(1.0, 0.0) == 0.0);
}

TEST_CASE("water_state: fall foot: the momentum lands with its water, and moves no water") {
  // Each fall fed Q t a tick, then ten times it, then nothing, then Q again, with the world rate
  // changed among them (ticks of 1, 4, 0 and a half), through a link that carries the momentum and
  // one that does not. The water is the same to the bit at every tick. The momentum pushed is each
  // sum at its own discharge's brink speed, and what lands and what is left in the air add up to
  // what was pushed: every split is exact, so only the sums round, three of them over n ticks of
  // positive terms, each within n eps of its own total: 3 n eps, doubled.
  for (const Fall& f : k_falls) {
    CAPTURE(std::string(f.name));
    const f64 delay = water_state::free_fall_delay_s(f.drop_m, k_g);
    const u32 entries = water_state::fall_ring_ticks(delay, 0.5);
    FallLink with(delay, entries, FallLip{f.width_m, k_g});
    FallLink without(delay, entries);
    const std::array<f64, 4> rates{1.0, 4.0, 0.0, 0.5};
    const std::array<f64, 4> feeds{1.0, 10.0, 0.0, 1.0};
    f64 pushed = 0.0;
    f64 landed = 0.0;
    u32 n = 0;
    u32 differ = 0;
    for (u32 phase = 0; phase < 16; ++phase) {
      const f64 t = k_tick * rates[phase % 4];
      const f64 q_lip = f.discharge * feeds[(phase / 2) % 4];
      for (u32 k = 0; k < 40; ++k) {
        const Landing a = with.land(t);
        differ += a.volume_m3 != without.release(t) ? 1u : 0u;
        CHECK(a.momentum_m4_per_s >= 0.0);
        landed += a.momentum_m4_per_s;
        const f64 lip = q_lip * t;
        with.push(lip, t);
        without.push(lip, t);
        if (lip > 0.0) pushed += lip * water_state::brink_speed_m_per_s(lip / (t * f.width_m), k_g);
        ++n;
      }
    }
    CHECK(differ == 0u);
    CHECK(without.store_momentum_m4_per_s() == 0.0);
    CHECK(with.store_m3() == without.store_m3());
    CHECK(landed > 0.0);
    CHECK(std::fabs(landed + with.store_momentum_m4_per_s() - pushed) <=
          6.0 * static_cast<f64>(n) * k_eps * pushed);
  }
}

TEST_CASE("water_state: fall foot: a steady fall lands rho q v_b a metre") {
  // A woken link at Q carries Q's own momentum from its first tick: a tick's landing is the water
  // Q t at v_b. The fill's split and the share round it by a few ulps of what the ring holds, Q D
  // v_b, as the water's own first tick does (fall_link_tests.cpp, run_fall): 1e-13 of that.
  for (const Fall& f : k_falls) {
    CAPTURE(std::string(f.name));
    const f64 delay = water_state::free_fall_delay_s(f.drop_m, k_g);
    const f64 v = water_state::brink_speed_m_per_s(f.discharge / f.width_m, k_g);
    FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0), FallLip{f.width_m, k_g});
    REQUIRE(link.fill(f.discharge));
    CHECK(std::fabs(link.store_momentum_m4_per_s() - f.discharge * delay * v) <=
          1e-13 * f.discharge * delay * v);
    f64 worst = 0.0;
    for (u32 k = 0; k < 300; ++k) {
      const Landing a = link.land(k_tick);
      worst = std::max(worst, std::fabs(a.momentum_m4_per_s - f.discharge * k_tick * v));
      link.push(f.discharge * k_tick, k_tick);
    }
    CHECK(worst <= 1e-12 * f.discharge * delay * v);
  }
}

TEST_CASE("water_state: fall foot: one step over a still pool gives the source and nothing else") {
  // A lake at rest has no flux difference anywhere, to the bit, so a step of dt adds source x dt to
  // a foot's cells and leaves every other cell as it was.
  Pool pool(1.0);
  const std::vector<u32> cells = middle_column(14);
  const Foot foot{1, cells, 0.002, 0.0018, 0.6, 0.8};
  REQUIRE(pool.feet(std::span<const Foot>(&foot, 1), k_tick));
  const f64 dt = pool.solver.step(pool.in, 1e-3);
  REQUIRE(dt == 1e-3);
  std::vector<bool> under(k_side * k_side, false);
  for (const u32 c : cells)
    under[c] = true;
  u32 differ = 0;
  for (u32 i = 0; i < k_side * k_side; ++i) {
    const f64 want_h = under[i] ? 1.0 + pool.landing[i] * dt : 1.0;
    const f64 want_x = under[i] ? pool.push_x[i] * dt : 0.0;
    const f64 want_y = under[i] ? pool.push_y[i] * dt : 0.0;
    differ += pool.solver.depth()[i] != want_h ? 1u : 0u;
    differ += pool.solver.momentum_x()[i] != want_x ? 1u : 0u;
    differ += pool.solver.momentum_y()[i] != want_y ? 1u : 0u;
  }
  CHECK(differ == 0u);
  CHECK(pool.push_x[cells[0]] > 0.0);
  // A foot with no discharge gives a still pool nothing: no source, no momentum, the lake as it
  // was.
  Pool still(1.0);
  const Foot none{1, cells, 0.0, 0.0, 1.0, 0.0};
  REQUIRE(still.feet(std::span<const Foot>(&none, 1), k_tick));
  still.solver.advance(still.in, 0.5);
  f64 most = 0.0;
  for (u32 i = 0; i < k_side * k_side; ++i)
    most = std::max({most, std::fabs(still.solver.momentum_x()[i]),
                     std::fabs(still.solver.momentum_y()[i]),
                     std::fabs(still.solver.depth()[i] - 1.0)});
  CHECK(most == 0.0);
  // Momentum on a dry cell is not kept: there is no water to hold it.
  Pool dry(0.0);
  std::fill(dry.push_x.begin(), dry.push_x.end(), 1.0);
  REQUIRE(dry.solver.step(dry.in, k_tick) > 0.0);
  f64 held = 0.0;
  for (const f64 m : dry.solver.momentum_x())
    held = std::max(held, std::fabs(m));
  CHECK(held == 0.0);
}

TEST_CASE("water_state: fall foot: a sink under a fall takes the pool's water, not what lands") {
  // The landing water is a term of its own after the pool's source, as on the card: a sink that
  // would drain a thin film ten times over takes the film and no more, and then the landing stays.
  // Taken as one sum the sink would eat the landing too. The film is level and still, so a step
  // moves nothing between cells.
  const f64 film = 1e-4;
  const f64 dt = 1e-3;
  Pool pool(film);
  const std::vector<u32> cells = middle_column(14);
  const Foot foot{1, cells, 0.002, 0.0018, 0.6, 0.8};
  REQUIRE(pool.feet(std::span<const Foot>(&foot, 1), k_tick));
  std::vector<f64> sink(k_side * k_side, 0.0);
  for (const u32 c : cells)
    sink[c] = -10.0 * film / dt;
  pool.in.source_m_per_s = sink;
  REQUIRE(pool.solver.step(pool.in, dt) == dt);
  u32 differ = 0;
  f64 landed = 0.0;
  for (const u32 c : cells) {
    differ += pool.solver.depth()[c] != pool.landing[c] * dt ? 1u : 0u;
    differ += pool.solver.momentum_x()[c] != pool.push_x[c] * dt ? 1u : 0u;
    landed += (pool.landing[c] * dt - film) * k_cell * k_cell;
  }
  CHECK(differ == 0u);
  CHECK(pool.landing[cells[0]] * dt > 0.0);
  // The ledger's source counts both: 28 terms of at most the film and the landing, each rounded.
  CHECK(std::fabs(pool.solver.ledger().source_m3 - landed) <=
        1e3 * k_eps * static_cast<f64>(cells.size()) * film);
}

namespace {

// A fall's landing and its run-out settled, in one dimension: a strip one cell wide with the drop's
// wall at x = 0, a flat bed with no friction, `q` m^2/s landing at `out_m` from the wall through a
// link of the drop's own delay, and past it a free edge (`tail_m` 0) or a tailwater held at that
// level.
struct Landed {
  f64 wall_m = 0.0;   // the depth of the water behind the foot, against the drop's wall
  f64 depth_m = 0.0;  // the run-out, halfway from the foot to the far edge
  f64 speed = 0.0;
  f64 moved = 0.0;  // the most any cell's depth changed over the last second
};

// `tails_m` are the levels held one after another, `seconds` each, from water standing at the
// first; `toe` is what the foot is given beside the jet (W377).
std::vector<Landed> settle_landings(f64 q, f64 drop_m, f64 out_m, std::span<const f64> tails_m,
                                    f64 cell, f64 seconds, FootToe toe) {
  const u32 nx = static_cast<u32>(10.0 / cell);
  Config c;
  c.nx = nx;
  c.ny = 1;
  c.cell_m = cell;
  c.gravity = k_g;
  c.edges.east = tails_m[0] > 0.0 ? Edge::stage : Edge::critical;
  Solver solver(c);
  const std::vector<f64> bed(nx, 0.0);
  std::vector<f64> landing(nx, 0.0), push_x(nx, 0.0), push_y(nx, 0.0), before(nx, 0.0);
  const f64 start = tails_m[0] > 0.0 ? tails_m[0] : 0.05;
  for (f64& h : solver.depth())
    h = start;
  Inputs in;
  in.bed_m = bed;
  in.landing_m_per_s = landing;
  in.momentum_source_x_m2_per_s2 = push_x;
  in.momentum_source_y_m2_per_s2 = push_y;
  const f64 delay = water_state::free_fall_delay_s(drop_m, k_g);
  FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0), FallLip{cell, k_g});
  REQUIRE(link.fill(q * cell));
  const u32 foot_x = static_cast<u32>(out_m / cell);
  const std::array<u32, 1> cells{foot_x};
  Vector<u32> back;
  REQUIRE(water_state::foot_back_cells(cells, nx, 1, 1.0, 0.0, back));
  REQUIRE(back.size() == 1u);
  const FootWall wall{toe, drop_m, cell, k_g};
  const u32 ticks = static_cast<u32>(seconds * 60.0);
  std::vector<Landed> all;
  for (const f64 tail_m : tails_m) {
    in.edge_level_m[1] = tail_m;
    for (u32 k = 0; k < ticks; ++k) {
      if (k + 60 == ticks) std::copy(solver.depth().begin(), solver.depth().end(), before.begin());
      const Landing a = link.land(k_tick);
      std::fill(landing.begin(), landing.end(), 0.0);
      std::fill(push_x.begin(), push_x.end(), 0.0);
      const Foot foot{1, cells, a.volume_m3, a.momentum_m4_per_s, 1.0, 0.0};
      const std::span<const Foot> one(&foot, 1);
      REQUIRE(water_state::add_foot_sources(one, k_tick, cell * cell, landing));
      REQUIRE(water_state::add_foot_momentum(one, k_tick, cell * cell, push_x, push_y));
      const std::array<f64, 1> behind{water_state::foot_behind_m(
          bed[foot_x], solver.depth()[foot_x], bed[back[0]], solver.depth()[back[0]])};
      REQUIRE(water_state::add_foot_toe(foot, wall, behind, k_tick, cell * cell, push_x, push_y));
      solver.advance(in, k_tick);
      link.push(q * cell * k_tick, k_tick);
    }
    Landed out;
    out.wall_m = solver.depth()[0];
    const u32 at = (foot_x + nx) / 2;
    out.depth_m = solver.depth()[at];
    out.speed = solver.momentum_x()[at] / solver.depth()[at];
    for (u32 x = 0; x < nx; ++x)
      out.moved = std::max(out.moved, std::fabs(solver.depth()[x] - before[x]));
    all.push_back(out);
  }
  return all;
}

Landed settle_landing(f64 q, f64 drop_m, f64 out_m, f64 tail_m, f64 cell, f64 seconds,
                      FootToe toe = FootToe::jet) {
  return settle_landings(q, drop_m, out_m, std::span<const f64>(&tail_m, 1), cell, seconds, toe)[0];
}

// A flow's force a metre over the density, q^2/h + g h^2/2: what a balance over a flat floor keeps.
f64 flow_force(f64 q, f64 h) { return q * q / h + 0.5 * k_g * h * h; }

// The depth at which `q` has the force `force`, on the fast side of critical or the slow one.
f64 depth_of_force(f64 q, f64 force, bool fast) {
  const f64 dc = std::cbrt(q * q / k_g);
  f64 low = fast ? 1e-9 * dc : dc;  // on the fast side the force falls with the depth
  f64 high = fast ? dc : 1e3 * dc;  // and on the slow side it rises
  for (u32 k = 0; k < 200; ++k) {
    const f64 middle = 0.5 * (low + high);
    if ((flow_force(q, middle) > force) == fast)
      low = middle;
    else
      high = middle;
  }
  return 0.5 * (low + high);
}

}  // namespace

TEST_CASE("water_state: fall foot: a deep pool takes the whole jet, a floor half the toe's force") {
  // The worked example of live-falls-grounding.md, "The foot": 0.6 m^3/s from a lip 2 m wide onto a
  // floor 1 m below. By default a foot is given the jet's q v_b whatever its depth, and this case
  // holds what that is worth in each; the toe's branch (roadmap W377) is the case after it.
  const f64 q = 0.3;
  const f64 drop = 1.0;
  const f64 dc = std::cbrt(q * q / k_g);
  const f64 vb = water_state::brink_speed_m_per_s(q, k_g);
  const f64 out = vb * water_state::free_fall_delay_s(drop, k_g);  // 0.90 m
  const auto force = [&](f64 h) { return q * q / h + 0.5 * k_g * h * h; };
  // Rand's toe by his fits, the drop number (d_c / H)^3 to their powers.
  const f64 number = dc * dc * dc / (drop * drop * drop);
  const f64 toe_depth = 0.54 * drop * std::pow(number, 0.425);
  const f64 toe_speed = q / toe_depth;
  const f64 toe_force = force(toe_depth);
  CHECK(std::fabs(toe_speed - 4.08) < 0.005);
  CHECK(std::fabs(toe_force - 1.250) < 0.001);
  for (const f64 cell : {0.25, 0.125}) {
    CAPTURE(cell);
    const Landed pool = settle_landing(q, drop, out, 0.6, cell, 120.0);
    const Landed floor = settle_landing(q, drop, out, 0.0, cell, 120.0);
    MESSAGE("cell " << cell << ": pool " << pool.wall_m << " m behind the foot, " << pool.depth_m
                    << " m at " << pool.speed << " m/s past it (moved " << pool.moved << "); floor "
                    << floor.wall_m << " m behind, " << floor.depth_m << " m at " << floor.speed
                    << " m/s (moved " << floor.moved << "), force " << force(floor.depth_m)
                    << " of the toe's " << toe_force);
    for (const Landed& at : {pool, floor}) {
      // Settled, and the flow is the fall's.
      CHECK(at.moved < 1e-3);
      CHECK(std::fabs(at.speed * at.depth_m - q) < 0.01 * q);
      // What the step's own balance hands on in either: the jet and the wall's push, no more. The
      // faces' fluxes telescope, so what is left over is the water still moving.
      const f64 behind = 0.5 * k_g * at.wall_m * at.wall_m;
      CHECK(std::fabs(force(at.depth_m) - behind - q * vb) < 0.01 * q * vb);
    }
    // The pool: the tailwater decides, so the water behind the foot is the real fall's, 0.518 m by
    // the balance with 0.6 m past it (0.62 m with no jet), and the run-out is the tailwater's.
    CHECK(std::fabs(pool.depth_m - 0.6) < 0.02 * 0.6);
    CHECK(std::fabs(pool.wall_m - 0.518) < 0.02 * 0.518);
    // The floor: the run-out holds no more than the least force that carries q, the critical
    // section's 1.5 g d_c^2, 0.516 of the toe's, where the real one holds the toe's whole. The
    // force is flat at its least, so 0.6 allows a depth from 0.7 to 1.4 d_c, and a toe would be
    // 0.35 d_c.
    CHECK(1.5 * k_g * dc * dc / toe_force > 0.51);
    CHECK(force(floor.depth_m) < 0.6 * toe_force);
    CHECK(floor.speed < 0.5 * toe_speed);
    CHECK(floor.depth_m > 0.7 * dc);
  }
}

TEST_CASE("water_state: fall foot: with the toe's branch a floor runs out at the toe's speed") {
  // The same fall given the wall's push the jet's turning stands behind it. By hand (SI, a metre of
  // lip, over the density): d_c = (0.09 / 9.81)^(1/3) = 0.2093 m, v_b = 2.943^(1/3) / 0.715 =
  // 2.004 m/s, q v_b = 0.601; y_1 = 0.54 x 0.009174^0.425 = 0.0735 m, v_1 = 4.08 m/s, the toe's
  // force 1.250, so the push is 0.649 and stands behind 0.364 m of still water.
  const f64 q = 0.3;
  const f64 drop = 1.0;
  const f64 vb = water_state::brink_speed_m_per_s(q, k_g);
  const f64 out = vb * water_state::free_fall_delay_s(drop, k_g);
  const f64 toe = water_state::toe_depth_m(q, drop, k_g);
  const f64 push = water_state::wall_push_m3_per_s2(FootToe::toe, q, drop, k_g);
  CHECK(std::fabs(toe - 0.0735) < 5e-5);
  CHECK(std::fabs(q / toe - 4.08) < 0.005);
  CHECK(std::fabs(push - 0.649) < 5e-4);
  CHECK(std::fabs(std::sqrt(2.0 * push / k_g) - 0.3638) < 5e-4);
  const f64 toe_force = flow_force(q, toe);
  for (const f64 cell : {0.25, 0.125}) {
    CAPTURE(cell);
    const Landed floor = settle_landing(q, drop, out, 0.0, cell, 120.0, FootToe::toe);
    const Landed shallow = settle_landing(q, drop, out, 0.3, cell, 120.0, FootToe::toe);
    for (const Landed& at : {floor, shallow}) {
      MESSAGE("cell " << cell << ": " << at.wall_m << " m behind the foot, " << at.depth_m
                      << " m at " << at.speed << " m/s past it (moved " << at.moved << "), force "
                      << flow_force(q, at.depth_m) << " of the toe's " << toe_force);
      CHECK(at.moved < 1e-3);
      CHECK(std::fabs(at.speed * at.depth_m - q) < 0.01 * q);
      // The toe's, over a floor and under a tail its jump cannot hold (0.3 m has 0.741, less than
      // the toe's 1.250, so the jump is swept to the edge and out). What is lost is at the face
      // behind the foot, whose flux between a near-still cell and the toe is the scheme's smearing
      // one: with the outer waves at -0.35 and 4.93 m/s, 0.015 of the 1.250, 1.2 %, whatever the
      // cell (derived, for a centimetre of water behind the foot; measured 2026-12-24 that water has
      // run off and nothing is lost). 3 % of the force is held, and 5 % of the depth and speed.
      CHECK(std::fabs(flow_force(q, at.depth_m) - toe_force) < 0.03 * toe_force);
      CHECK(std::fabs(at.depth_m - toe) < 0.05 * toe);
      CHECK(std::fabs(at.speed - q / toe) < 0.05 * q / toe);
    }
    // Deep tails, past the toe's sequent depth of 0.464 m: the foot is the jet's again, since the
    // step's water behind it gives the whole push.
    for (const f64 tail : {0.52, 0.6}) {
      CAPTURE(tail);
      const Landed jet = settle_landing(q, drop, out, tail, cell, 120.0, FootToe::jet);
      const Landed deep = settle_landing(q, drop, out, tail, cell, 120.0, FootToe::toe);
      MESSAGE("cell " << cell << ", tail " << tail << ": behind the foot " << deep.wall_m
                      << " m with the toe's branch, " << jet.wall_m << " m without");
      CHECK(deep.moved < 1e-3);
      CHECK(deep.wall_m > std::sqrt(2.0 * push / k_g));
      // Each has settled to a millimetre a second, so they agree to about two.
      CHECK(std::fabs(deep.wall_m - jet.wall_m) < 2e-3);
      CHECK(std::fabs(deep.depth_m - jet.depth_m) < 2e-3);
    }
  }
}

TEST_CASE("water_state: fall foot: the toe drowns under a rising tail and comes back as it falls") {
  // One run through three levels, 0.3, 0.6 and 0.3 m. The toe's sequent depth is 0.464 m, so the
  // first and last sweep the jump out and the middle one drowns the foot, and the last is the
  // first's again: below the sequent depth the foot has one steady state and above it one, so which
  // it stands in is the level's and never the way it came.
  const f64 q = 0.3;
  const f64 drop = 1.0;
  const f64 vb = water_state::brink_speed_m_per_s(q, k_g);
  const f64 out = vb * water_state::free_fall_delay_s(drop, k_g);
  const f64 toe = water_state::toe_depth_m(q, drop, k_g);
  const std::array<f64, 3> tails{0.3, 0.6, 0.3};
  const std::vector<Landed> at = settle_landings(q, drop, out, tails, 0.25, 120.0, FootToe::toe);
  REQUIRE(at.size() == 3u);
  for (usize k = 0; k < at.size(); ++k) {
    CAPTURE(k);
    MESSAGE("tail " << tails[k] << ": " << at[k].wall_m << " m behind, " << at[k].depth_m
                    << " m at " << at[k].speed << " m/s (moved " << at[k].moved << ")");
    CHECK(at[k].moved < 1e-3);
  }
  CHECK(std::fabs(at[0].speed - q / toe) < 0.05 * q / toe);
  CHECK(std::fabs(at[1].depth_m - 0.6) < 0.02 * 0.6);
  CHECK(std::fabs(at[1].wall_m - 0.518) < 0.02 * 0.518);  // the jet's case above
  CHECK(std::fabs(at[2].speed - at[0].speed) < 0.01 * at[0].speed);
  CHECK(std::fabs(at[2].depth_m - at[0].depth_m) < 0.01 * at[0].depth_m);
}

TEST_CASE("water_state: fall foot: the wall's push is counted once at any depth behind the foot") {
  // The law alone, no solver: what leaves a foot is what it is given and what the water behind it
  // pushes with, q v_b + owed(h) + g h^2 / 2. From a dry floor to the depth that stands the whole
  // push it is the toe's force, and past it the jet's and the water's own, so it never steps.
  const std::array<u32, 1> cells{0u};
  const f64 cell = 0.25;
  struct Lip {
    f64 q;
    f64 drop;
  };
  // The worked example, then the two falls of the grounding page.
  const std::array<Lip, 3> lips{{{0.3, 1.0}, {0.10 / 3.5, 2.0}, {1.0 / 3.0, 10.0}}};
  for (const Lip& lip : lips) {
    CAPTURE(lip.q);
    CAPTURE(lip.drop);
    const f64 jet = lip.q * water_state::brink_speed_m_per_s(lip.q, k_g);
    for (const FootToe toe : {FootToe::toe, FootToe::pool}) {
      CAPTURE(static_cast<u32>(toe));
      const FootWall wall{toe, lip.drop, cell, k_g};
      const f64 push = water_state::wall_push_m3_per_s2(toe, lip.q, lip.drop, k_g);
      REQUIRE(push > 0.0);
      const f64 full = std::sqrt(2.0 * push / k_g);
      const Foot foot{1, cells, lip.q * cell * k_tick, jet * cell * k_tick, 1.0, 0.0};
      const f64 step = full / 400.0;
      const f64 slack = 1e-12 * (jet + push);
      u32 off = 0;
      u32 stepped = 0;
      f64 last = jet + push;
      for (u32 k = 0; k <= 800; ++k) {
        const f64 h = step * static_cast<f64>(k);
        const std::array<f64, 1> behind{h};
        std::array<f64, 1> x{}, y{};
        REQUIRE(water_state::add_foot_toe(foot, wall, behind, k_tick, cell * cell, x, y));
        // One cell a width of one cell: the rate over the cell's area is a metre's force / cell.
        const f64 pressure = 0.5 * k_g * h * h;
        const f64 leaves = jet + x[0] * cell + pressure;
        const f64 want = jet + (pressure > push ? pressure : push);
        off += std::fabs(leaves - want) > slack ? 1u : 0u;
        stepped += std::fabs(leaves - last) > k_g * h * step + slack ? 1u : 0u;
        off += y[0] != 0.0 ? 1u : 0u;
        // From the depth that stands the whole push the foot is the jet's to the bit.
        if (h > full * (1.0 + 1e-12)) off += x[0] != 0.0 ? 1u : 0u;
        last = leaves;
      }
      CHECK(off == 0u);
      CHECK(stepped == 0u);
    }
    // The tail that carries the toe's force is its sequent depth, and there the balance stands the
    // whole push behind the foot: the two branches meet at the depth Rand's y_2 names, his fit
    // apart by 0.8 % on the worked example and by 8 % on the two falls of a small d_c / H.
    const f64 toe = water_state::toe_depth_m(lip.q, lip.drop, k_g);
    const f64 sequent = depth_of_force(lip.q, flow_force(lip.q, toe), false);
    const f64 dc = std::cbrt(lip.q * lip.q / k_g);
    const f64 rand = water_state::plunge_pool_depth_m(lip.drop, dc);
    MESSAGE("q " << lip.q << ", drop " << lip.drop << ": toe " << toe << " m, sequent " << sequent
                 << " m, y_2 by the fit " << rand << " m");
    CHECK(std::fabs(sequent - rand) < 0.1 * rand);
    const f64 behind = std::sqrt(2.0 * (flow_force(lip.q, sequent) - jet) / k_g);
    const f64 full =
        std::sqrt(2.0 * water_state::wall_push_m3_per_s2(FootToe::toe, lip.q, lip.drop, k_g) / k_g);
    CHECK(std::fabs(behind - full) < 1e-9 * full);
  }
}

TEST_CASE("water_state: fall foot: each form of the wall's push is its own fit") {
  // The two forms written out apart from the code, in the critical depth's terms as the grounding
  // page has them: y_1 = 0.54 H (d_c / H)^1.275 and y_p = H (d_c / H)^0.66. The first three are the
  // page's falls, by hand 0.649 and 0.623, 0.0733 and 0.1260, 1.919 and 3.269 m^3/s^2; at the last,
  // a d_c / H of 0.002, the pool's form asks for more than the fall's energy and is held to it.
  struct Fall {
    f64 q;
    f64 drop;
    bool capped;
  };
  const f64 thin = std::sqrt(k_g * 0.004 * 0.004 * 0.004);
  const std::array<Fall, 4> falls{
      {{0.3, 1.0, false}, {0.10 / 3.5, 2.0, false}, {1.0 / 3.0, 10.0, false}, {thin, 2.0, true}}};
  for (const Fall& fall : falls) {
    CAPTURE(fall.q);
    CAPTURE(fall.drop);
    const f64 dc = std::cbrt(fall.q * fall.q / k_g);
    const f64 ratio = dc / fall.drop;
    const f64 jet = fall.q * std::cbrt(k_g * fall.q) / 0.715;
    const f64 y1 = 0.54 * fall.drop * std::pow(ratio, 1.275);
    const f64 yp = fall.drop * std::pow(ratio, 0.66);
    const f64 by_toe = fall.q * fall.q / y1 + 0.5 * k_g * y1 * y1 - jet;
    const f64 by_pool = 0.5 * k_g * yp * yp;
    const f64 cap = fall.q * std::sqrt(2.0 * k_g * (fall.drop + 1.5 * dc)) - jet;
    REQUIRE((by_pool > cap) == fall.capped);
    REQUIRE(by_toe < cap);
    // Far enough apart that neither passes for the other: by 4 % at the least.
    REQUIRE(std::fabs(by_pool - by_toe) > 0.03 * by_toe);
    const f64 toe = water_state::wall_push_m3_per_s2(FootToe::toe, fall.q, fall.drop, k_g);
    const f64 pool = water_state::wall_push_m3_per_s2(FootToe::pool, fall.q, fall.drop, k_g);
    CHECK(std::fabs(toe - by_toe) < 1e-9 * by_toe);
    CHECK(std::fabs(pool - std::min(by_pool, cap)) < 1e-9 * by_pool);
    CHECK(std::fabs(water_state::toe_depth_m(fall.q, fall.drop, k_g) - y1) < 1e-9 * y1);
  }
}

TEST_CASE("water_state: fall foot: no toe leaves with more energy than the fall has") {
  // Both forms over d_c / H from 0.001 to 1/3 (H at least three critical depths is a free fall). A
  // push capped at q (sqrt(2 g E) - v_b), E = H + 1.5 d_c, leaves a run-out with q v + g h^2 / 2 at
  // most q sqrt(2 g E); from that, v^2 / 2g + h is at most E + h / 2, which is what is checked.
  f64 least_kept = 1.0;
  f64 most_kept = 0.0;
  for (u32 k = 0; k <= 200; ++k) {
    const f64 ratio = 0.001 * std::pow(1000.0 / 3.0, static_cast<f64>(k) / 200.0);
    CAPTURE(ratio);
    const f64 drop = 2.0;
    const f64 dc = ratio * drop;
    const f64 q = std::sqrt(k_g * dc * dc * dc);
    const f64 head = drop + 1.5 * dc;
    const f64 jet = q * water_state::brink_speed_m_per_s(q, k_g);
    for (const FootToe toe : {FootToe::toe, FootToe::pool}) {
      CAPTURE(static_cast<u32>(toe));
      const f64 force = jet + water_state::wall_push_m3_per_s2(toe, q, drop, k_g);
      REQUIRE(force > 1.5 * k_g * dc * dc);  // a fast run-out exists
      const f64 h = depth_of_force(q, force, true);
      const f64 kept = h + q * q / (2.0 * k_g * h * h);
      CHECK(kept <= (head + 0.5 * h) * (1.0 + 1e-9));
      if (toe == FootToe::toe) {
        least_kept = std::min(least_kept, kept / head);
        most_kept = std::max(most_kept, kept / head);
      }
    }
  }
  // Rand's toe keeps from 0.08 to 0.79 of it over that range, so the cap never touches it.
  MESSAGE("the toe keeps from " << least_kept << " to " << most_kept << " of the fall's energy");
  CHECK(least_kept > 0.07);
  CHECK(most_kept < 0.80);
}

TEST_CASE("water_state: fall foot: the toe's branch off adds nothing, and a misfit is refused") {
  const std::vector<u32> cells{1, 2};
  const std::array<f64, 2> behind{0.0, 0.1};
  const Foot foot{1, cells, 0.01, 0.02, 0.6, 0.8};
  const FootWall toe{FootToe::toe, 2.0, 0.5, k_g};
  std::array<f64, 4> x{0.5, 0.25, 0.125, 0.75}, y{};
  const std::array<f64, 4> kept = x;
  // The default reads no wall and no depth, and leaves every byte.
  CHECK(FootWall{}.toe == FootToe::jet);
  CHECK(water_state::add_foot_toe(foot, FootWall{}, {}, k_tick, 0.0625, x, y));
  // A foot no water reaches is given nothing.
  const Foot dry{1, cells, 0.0, 0.0, 1.0, 0.0};
  CHECK(water_state::add_foot_toe(dry, toe, behind, k_tick, 0.0625, x, y));
  const f64 nan = std::nan("");
  const auto refused = [&](const FootWall& wall, std::span<const f64> depths, f64 tick, f64 area) {
    return !water_state::add_foot_toe(foot, wall, depths, tick, area, x, y);
  };
  CHECK(refused(toe, std::span<const f64>(behind).first(1), k_tick, 0.0625));
  CHECK(refused(toe, std::array<f64, 2>{0.0, -0.1}, k_tick, 0.0625));
  CHECK(refused(toe, std::array<f64, 2>{nan, 0.0}, k_tick, 0.0625));
  CHECK(refused(toe, behind, 0.0, 0.0625));
  CHECK(refused(toe, behind, k_tick, 0.0));
  CHECK(refused(FootWall{FootToe::toe, 0.0, 0.5, k_g}, behind, k_tick, 0.0625));
  CHECK(refused(FootWall{FootToe::toe, 2.0, nan, k_g}, behind, k_tick, 0.0625));
  CHECK(refused(FootWall{FootToe::pool, 2.0, 0.5, 0.0}, behind, k_tick, 0.0625));
  for (usize i = 0; i < x.size(); ++i) {
    CHECK(x[i] == kept[i]);
    CHECK(y[i] == 0.0);
  }
  CHECK(water_state::wall_push_m3_per_s2(FootToe::jet, 0.3, 1.0, k_g) == 0.0);
  CHECK(water_state::wall_push_m3_per_s2(FootToe::toe, 0.0, 1.0, k_g) == 0.0);
  CHECK(water_state::wall_push_m3_per_s2(FootToe::pool, 0.3, -1.0, k_g) == 0.0);
  CHECK(water_state::toe_depth_m(0.3, nan, k_g) == 0.0);
}

TEST_CASE("water_state: fall foot: each foot cell reads the water one cell back up the fall") {
  // A grid of 8 by 4; cell 10 is (2, 1), 18 is (2, 2).
  Vector<u32> back;
  const auto found = [&](std::initializer_list<u32> cells, f64 dx, f64 dy,
                         std::initializer_list<u32> want) {
    const std::vector<u32> foot(cells);
    if (!water_state::foot_back_cells(foot, 8, 4, dx, dy, back)) return false;
    return std::equal(back.begin(), back.end(), want.begin(), want.end());
  };
  CHECK(found({10, 18}, 1.0, 0.0, {9, 17}));
  // Two cells deep: each walks back past its own foot.
  CHECK(found({10, 11}, 1.0, 0.0, {9, 9}));
  CHECK(found({10, 11}, -1.0, 0.0, {12, 12}));
  // (2.5, 2.5) back by (0.75, 1) is in (1, 1), cell 9; and where the grid ends, the cell itself.
  CHECK(found({18}, 0.6, 0.8, {9}));
  CHECK(found({8}, 1.0, 0.0, {8}));
  CHECK_FALSE(found({10}, 0.0, 0.0, {}));
  CHECK_FALSE(found({10}, std::nan(""), 1.0, {}));
  CHECK_FALSE(found({32}, 1.0, 0.0, {}));
  CHECK(back.empty());
  // Over the foot's bed: level ground, a sill between, ground lower and dry, and the drop's wall.
  CHECK(water_state::foot_behind_m(1.0, 0.07, 1.0, 0.3) == 0.3);
  CHECK(std::fabs(water_state::foot_behind_m(0.0, 0.2, 0.1, 0.05) - 0.15) < 1e-15);
  CHECK(water_state::foot_behind_m(0.0, 0.2, -0.5, 0.2) == 0.0);
  CHECK(water_state::foot_behind_m(0.0, 0.07, 1.0, 0.02) == 0.07);
  // A dry foot on level ground reads the water behind it: that water already pushes.
  CHECK(water_state::foot_behind_m(0.0, 0.0, 0.0, 0.3) == 0.3);
}

TEST_CASE("water_state: fall foot: the pool takes the jet's momentum, no more and no less") {
  // Each fall into the middle of its still pool, 20 m square, its jet along (0.6, 0.8), for ten
  // ticks. The scheme's faces reach one cell a step, and the walls are 33 cells or more from the
  // foot, so while fewer steps than that have run no wall has felt anything: the only push on the
  // water is the walls' own standing pressure, equal and opposite, and the pool's momentum is what
  // the jet brought. The bed is flat and there is no friction, so every other term is a face's flux
  // taken from one cell and given to the next. What rounds: each step's two differences and sum a
  // cell of face terms no larger than P = 4 g h^2 (the momentum flux and the pressure, twice the
  // pool's own), 8 roundings of eps P dt / cell a cell a step, and the sum over the cells.
  for (const Fall& f : k_falls) {
    CAPTURE(std::string(f.name));
    const f64 delay = water_state::free_fall_delay_s(f.drop_m, k_g);
    const f64 v = water_state::brink_speed_m_per_s(f.discharge / f.width_m, k_g);
    FallLink link(delay, water_state::fall_ring_ticks(delay, 1.0), FallLip{f.width_m, k_g});
    REQUIRE(link.fill(f.discharge));
    Pool pool(f.pool_m);
    const std::vector<u32> cells = middle_column(f.across);
    const f64 volume_before = pool.solver.surface_volume_m3();
    f64 landed = 0.0;
    f64 water = 0.0;
    const u32 ticks = 10;
    for (u32 k = 0; k < ticks; ++k) {
      const Landing a = link.land(k_tick);
      landed += a.momentum_m4_per_s;
      water += a.volume_m3;
      const Foot foot{7, cells, a.volume_m3, a.momentum_m4_per_s, 0.6, 0.8};
      REQUIRE(pool.feet(std::span<const Foot>(&foot, 1), k_tick));
      pool.solver.advance(pool.in, k_tick);
      link.push(f.discharge * k_tick, k_tick);
    }
    const u64 steps = pool.solver.ledger().steps;
    REQUIRE(steps < 33u);
    const f64 count = static_cast<f64>(k_side) * k_side;
    const f64 face = 4.0 * k_g * f.pool_m * f.pool_m;
    const f64 bound =
        8.0 * k_eps * face * k_tick / k_cell * static_cast<f64>(steps) * count * k_cell * k_cell +
        count * k_eps * landed;
    const f64 got_x = pool.total(pool.solver.momentum_x());
    const f64 got_y = pool.total(pool.solver.momentum_y());
    MESSAGE(std::string(f.name) << ": " << steps << " steps, landed " << landed
                                << " m^4/s, the pool holds " << got_x << ", " << got_y << ", bound "
                                << bound);
    CHECK(std::fabs(got_x - 0.6 * landed) <= bound);
    CHECK(std::fabs(got_y - 0.8 * landed) <= bound);
    // rho q v_b a metre over the width for the time, which is the grounding's own.
    CHECK(std::fabs(landed - f.discharge * v * ticks * k_tick) <= 1e-12 * f.discharge * delay * v);
    CHECK(std::fabs(pool.solver.surface_volume_m3() - volume_before - water) <=
          4.0 * count * k_eps * volume_before);
  }
}

TEST_CASE(
    "water_state: fall foot: feet add in their ids' order, and what does not fit is refused") {
  const std::vector<u32> a_cells{3, 4, 5};
  const std::vector<u32> b_cells{4, 5, 6};
  const std::vector<u32> c_cells{5};
  const Foot a{9, a_cells, 0.01, 0.017, 0.8, 0.6};
  const Foot b{2, b_cells, 0.03, 0.011, -0.6, 0.8};
  const Foot c{5, c_cells, 0.07, 0.13, 0.0, -1.0};
  std::array<f64, 8> x1{}, y1{}, x2{}, y2{};
  const std::array<Foot, 3> one{a, b, c};
  const std::array<Foot, 3> two{c, a, b};
  REQUIRE(water_state::add_foot_momentum(one, k_tick, 0.0625, x1, y1));
  REQUIRE(water_state::add_foot_momentum(two, k_tick, 0.0625, x2, y2));
  for (usize i = 0; i < x1.size(); ++i) {
    CHECK(x1[i] == x2[i]);
    CHECK(y1[i] == y2[i]);
  }
  // b then c then a at cell 5, by hand.
  const f64 per = 1.0 / (0.0625 * k_tick);
  CHECK(std::fabs(x1[5] - per * (-0.6 * 0.011 / 3.0 + 0.8 * 0.017 / 3.0)) <= 1e-13 * per);
  CHECK(std::fabs(y1[5] - per * (0.8 * 0.011 / 3.0 - 0.13 + 0.6 * 0.017 / 3.0)) <= 1e-13 * per);
  std::array<f64, 8> x{}, y{};
  std::array<f64, 7> narrow{};
  const auto refused = [&](const Foot& foot, f64 tick_s) {
    return !water_state::add_foot_momentum(std::span<const Foot>(&foot, 1), tick_s, 0.0625, x, y);
  };
  const std::vector<u32> past{8};
  const f64 nan = std::nan("");
  CHECK(refused(Foot{1, a_cells, 0.01, -0.1, 1.0, 0.0}, k_tick));
  CHECK(refused(Foot{1, a_cells, 0.01, nan, 1.0, 0.0}, k_tick));
  CHECK(refused(Foot{1, a_cells, 0.01, 0.1, nan, 0.0}, k_tick));
  CHECK(refused(Foot{1, past, 0.01, 0.1, 1.0, 0.0}, k_tick));
  CHECK(refused(Foot{1, a_cells, 0.01, 0.1, 1.0, 0.0}, 0.0));
  CHECK_FALSE(water_state::add_foot_momentum(one, k_tick, 0.0625, x, narrow));
  const std::array<Foot, 2> twins{a, a};
  CHECK_FALSE(water_state::add_foot_momentum(twins, k_tick, 0.0625, x, y));
  for (usize i = 0; i < x.size(); ++i) {
    CHECK(x[i] == 0.0);
    CHECK(y[i] == 0.0);
  }
  // The solver refuses a momentum source that does not cover its grid.
  Pool pool(1.0);
  pool.in.momentum_source_x_m2_per_s2 = std::span<const f64>(pool.push_x).first(10);
  CHECK(pool.solver.step(pool.in, k_tick) == 0.0);
}

// ---- one run of a side --------------------------------------------------------------------------

TEST_CASE("water_state: fall foot: a run of a side keeps its own sum") {
  // A mound collapsing over a flat floor and out through all four sides, each listed twice over: as
  // one run of the whole side, whose sum is the ledger's to the bit; and as a wall, a critical lip
  // of six cells, a wall and an outflow-only stretch, whose runs' sums are the side's to the
  // rounding, the walls' exactly 0. The lip's own sum is what a fall link takes.
  constexpr u32 n = 24;
  const auto run = [](std::span<const EdgeRun> list, std::array<std::vector<f64>, 4>& runs,
                      std::array<f64, 4>& sides, u64& steps) {
    Config c;
    c.nx = n;
    c.ny = n;
    c.cell_m = k_cell;
    c.gravity = k_g;
    for (std::span<const EdgeRun>& side : c.edge_runs)
      side = list;
    Solver solver(c);
    const std::vector<f64> bed(n * n, 0.0);
    for (u32 y = 0; y < n; ++y)
      for (u32 x = 0; x < n; ++x)
        solver.depth()[y * n + x] = x > 6 && x < 15 && y > 8 && y < 19 ? 0.6 : 0.05;
    Inputs in;
    in.bed_m = bed;
    steps = solver.advance(in, 1.5);
    for (u32 e = 0; e < 4; ++e) {
      const std::span<const f64> out = solver.edge_run_out_m3(e);
      runs[e].assign(out.begin(), out.end());
      sides[e] = solver.ledger().edge_out_m3[e];
    }
    solver.reset_ledger();
    for (u32 e = 0; e < 4; ++e)
      for (const f64 out : solver.edge_run_out_m3(e))
        CHECK(out == 0.0);
  };
  std::array<std::vector<f64>, 4> runs;
  std::array<f64, 4> sides{};
  u64 steps = 0;
  const std::array<EdgeRun, 1> whole{EdgeRun{Edge::critical, n}};
  run(whole, runs, sides, steps);
  REQUIRE(steps > 10u);
  for (u32 e = 0; e < 4; ++e) {
    REQUIRE(runs[e].size() == 1u);
    CHECK(runs[e][0] > 0.0);
    CHECK(runs[e][0] == sides[e]);
  }
  const std::array<EdgeRun, 4> parts{EdgeRun{Edge::closed, 5}, EdgeRun{Edge::critical, 6},
                                     EdgeRun{Edge::closed, 4}, EdgeRun{Edge::outflow, 9}};
  run(parts, runs, sides, steps);
  for (u32 e = 0; e < 4; ++e) {
    CAPTURE(e);
    REQUIRE(runs[e].size() == 4u);
    CHECK(runs[e][0] == 0.0);
    CHECK(runs[e][2] == 0.0);
    CHECK(runs[e][1] > 0.0);
    CHECK(runs[e][3] > 0.0);
    // Every term is out (a critical lip and an outflow-only edge give none back here), so each of
    // the two sums rounds by at most (steps + n) eps of itself, and the check doubles it.
    CHECK(std::fabs(runs[e][1] + runs[e][3] - sides[e]) <=
          4.0 * static_cast<f64>(steps * n) * k_eps * sides[e]);
  }
  // A side with no list has no run to ask about.
  Config plain;
  plain.nx = n;
  plain.ny = n;
  const Solver none(plain);
  CHECK(none.edge_run_out_m3(1).empty());
}

// ---- the windows alone --------------------------------------------------------------------------

TEST_CASE("water_state: fall foot: the windows alone land what the link lands, to the bit") {
  // FallWindows kept beside a plain array of doubles, as the card keeps its slots, against a
  // FallLink fed the same sums: every tick's water and what stays in the air are the same bytes.
  // The ticks run from a hundredth of the rate to a hundred times it, with ticks of no length among
  // them, through a ring small enough that it fills and merges, then a clear and a fill.
  const f64 delay = 0.638551;
  const u32 entries = 24;
  FallLink link(delay, entries);
  FallWindows windows(delay, entries);
  REQUIRE(windows.valid());
  std::vector<f64> slots(entries, 0.0);
  u32 noise = 0x2545f491u;
  const auto next = [&noise]() {
    noise ^= noise << 13;
    noise ^= noise >> 17;
    noise ^= noise << 5;
    return static_cast<f64>(noise % 10007u) / 10007.0;
  };
  u32 differ = 0;
  u32 merges = 0;
  u32 splits = 0;
  u32 wholes = 0;
  const auto tick = [&](f64 t) {
    const FallPlan plan = windows.land(t);
    f64 landed = 0.0;
    u32 slot = plan.first;
    for (u32 k = 0; k < plan.whole + plan.split; ++k) {
      if (k < plan.whole) {
        landed += slots[slot];
        slots[slot] = 0.0;
      } else {
        const f64 held = slots[slot];
        f64 estimate = held * plan.share[k - plan.whole];
        estimate = estimate < held ? estimate : held;
        estimate = estimate > 0.0 ? estimate : 0.0;
        const f64 rest = held - estimate;
        landed += held - rest;
        slots[slot] = rest;
      }
      slot = slot + 1 == entries ? 0u : slot + 1;
    }
    wholes += plan.whole;
    splits += plan.split;
    differ += landed != link.release(t) ? 1u : 0u;
    const f64 lip = 1e-3 + next() * 0.02;
    if (t > 0.0) {
      link.push(lip, t);
      FallSlot at;
      REQUIRE(windows.push(t, at));
      slots[at.slot] = at.merge ? slots[at.slot] + lip : lip;
      merges += at.merge ? 1u : 0u;
    } else {
      FallSlot at;
      CHECK_FALSE(windows.push(t, at));
    }
    differ += windows.in_flight() != link.in_flight() ? 1u : 0u;
  };
  FallSlot at;
  REQUIRE(windows.fill(at));
  REQUIRE(link.fill(0.1));
  slots[at.slot] = 0.1 * delay;
  for (u32 k = 0; k < 4000; ++k) {
    const u32 phase = (k / 100) % 5;
    const f64 rate = phase == 0   ? 1.0
                     : phase == 1 ? 0.01 + next()
                     : phase == 2 ? 4.0
                     : phase == 3 ? 100.0 * next()
                                  : (k % 3 == 0 ? 0.0 : 0.5);
    tick(k_tick * rate);
  }
  CHECK(differ == 0u);
  CHECK(link.ledger().merges == merges);
  CHECK(merges > 0u);
  CHECK(splits > 0u);
  CHECK(wholes > 0u);
  FallSlot refused;
  CHECK_FALSE(windows.fill(refused));  // an entry is in the air
  windows.clear();
  link.drop();
  CHECK(windows.in_flight() == 0u);
  REQUIRE(windows.fill(at));
  REQUIRE(link.fill(0.2));
  std::fill(slots.begin(), slots.end(), 0.0);
  slots[at.slot] = 0.2 * delay;
  for (u32 k = 0; k < 100; ++k)
    tick(k_tick);
  CHECK(differ == 0u);
  const FallWindows bad(0.0, 4);
  CHECK_FALSE(bad.valid());
  CHECK_FALSE(FallWindows(1.0, 1).valid());
}
