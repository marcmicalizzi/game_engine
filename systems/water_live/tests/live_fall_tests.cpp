// A fall's two ends, the reference's form (roadmap W255; docs/subsystems/water_live.md, "A fall's
// two ends"): the four ways its tiles may sleep or wake, a retirement, a save, and the sleeping
// end's three policies. No device. The fall is the live-falls grounding's tall one, 1 m^3/s over
// 3 m dropping 10 m into 1.5 m of water, 1.428 s in the air: 85.7 ticks at a world rate of 1.
#include <foundation/tunables/tunables.h>
#include <systems/water_live/live_fall.h>
#include <systems/water_live/tiles.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;
using water_live::LiveFall;
using water_live::LiveFallDesc;
using water_live::TiledArea;
using water_live::TileObserver;
using water_live::TileRanges;
using water_live::TileTick;
using water_live::TileWake;
using water_state::Edge;
using water_state::FootToe;
using water_state::SleepingEnd;

namespace {

constexpr f64 k_tick_s = 1.0 / 60.0;
constexpr f64 k_eps = 0x1p-53;
constexpr f64 k_q = 1.0;  // m^3/s
constexpr f64 k_width = 3.0;
constexpr f64 k_drop = 10.0;
constexpr u32 k_across = 12;
constexpr u32 k_reach = 32;  // 8 m
constexpr u32 k_pool = 24;   // 6 m
// The delay's ticks at a rate of 1, rounded up: every sum pushed at a tick has landed by the end of
// the 86th tick after it.
constexpr u32 k_delay_ticks = 86;

DomainDesc area(u32 nx, u32 ny, i32 cx, f64 depth) {
  DomainDesc d;
  d.name = "fall";
  d.live = true;
  d.grid.nx = nx;
  d.grid.ny = ny;
  d.grid.cell_m = 0.25f;
  d.grid.origin = WorldPos{cx * 0.25, 0.0, 0.0};
  d.manning = 0.03;
  d.bed_m.assign(nx * ny, 0.0);
  d.depth_m.assign(nx * ny, depth);
  d.hu_m2s.assign(nx * ny, 0.0);
  d.hv_m2s.assign(nx * ny, 0.0);
  return d;
}

// The reach above the lip, a flux edge west and the lip its east side, and the pool below, walls
// but a stage edge east. The pool stands straight below in the plane, so its corner is the lip.
struct Ends {
  DomainDesc upper;
  DomainDesc lower;
};

Ends raw_ends() {
  Ends e;
  e.upper = area(k_reach, k_across, 0, 0.35);
  e.upper.hu_m2s.assign(k_reach * k_across, k_q / k_width);
  e.upper.edges.west = Edge::flux;
  e.upper.edges.east = Edge::critical;
  e.upper.edge_discharge_m3s[0] = k_q;
  e.lower = area(k_pool, k_across, static_cast<i32>(k_reach), 1.5);
  e.lower.edges.east = Edge::stage;
  e.lower.edge_level_m[1] = 1.5;
  return e;
}

struct Rig {
  TiledArea upper;
  TiledArea lower;
  LiveFall fall;
  u64 tick = 0;
  u64 stepped = 0;

  explicit Rig(const Ends& ends, FootToe toe = FootToe::jet) {
    // An observer holds only the area it stands in: 1 m to wake, 1 m more to hold.
    const TileRanges ranges{1.0, 1.0};
    std::string error;
    REQUIRE_MESSAGE(upper.create(ends.upper, ranges, &error), error);
    REQUIRE_MESSAGE(lower.create(ends.lower, ranges, &error), error);
    LiveFallDesc d;
    d.id = 1;
    d.upper = &upper;
    d.side = water_live::k_edge_east;
    d.lower = &lower;
    d.drop_m = k_drop;
    d.width_m = k_width;
    d.solved_m3s = k_q;
    d.direction_x = 1.0;
    d.toe = toe;
    // The grids' beds are each at their own zero, so the wall is the drop's figure here.
    d.wall_m = toe == FootToe::jet ? 0.0 : k_drop;
    // The landing: v_b sqrt(2H/g) = 2.96 m out, the pool's twelfth column.
    const f64 out = water_state::brink_speed_m_per_s(k_q / k_width, d.gravity) *
                    water_state::free_fall_delay_s(k_drop, d.gravity);
    const f64 lip_z = ends.upper.grid.origin.z + 0.5 * k_width;
    REQUIRE(water_live::landing_cells(ends.lower, 8.0 + out, lip_z, 1.0, 0.0, k_width, d.cells));
    REQUIRE(d.cells.size() == k_across);
    for (u32 y = 0; y < k_across; ++y)
      CHECK(d.cells[y] == y * k_pool + 11u);
    REQUIRE_MESSAGE(fall.create(d, &error), error);
  }
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;

  // `n` ticks with an observer in the upper area, the lower, both or neither.
  void run(u32 n, bool see_upper, bool see_lower, SleepingEnd policy = SleepingEnd::seam_count,
           f64 rate = 1.0) {
    const f64 z = upper.desc().grid.origin.z + 1.5;
    std::array<TileObserver, 2> seen{};
    usize count = 0;
    if (see_upper) seen[count++] = TileObserver{2.0, z};
    if (see_lower) seen[count++] = TileObserver{12.0, z};
    std::array<TiledArea*, 2> areas{&upper, &lower};
    std::array<LiveFall*, 1> falls{&fall};
    for (u32 k = 0; k < n; ++k) {
      TileTick t;
      t.tick = tick++;
      t.length_s = k_tick_s * rate;
      t.world_rate = rate;
      t.observers = std::span<const TileObserver>(seen.data(), count);
      REQUIRE(water_live::tick_falls(areas, falls, t, policy));
      if (rate > 0.0) ++stepped;
    }
  }
  void raise_reach(f64 by_m) {
    for (u32 i = 0; i < upper.tile_count(); ++i)
      for (f64& h : upper.page_depth(i))
        h += by_m;
  }
};

// The two areas after 40 s of the fall between them, which is over eight of the reach's relaxation
// times (its 8 m^3 behind a critical outlet, S / 1.5 Q = 5 s): the steady state the cases use as
// the baked answer, so a live end stands where the baked one did. Made once.
const Ends& settled() {
  static std::unique_ptr<Ends> slot;
  if (slot == nullptr) {
    auto ends = std::make_unique<Ends>(raw_ends());
    Rig rig(*ends);
    rig.run(2400, true, true);
    const auto take = [](const TiledArea& from, DomainDesc& to) {
      for (u32 y = 0; y < to.grid.ny; ++y)
        for (u32 x = 0; x < to.grid.nx; ++x) {
          const u32 i = y * to.grid.nx + x;
          to.depth_m[i] = from.depth(x, y);
          to.hu_m2s[i] = from.momentum_x(x, y);
          to.hv_m2s[i] = from.momentum_y(x, y);
        }
    };
    take(rig.upper, ends->upper);
    take(rig.lower, ends->lower);
    slot = std::move(ends);
  }
  return *slot;
}

// The three accounts that must close whatever the ends did, each to the rounding of sums of at most
// two terms a tick over n ticks of water V: within 2 n eps of V a sum, at most five sums an
// account, doubled: 20 n eps V. The pool's source is a rate times its sub-steps' lengths, at most
// four a tick, over 12 cells: 100 n eps V.
void check_accounts(const Rig& rig) {
  const water_state::FallLinkLedger& l = rig.fall.link().ledger();
  const water_live::LiveFallAccount& a = rig.fall.account();
  const f64 volume = l.in_m3 + l.filled_m3 + 1e-3;
  const f64 bound = 20.0 * static_cast<f64>(rig.stepped + 1) * k_eps * volume;
  CHECK(std::fabs(l.in_m3 + l.filled_m3 - l.out_m3 - l.dropped_m3 - rig.fall.link().store_m3() -
                  l.roundoff_m3) <= bound);
  CHECK(std::fabs(l.in_m3 - l.backflow_m3 - a.live_in_m3 - a.solved_in_m3) <= bound);
  CHECK(std::fabs(l.out_m3 - a.landed_awake_m3 - a.landed_asleep_m3) <= bound);
  CHECK(std::fabs(l.dropped_m3 - a.rested_m3 - a.saved_m3) <= bound);
  CHECK(std::fabs(rig.lower.account().source_m3 - a.landed_awake_m3) <= 5.0 * bound);
  CHECK(l.refused_m3 == 0.0);
  CHECK(l.merges == 0u);
}

}  // namespace

TEST_CASE("water_live: fall ends: both asleep is the baked answer, and the link rests") {
  Rig rig(raw_ends());
  rig.run(200, false, false);
  CHECK_FALSE(rig.fall.running());
  CHECK(rig.fall.link().in_flight() == 0u);
  CHECK(rig.fall.link().ledger().filled_m3 == 0.0);
  CHECK(rig.upper.account().substeps == 0u);
  CHECK(rig.lower.account().substeps == 0u);
  CHECK(rig.fall.deep_foot());  // 1.5 m against Rand's 0.77 m
}

TEST_CASE("water_live: fall ends: a foot awake under a sleeping lip is fed the solved discharge") {
  Rig rig(raw_ends());
  rig.run(300, false, true);
  CHECK(rig.fall.running());
  CHECK_FALSE(rig.fall.lip_awake());
  const water_live::LiveFallAccount& a = rig.fall.account();
  CHECK(a.live_in_m3 == 0.0);
  CHECK(a.landed_asleep_m3 == 0.0);
  // The woken ring lands Q from its first tick: 300 ticks of Q t, to the rounding of what it held.
  CHECK(std::fabs(a.landed_awake_m3 - k_q * 300.0 * k_tick_s) <= 1e-10);
  CHECK(a.ticks[2] == 300u);
  CHECK(rig.upper.account().substeps == 0u);
  check_accounts(rig);
}

TEST_CASE("water_live: fall ends: a live lip over a sleeping foot counts, and wakes it by need") {
  // The settled fall with its lip awake: what lands is the baked discharge to a thousandth or so,
  // no wave over the pool passes the bound (0.075 m of the 1.5 m, against a change of q under a
  // hundredth of 0.33 m^2/s: under 1 mm), and the foot sleeps through 300 ticks. Then 0.4 m more
  // water is stood over the reach: its lip passes at least the critical discharge of that depth,
  // over 0.9 m^2/s, 0.6 more than the baked, whose wave over the pool is 0.15 m; the foot wakes by
  // need, at a check's tick plus the period, no sooner than the fall's delay after the surge.
  Rig rig(settled());
  rig.run(300, true, false);
  CHECK(rig.fall.lip_awake());
  CHECK_FALSE(rig.fall.foot_awake());
  CHECK(rig.fall.account().needs == 0u);
  CHECK(rig.fall.account().landed_awake_m3 == 0.0);
  CHECK(std::fabs(rig.fall.account().foot_count_m3) <= 0.01 * k_q * 5.0);
  check_accounts(rig);
  const u64 surge = rig.tick;
  rig.raise_reach(0.4);
  u32 waited = 0;
  while (!rig.fall.foot_awake() && waited < 600) {
    rig.run(1, true, false);
    ++waited;
  }
  REQUIRE(rig.fall.foot_awake());
  const u64 woke = rig.tick - 1;
  MESSAGE("surge at tick " << surge << ", the foot awake at " << woke << "; its count "
                           << rig.fall.account().foot_count_m3 << " m^3");
  CHECK(rig.lower.woken_by(0) == TileWake::need);
  CHECK(woke % water_live::k_check_ticks == 0u);
  CHECK(woke >= surge + k_delay_ticks - 1);
  CHECK(rig.fall.account().foot_count_m3 > 0.0);
  rig.run(120, true, false);
  CHECK(rig.fall.account().landed_awake_m3 > 0.0);
  CHECK(rig.fall.account().ticks[1] > 0u);
  CHECK(rig.fall.account().ticks[3] > 0u);
  check_accounts(rig);
}

TEST_CASE("water_live: fall ends: both awake carries the lip's own water a delay later") {
  Rig rig(settled());
  rig.run(1, true, true);
  rig.raise_reach(0.4);
  // What lands over ticks [n + delay] is what the lip let out up to n, whichever tick it is read
  // at: the fill first, then the lip's sums in order.
  f64 lip = 0.0;
  for (u32 k = 0; k < 240; ++k) {
    rig.run(1, true, true);
    lip += rig.upper.lip_out_m3(0, water_live::k_edge_east);
  }
  const water_live::LiveFallAccount& a = rig.fall.account();
  CHECK(a.solved_in_m3 == 0.0);
  CHECK(a.landed_asleep_m3 == 0.0);
  CHECK(lip > 1.2 * k_q * 4.0);  // the surge went over
  CHECK(std::fabs(rig.fall.link().ledger().backflow_m3) == 0.0);
  // The pool holds the momentum's sign: under the foot the water runs away from the lip.
  CHECK(rig.lower.momentum_x(11, 6) > 0.0);
  CHECK(std::fabs(rig.lower.momentum_x(11, 6)) > std::fabs(rig.lower.momentum_y(11, 6)));
  check_accounts(rig);
}

TEST_CASE("water_live: fall ends: a retired lip drains its live water within one delay") {
  Rig rig(settled());
  rig.run(1, true, true);
  rig.raise_reach(0.4);
  rig.run(60, true, true);
  // The observer above leaves: the lip's tile retires at the next tick, whose push is the solved
  // discharge's already, so the last live sum has landed 86 ticks on.
  rig.run(k_delay_ticks, false, true);
  CHECK_FALSE(rig.fall.lip_awake());
  f64 worst = 0.0;
  for (u32 k = 0; k < 30; ++k) {
    const f64 before = rig.fall.link().ledger().out_m3;
    rig.run(1, false, true);
    worst = std::max(worst, std::fabs(rig.fall.link().ledger().out_m3 - before - k_q * k_tick_s));
  }
  CHECK(worst <= 1e-12);
  check_accounts(rig);
  // The foot retires too: a delay later the link rests, and what it put down is the baked water in
  // the air between a tick's release and its push, Q (D - t).
  CHECK(rig.fall.running());
  rig.run(k_delay_ticks + 1, false, false);
  CHECK_FALSE(rig.fall.running());
  CHECK(rig.fall.link().in_flight() == 0u);
  const f64 delay = rig.fall.link().delay_s();
  CHECK(std::fabs(rig.fall.account().rested_m3 - k_q * (delay - k_tick_s)) <= 1e-10);
  check_accounts(rig);
  // And an end that wakes again finds the fall as the first wake did.
  rig.run(1, false, true);
  CHECK(rig.fall.running());
  CHECK(std::fabs(rig.fall.link().ledger().filled_m3 - 2.0 * k_q * delay) <= 1e-12);
}

TEST_CASE("water_live: fall ends: a save drops the water in the air and counts it") {
  Rig rig(settled());
  rig.run(100, true, true);
  const f64 held = rig.fall.link().store_m3();
  CHECK(held > 0.0);
  CHECK(rig.fall.save() == held);
  CHECK(rig.fall.account().saved_m3 == held);
  CHECK(rig.fall.link().in_flight() == 0u);
  CHECK(rig.fall.save() == 0.0);
  // The load: the ring is filled as a wake fills it, whatever was in it.
  rig.run(1, true, true);
  CHECK(std::fabs(rig.fall.link().ledger().filled_m3 - 2.0 * k_q * rig.fall.link().delay_s()) <=
        1e-12);
  rig.run(100, true, true);
  check_accounts(rig);
}

TEST_CASE("water_live: fall ends: a world rate of 0 lands nothing and moves nothing") {
  Rig rig(settled());
  rig.run(40, true, true);
  const water_state::FallLinkLedger before = rig.fall.link().ledger();
  const f64 held = rig.fall.link().store_m3();
  rig.run(90, true, true, SleepingEnd::seam_count, 0.0);
  CHECK(rig.fall.link().store_m3() == held);
  CHECK(rig.fall.link().ledger().out_m3 == before.out_m3);
  CHECK(rig.fall.link().ledger().in_m3 == before.in_m3);
  rig.run(20, true, true, SleepingEnd::seam_count, 4.0);
  rig.run(40, true, true, SleepingEnd::seam_count, 0.5);
  check_accounts(rig);
}

TEST_CASE("water_live: fall ends: the ring, its ledger and a save do not know the policy") {
  // The same ends under each of the three policies, and under all three in turn: with both ends
  // awake a policy has nothing to decide, and the ring's ledger, the water in the air and what a
  // save drops are the same bytes. This is what lets the policy be swapped in a running world.
  std::array<water_state::FallLinkLedger, 4> ledger{};
  std::array<f64, 4> saved{};
  for (u32 p = 0; p < 4; ++p) {
    Rig rig(settled());
    rig.run(1, true, true);
    rig.raise_reach(0.2);
    for (u32 k = 0; k < 6; ++k)
      rig.run(30, true, true, static_cast<SleepingEnd>(p < 3 ? p : k % 3));
    saved[p] = rig.fall.save();
    ledger[p] = rig.fall.link().ledger();
  }
  for (u32 p = 1; p < 4; ++p) {
    CAPTURE(p);
    CHECK(ledger[p].in_m3 == ledger[0].in_m3);
    CHECK(ledger[p].out_m3 == ledger[0].out_m3);
    CHECK(ledger[p].filled_m3 == ledger[0].filled_m3);
    CHECK(ledger[p].dropped_m3 == ledger[0].dropped_m3);
    CHECK(ledger[p].roundoff_m3 == ledger[0].roundoff_m3);
    CHECK(saved[p] == saved[0]);
  }
  // Swapped while water is in the air over a sleeping foot, nothing in the air changes.
  Rig rig(settled());
  rig.run(50, true, false);
  const f64 held = rig.fall.link().store_m3();
  rig.run(1, true, false, SleepingEnd::both_awake, 0.0);
  CHECK(rig.fall.link().store_m3() == held);
  CHECK(water_live::fall_sleeping_end() == SleepingEnd::seam_count);  // the tunable's default
}

TEST_CASE("water_live: fall ends: the other two policies") {
  SUBCASE("wake_both: each end wakes the other, and the foot stays while the lip does") {
    Rig rig(settled());
    rig.run(1, true, false, SleepingEnd::wake_both);
    CHECK(rig.fall.foot_awake());  // the same tick, before either stepped
    CHECK(rig.fall.account().landed_asleep_m3 == 0.0);
    rig.run(900, true, false, SleepingEnd::wake_both);
    CHECK(rig.fall.foot_awake());  // it stands within the bound and would have settled
    rig.run(2, false, false, SleepingEnd::wake_both);
    CHECK_FALSE(rig.fall.lip_awake());  // retired by its own rule, not held by the foot
    check_accounts(rig);
    Rig below(settled());
    below.run(1, false, true, SleepingEnd::wake_both);
    CHECK(below.fall.lip_awake());
    CHECK(below.upper.woken_by(0) == TileWake::need);
  }
  SUBCASE("both_awake: over a sleeping foot the fall is the baked one") {
    Rig rig(settled());
    rig.run(1, true, false, SleepingEnd::both_awake);
    rig.raise_reach(0.4);
    rig.run(300, true, false, SleepingEnd::both_awake);
    CHECK_FALSE(rig.fall.foot_awake());
    const water_live::LiveFallAccount& a = rig.fall.account();
    CHECK(a.live_in_m3 == 0.0);
    CHECK(std::fabs(a.solved_in_m3 - k_q * 301.0 * k_tick_s) <= 1e-10);
    CHECK(std::fabs(a.foot_count_m3) <= 1e-10);
    CHECK(a.lip_count_m3 > 0.0);  // the surge is the lip's own count
    check_accounts(rig);
    // The foot awake, the fall is live from that tick.
    rig.run(10, true, true, SleepingEnd::both_awake);
    CHECK(a.live_in_m3 > 0.0);
    check_accounts(rig);
  }
}

TEST_CASE("water_live: fall ends: a lip over two tiles counts each cell once") {
  // The same reach with its corner six cells short of a tile's line, so the lip's twelve cells are
  // six in each of two tiles. Each tile's grid reaches one cell into the other, and that cell would
  // add its crossing to both tiles' sums, 2 of 12 too much; as a wall there it adds nothing. The
  // reach is uniform across the flow, so the two tiles' lips are the one tile's halves. The bound:
  // the two rigs' sub-steps may differ in length where a tile's ghosts are faster, and the lip's
  // sum then by the step's own error, which the settled flow makes small: a thousandth.
  // Both start from the one tile's settled flow and run one second. That a reach cut like this one
  // is fed whole and settles by itself to the uncut flow is W378's case (tiles_tests.cpp).
  Ends moved = settled();
  moved.upper.grid.origin.z = 58 * 0.25;
  moved.lower.grid.origin.z = 58 * 0.25;
  Rig whole(settled());
  Rig cut(moved);
  REQUIRE(whole.upper.tile_count() == 1u);
  REQUIRE(cut.upper.tile_count() == 2u);
  f64 one = 0.0;
  f64 low = 0.0;
  f64 high = 0.0;
  for (u32 k = 0; k < 60; ++k) {
    whole.run(1, true, true);
    cut.run(1, true, true);
    one += whole.upper.lip_out_m3(0, water_live::k_edge_east);
    low += cut.upper.lip_out_m3(0, water_live::k_edge_east);
    high += cut.upper.lip_out_m3(1, water_live::k_edge_east);
  }
  MESSAGE("one tile " << one << " m^3; two " << low << " + " << high);
  CHECK(std::fabs(low + high - one) <= 1e-3 * one);
  CHECK(std::fabs(low - high) <= 1e-3 * one);
  check_accounts(cut);
}

TEST_CASE("water_live: fall ends: a floor under a fall runs out at the toe's speed when asked to") {
  // The tall fall onto a floor with no friction and a free edge, fed the solved discharge (W377;
  // water_state.md, "The toe's branch"). By hand, a metre of lip: q 0.333, d_c 0.225 m, so y_1 =
  // 0.54 x 10 x (1.13e-5)^0.425 = 0.0427 m at 7.81 m/s. With the jet alone the run-out has 0.692 of
  // force, less than the critical section's 0.742, and leaves near 1.5 m/s. The pool's form adds
  // g y_p^2 / 2 to that, y_p = 10 x (1.13e-5)^0.22 = 0.816 m, so 3.96 of force: 0.0281 m deep at
  // 11.87 m/s. Three speeds far enough apart that no value of the setting passes for another.
  Ends ends = raw_ends();
  ends.lower = area(k_pool, k_across, static_cast<i32>(k_reach), 0.05);
  ends.lower.manning = 0.0;
  ends.lower.edges.east = Edge::critical;
  const f64 q = k_q / k_width;
  const f64 toe_speed = q / water_state::toe_depth_m(q, k_drop, 9.81);
  CHECK(std::fabs(toe_speed - 7.81) < 0.01);
  // The fast depth that carries the pool form's force, by halving under the critical depth.
  const f64 y_p = k_drop * std::pow(q * q / (9.81 * k_drop * k_drop * k_drop), 0.22);
  const f64 force = q * water_state::brink_speed_m_per_s(q, 9.81) + 0.5 * 9.81 * y_p * y_p;
  f64 thin = 1e-4;
  f64 deep = std::cbrt(q * q / 9.81);
  for (u32 k = 0; k < 100; ++k) {
    const f64 h = 0.5 * (thin + deep);
    (q * q / h + 0.5 * 9.81 * h * h > force ? thin : deep) = h;
  }
  const f64 pool_speed = q / deep;
  CHECK(std::fabs(pool_speed - 11.87) < 0.02);
  const std::array<FootToe, 3> toes{FootToe::jet, FootToe::toe, FootToe::pool};
  std::array<f64, 3> speed{};
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    Rig rig(ends, toes[k]);
    CHECK_FALSE(rig.fall.deep_foot());
    // 40 s, as settled() takes: by the jet alone the 2.75 m behind the foot fill from 0.05 to 0.13 m
    // and the run-out lacks that water while they do, 1.8 % of q at 15 s and 0.14 % here (measured).
    rig.run(2400, false, true);
    MESSAGE("setting " << k << ": " << rig.lower.depth(10, 6) << " m behind the foot, "
                       << rig.lower.depth(0, 6) << " m at the wall");
    // Halfway from the foot, column 11, to the free edge.
    const f64 depth = rig.lower.depth(17, 6);
    REQUIRE(depth > 0.0);
    speed[k] = rig.lower.momentum_x(17, 6) / depth;
    // The flow is the fall's, and even across it: every foot cell has the same share.
    CHECK(std::fabs(speed[k] * depth - q) < 0.01 * q);
    CHECK(std::fabs(rig.lower.momentum_x(17, 0) - rig.lower.momentum_x(17, 6)) < 1e-3 * q);
    check_accounts(rig);
  }
  MESSAGE("past the foot " << speed[0] << " m/s with the jet alone, " << speed[1]
                           << " m/s by the toe, Rand's " << toe_speed << ", " << speed[2]
                           << " m/s by his pool, the balance's " << pool_speed);
  CHECK(speed[0] < 0.5 * toe_speed);
  // The scheme's face behind the foot loses about a hundredth of the toe's force (fall_foot_tests).
  CHECK(std::fabs(speed[1] - toe_speed) < 0.05 * toe_speed);
  CHECK(std::fabs(speed[2] - pool_speed) < 0.05 * pool_speed);
}

TEST_CASE("water_live: fall ends: the foot's setting gives each of its three values by name") {
  tunables::Tunable* setting = tunables::find("water_live.fall.toe");
  REQUIRE(setting != nullptr);
  CHECK(water_live::fall_foot_toe() == FootToe::jet);  // the default
  CHECK(setting->set_from_text("toe"));
  CHECK(water_live::fall_foot_toe() == FootToe::toe);
  CHECK(setting->set_from_text("pool"));
  CHECK(water_live::fall_foot_toe() == FootToe::pool);
  CHECK(setting->set_from_text("jet"));
  CHECK(water_live::fall_foot_toe() == FootToe::jet);
  setting->reset();
}

TEST_CASE("water_live: fall ends: over a deep pool the toe's branch is the jet's, to the bit") {
  // The push the tall fall's toe asks for is what 0.63 m of water gives, and the pool is 1.5 m
  // deep, so the step has all of it and nothing is added.
  Rig jet(settled());
  Rig toe(settled(), FootToe::toe);
  jet.run(120, true, true);
  toe.run(120, true, true);
  u32 differ = 0;
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_pool; ++x) {
      differ += jet.lower.depth(x, y) != toe.lower.depth(x, y) ? 1u : 0u;
      differ += jet.lower.momentum_x(x, y) != toe.lower.momentum_x(x, y) ? 1u : 0u;
    }
  CHECK(differ == 0u);
}

TEST_CASE("water_live: fall ends: the water behind a foot at a tile line is read from fine cells") {
  // A floor of two tiles with the foot in the second one's first column, so the cell behind each
  // foot cell is the first tile's last. The observer stands 4 m past the line, inside the first
  // tile's coarse range of 1 m and 1 m more: with no fall that tile goes to twice the cell (W195),
  // and the depth read there would be two columns' mean. An area a fall lands in is fine throughout,
  // a tile already coarse when the fall is made included, so the state is, to the bit, that of an
  // area that knows no coarse range.
  constexpr u32 k_floor = 128;
  constexpr u32 k_line = 64;
  DomainDesc floor = area(k_floor, k_across, 64, 0.05);
  floor.manning = 0.0;
  floor.edges.east = Edge::critical;
  const Ends above = raw_ends();
  const TileObserver o{36.0, 1.5};
  const TileRanges coarse{64.0, 1.0, 1.0};
  const TileRanges fine{64.0, 1.0};
  const auto tick_at = [&o](u64 k) {
    TileTick t;
    t.tick = k;
    t.length_s = k_tick_s;
    t.observers = std::span<const TileObserver>(&o, 1);
    return t;
  };
  std::string error;
  TiledArea alone;
  REQUIRE_MESSAGE(alone.create(floor, coarse, &error), error);
  REQUIRE(alone.tile_count() == 2u);
  alone.tick(tick_at(1));
  CHECK(alone.coarse(0));
  CHECK_FALSE(alone.coarse(1));

  struct Run {
    TiledArea upper;  // asleep throughout: the foot is fed the solved discharge
    TiledArea lower;
    LiveFall fall;
  };
  const auto run = [&](Run& r, const TileRanges& ranges, FootToe toe) {
    REQUIRE_MESSAGE(r.upper.create(above.upper, TileRanges{1.0, 1.0}, &error), error);
    REQUIRE_MESSAGE(r.lower.create(floor, ranges, &error), error);
    r.lower.wake(0, TileWake::event);
    if (ranges.coarse_m > 0.0) {
      REQUIRE(r.lower.set_coarse(0, true));
      REQUIRE(r.lower.coarse(0));
    }
    LiveFallDesc d;
    d.id = 1;
    d.upper = &r.upper;
    d.side = water_live::k_edge_east;
    d.lower = &r.lower;
    d.drop_m = k_drop;
    d.width_m = k_width;
    d.solved_m3s = k_q;
    d.direction_x = 1.0;
    d.toe = toe;
    d.wall_m = k_drop;
    for (u32 y = 0; y < k_across; ++y)
      d.cells.push_back(y * k_floor + k_line);
    REQUIRE_MESSAGE(r.fall.create(d, &error), error);
    REQUIRE(r.lower.coarse_count() == 0u);
    REQUIRE_FALSE(r.lower.can_coarsen(0));
    std::array<TiledArea*, 2> areas{&r.upper, &r.lower};
    std::array<LiveFall*, 1> falls{&r.fall};
    for (u64 k = 1; k <= 300; ++k) {
      REQUIRE(water_live::tick_falls(areas, falls, tick_at(k), SleepingEnd::seam_count));
      REQUIRE(r.lower.coarse_count() == 0u);
    }
    REQUIRE(r.lower.awake_count() == 2u);
  };
  Run asked;
  Run plain;
  Run jet;
  run(asked, coarse, FootToe::toe);
  run(plain, fine, FootToe::toe);
  run(jet, fine, FootToe::jet);
  CHECK(asked.lower.account().refined == 1u);
  u32 differ = 0;
  for (u32 y = 0; y < k_across; ++y)
    for (u32 x = 0; x < k_floor; ++x) {
      differ += asked.lower.depth(x, y) != plain.lower.depth(x, y) ? 1u : 0u;
      differ += asked.lower.momentum_x(x, y) != plain.lower.momentum_x(x, y) ? 1u : 0u;
      differ += asked.lower.momentum_y(x, y) != plain.lower.momentum_y(x, y) ? 1u : 0u;
    }
  CHECK(differ == 0u);
  // And the branch was at work: halfway to the free edge the run-out is the toe's and not the jet's.
  const auto speed = [](const Run& r) {
    const f64 depth = r.lower.depth(96, 6);
    return depth > 0.0 ? r.lower.momentum_x(96, 6) / depth : 0.0;
  };
  MESSAGE("behind the foot " << asked.lower.depth(k_line - 1, 6) << " m (its neighbour "
                             << asked.lower.depth(k_line - 2, 6) << "), past it " << speed(asked)
                             << " m/s, by the jet alone " << speed(jet));
  CHECK(speed(asked) > 2.0 * speed(jet));
}

TEST_CASE("water_live: fall ends: what is no fall is refused with a sentence") {
  TiledArea upper;
  TiledArea lower;
  const Ends ends = raw_ends();
  std::string error;
  REQUIRE(upper.create(ends.upper, {}, &error));
  REQUIRE(lower.create(ends.lower, {}, &error));
  LiveFallDesc good;
  good.upper = &upper;
  good.side = water_live::k_edge_east;
  good.lower = &lower;
  good.cells.push_back(11);
  good.drop_m = k_drop;
  good.width_m = k_width;
  good.solved_m3s = k_q;
  good.direction_x = 1.0;
  const auto refused = [](LiveFallDesc d) {
    LiveFall fall;
    std::string why;
    return !fall.create(d, &why) && !why.empty();
  };
  LiveFall fall;
  CHECK(fall.create(good, &error));
  LiveFallDesc d = good;
  d.lower = &upper;
  CHECK(refused(d));
  d = good;
  d.cells.clear();
  CHECK(refused(d));
  d = good;
  d.cells.push_back(k_pool * k_across);
  CHECK(refused(d));
  d = good;
  d.direction_z = 1.0;
  CHECK(refused(d));
  d = good;
  d.solved_m3s = 0.0;
  CHECK(refused(d));
  d = good;
  d.drop_m = 0.6;  // under three critical depths, 0.67 m
  CHECK(refused(d));
  d = good;
  d.drop_m = -1.0;  // a far end higher than the near one
  CHECK(refused(d));
  d = good;
  d.toe = FootToe::toe;  // with no wall
  CHECK(refused(d));
  d.wall_m = k_drop;
  CHECK_FALSE(refused(d));
  // Two falls of one id are not ticked.
  LiveFall twin;
  REQUIRE(twin.create(good, &error));
  std::array<TiledArea*, 2> areas{&upper, &lower};
  std::array<LiveFall*, 2> falls{&fall, &twin};
  TileTick t;
  t.length_s = k_tick_s;
  CHECK_FALSE(water_live::tick_falls(areas, falls, t, SleepingEnd::seam_count));
  Vector<u32> none;
  CHECK_FALSE(water_live::landing_cells(ends.lower, -40.0, 0.0, 1.0, 0.0, k_width, none));
  CHECK(none.empty());
}
