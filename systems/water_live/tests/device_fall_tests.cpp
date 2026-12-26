// A fall's ring on the card (roadmap W255; docs/subsystems/water_live.md, "The ring on the card"),
// held to water_state::FallLink between two reference grids: the live-falls grounding's tall fall,
// 1 m^3/s over a 3 m lip dropping 10 m into 1.5 m of water.
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/render_graph.h>
#include <domain/water_state/fall_link.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/device_fall.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace engine;
using water_live::DeviceFall;
using water_live::DeviceFallDesc;
using water_live::DeviceStep;
using water_live::FallPlace;
using water_live::FallReading;
using water_live::FallRecorder;
using water_live::Ops;
using water_live::StepOptions;
using water_live_test::open_device;
using water_state::Config;
using water_state::Edge;
using water_state::EdgeRun;
using water_state::FallLink;
using water_state::Foot;
using water_state::FootToe;
using water_state::FootWall;
using water_state::Inputs;
using water_state::Landing;
using water_state::Solver;

namespace {

constexpr f64 k_ulp_f32 = 1.0 / 16777216.0;  // 2^-24
constexpr f32 k_length = 1.0f / 60.0f;       // the tick as the card has it; the reference takes it
constexpr u32 k_across = 12;
constexpr u32 k_reach = 32;
constexpr u32 k_pool = 24;
constexpr u32 k_foot_x = 11;
constexpr f64 k_q = 1.0;
constexpr f64 k_width = 3.0;
constexpr f64 k_drop = 10.0;
// A stable step of the pool is some 14 ms and the reach's longer: two or three a tick.
constexpr u32 k_slots = 6;

// One end: a level grid and its inputs, in the reference's form.
struct End {
  Config config;
  std::vector<f64> bed, manning, h, hu, hv;
  std::array<f64, water_state::k_edge_count> discharge{}, level{};
};

End end_of(u32 nx, f64 depth, f64 q) {
  End e;
  e.config.nx = nx;
  e.config.ny = k_across;
  e.config.cell_m = 0.25;
  const usize cells = usize{nx} * k_across;
  e.bed.assign(cells, 0.0);
  e.manning.assign(cells, 0.03);
  e.h.assign(cells, depth);
  e.hu.assign(cells, q);
  e.hv.assign(cells, 0.0);
  return e;
}

// The reach falls to its critical outlet from an even 0.35 m, so its lip's sum changes from the
// first tick: a ring that lands a wrong tick's water is not the reference's.
End reach() {
  End e = end_of(k_reach, 0.35, k_q / k_width);
  e.config.edges.west = Edge::flux;
  e.config.edges.east = Edge::critical;
  e.discharge[0] = k_q;
  return e;
}

End pool() {
  End e = end_of(k_pool, 1.5, 0.0);
  e.config.edges.east = Edge::stage;
  e.level[1] = 1.5;
  return e;
}

void load(DeviceStep& step, gfx::Device& device, const End& e, Ops ops, bool feet) {
  std::string error;
  StepOptions options;
  options.ops = ops;
  REQUIRE_MESSAGE(step.create(device, e.config, options, &error), error);
  if (feet) {
    REQUIRE_MESSAGE(step.accept_feet(&error), error);
  }
  REQUIRE_MESSAGE(step.set_bed(e.bed, 0.0, &error), error);
  REQUIRE_MESSAGE(step.set_manning(e.manning, &error), error);
  REQUIRE_MESSAGE(step.set_edges(e.discharge, e.level, 0.0, &error), error);
  REQUIRE_MESSAGE(step.write_state(e.h, e.hu, e.hv, &error), error);
}

std::vector<u32> foot_cells() {
  std::vector<u32> cells;
  for (u32 y = 0; y < k_across; ++y)
    cells.push_back(y * k_pool + k_foot_x);
  return cells;
}

DeviceFallDesc fall_of(DeviceStep& upper, DeviceStep& lower, const std::vector<u32>& cells) {
  DeviceFallDesc d;
  d.id = 1;
  d.upper = &upper;
  d.side = 1;
  d.lower = &lower;
  d.cells = cells;
  d.delay_s = water_state::free_fall_delay_s(k_drop, d.gravity);
  d.entries = water_state::fall_ring_ticks(d.delay_s, 1.0);
  d.width_m = k_width;
  d.solved_m3s = k_q;
  d.direction_x = 1.0;
  return d;
}

// A floor with no friction and a free edge past the foot, 5 cm of water on it.
End floor_end() {
  End e = end_of(k_pool, 0.05, 0.0);
  std::fill(e.manning.begin(), e.manning.end(), 0.0);
  e.config.edges.east = Edge::critical;
  return e;
}

// The card's two grids and ring beside the reference's, driven by one schedule of who is awake.
struct Pair {
  gfx::Device& device;
  End up = reach();
  End down;
  std::vector<f64> own;  // the lower grid's own source, m/s, as the card has it; empty: none
  std::vector<u32> cells = foot_cells();
  DeviceStep upper, lower;
  DeviceFall fall;
  FallRecorder recorder;
  std::unique_ptr<Solver> upper_ref, lower_ref;
  std::unique_ptr<FallLink> link;
  std::vector<f64> mass, push_x, push_y;
  bool running = false;
  f64 resting = 0.0;
  f64 asleep = 0.0;
  FootWall wall;     // the toe's branch (W377), the jet alone unless asked for
  Vector<u32> back;  // the cell behind each foot cell
  std::vector<f64> behind;
  u32 toe_passes = 0;  // the toe's passes recorded so far

  Pair(gfx::Device& on, Ops ops, End below = pool(), std::span<const f64> source = {},
       FootToe toe = FootToe::jet)
      : device(on), down(std::move(below)), wall{toe, k_drop, k_width, 9.81} {
    load(upper, device, up, ops, false);
    load(lower, device, down, ops, true);
    std::string error;
    if (!source.empty()) {
      for (const f64 rate : source)
        own.push_back(static_cast<f64>(static_cast<f32>(rate)));
      REQUIRE_MESSAGE(lower.set_source(own, 1, false, &error), error);
      REQUIRE(lower.accepts_feet());
    }
    DeviceFallDesc d = fall_of(upper, lower, cells);
    d.toe = toe;
    d.wall_m = k_drop;  // each grid's bed is its own zero, so the wall is the drop's figure
    REQUIRE_MESSAGE(fall.create(device, d, &error), error);
    REQUIRE(water_state::foot_back_cells(cells, k_pool, k_across, 1.0, 0.0, back));
    behind.assign(cells.size(), 0.0);
    link = std::make_unique<FallLink>(d.delay_s, d.entries, water_state::FallLip{k_width, 9.81});
    const auto solver = [](const End& e) {
      auto s = std::make_unique<Solver>(e.config);
      std::copy(e.h.begin(), e.h.end(), s->depth().begin());
      std::copy(e.hu.begin(), e.hu.end(), s->momentum_x().begin());
      std::copy(e.hv.begin(), e.hv.end(), s->momentum_y().begin());
      return s;
    };
    upper_ref = solver(up);
    lower_ref = solver(down);
    mass.assign(down.h.size(), 0.0);
    push_x.assign(down.h.size(), 0.0);
    push_y.assign(down.h.size(), 0.0);
  }

  static Inputs inputs(const End& e) {
    Inputs in;
    in.bed_m = e.bed;
    in.manning = e.manning;
    in.edge_discharge_m3_per_s = e.discharge;
    in.edge_level_m = e.level;
    return in;
  }

  void tick_reference(bool lip, bool foot) {
    const f64 t = static_cast<f64>(k_length);
    if (!running) {
      if (!lip && !foot) return;
      link->fill(k_q);
      running = true;
    }
    const Landing landing = link->land(t);
    std::fill(mass.begin(), mass.end(), 0.0);
    std::fill(push_x.begin(), push_x.end(), 0.0);
    std::fill(push_y.begin(), push_y.end(), 0.0);
    if (foot) {
      Foot at;
      at.id = 1;
      at.cells = cells;
      at.volume_m3 = landing.volume_m3;
      at.momentum_m4_per_s = landing.momentum_m4_per_s;
      at.direction_x = 1.0;
      const std::span<const Foot> feet(&at, 1);
      REQUIRE(water_state::add_foot_sources(feet, t, 0.0625, mass));
      REQUIRE(water_state::add_foot_momentum(feet, t, 0.0625, push_x, push_y));
      const std::span<const f64> depth = std::as_const(*lower_ref).depth();
      for (u32 k = 0; k < back.size(); ++k)
        behind[k] = water_state::foot_behind_m(down.bed[cells[k]], depth[cells[k]],
                                               down.bed[back[k]], depth[back[k]]);
      REQUIRE(water_state::add_foot_toe(at, wall, behind, t, 0.0625, push_x, push_y));
    } else {
      asleep += landing.volume_m3;
    }
    if (!lip && !foot) {
      resting += t;
      if (resting >= link->delay_s()) {
        link->drop();
        running = false;
        resting = 0.0;
        return;
      }
    } else {
      resting = 0.0;
    }
    f64 out = k_q * t;
    if (lip) {
      const f64 before = upper_ref->ledger().edge_out_m3[1];
      upper_ref->advance(inputs(up), t);
      out = upper_ref->ledger().edge_out_m3[1] - before;
    }
    if (foot) {
      Inputs in = inputs(down);
      in.source_m_per_s = own;
      in.landing_m_per_s = mass;
      in.momentum_source_x_m2_per_s2 = push_x;
      in.momentum_source_y_m2_per_s2 = push_y;
      lower_ref->advance(in, t);
    }
    link->push(out, t);
  }

  void run(u32 ticks, bool lip, bool foot) {
    for (u32 k = 0; k < ticks; ++k)
      tick_reference(lip, foot);
    // Four ticks a graph, as a frame that owes several records them.
    for (u32 k = 0; k < ticks; k += 4) {
      const std::vector<f32> lengths(std::min(4u, ticks - k), k_length);
      gfx::RenderGraph graph(device);
      const std::array<FallPlace, 2> places{FallPlace{&upper, lip}, FallPlace{&lower, foot}};
      const std::array<DeviceFall*, 1> falls{&fall};
      const bool carried = fall.running();
      REQUIRE(recorder.record(graph, places, falls, lengths, k_slots));
      if (!lip && !foot && !carried) continue;  // the link rests: nothing was recorded
      std::string error;
      REQUIRE_MESSAGE(graph.compile(&error), error);
      REQUIRE_MESSAGE(gfx::submit_immediate(
                          device, [&](gfx::CommandList c) { graph.execute(c); }, &error),
                      error);
      for (u32 p = 0; p < graph.pass_count(); ++p)
        if (std::string_view(graph.pass_name(p)) == "water.fall.toe") ++toe_passes;
    }
  }

  // The water both grids and the ring ever held or were given: what a rounding is a share of.
  f64 involved() const {
    f64 sum = 0.0;
    for (const f64 h : up.h)
      sum += h * 0.0625;
    for (const f64 h : down.h)
      sum += h * 0.0625;
    const auto& l = link->ledger();
    return sum + upper_ref->ledger().edge_out_m3[1] + l.in_m3 + l.filled_m3 +
           std::fabs(lower_ref->ledger().edge_out_m3[1]);
  }

  // The ring, both grids' sums and their depths, card against reference: S x 2^-23 of the water
  // involved, as every device case of the step holds its volumes, S the two grids' steps together
  // and the ring's passes (three roundings each or fewer) counted as one step a tick.
  void compare(u32 ticks) {
    std::string error;
    FallReading r;
    REQUIRE_MESSAGE(fall.read(r, &error), error);
    water_live::Ledger a, b;
    REQUIRE_MESSAGE(upper.read_ledger(a, &error), error);
    REQUIRE_MESSAGE(lower.read_ledger(b, &error), error);
    const auto& l = link->ledger();
    const f64 steps = static_cast<f64>(a.steps + b.steps + ticks);
    const f64 bound = steps * 2.0 * k_ulp_f32 * involved();
    MESSAGE("steps " << a.steps << " + " << b.steps << "; ring in " << r.in_m3 << " (" << l.in_m3
                     << "), out " << r.out_m3 << " (" << l.out_m3 << "), store " << r.store_m3
                     << " (" << link->store_m3() << "); bound " << bound);
    CHECK(!(a.remaining_s > 0.0 && std::isfinite(a.remaining_s)));  // k_slots covered every tick
    CHECK(!(b.remaining_s > 0.0 && std::isfinite(b.remaining_s)));
    CHECK(std::fabs(r.in_m3 - l.in_m3) <= bound);
    CHECK(std::fabs(r.out_m3 - l.out_m3) <= bound);
    CHECK(std::fabs(r.filled_m3 - l.filled_m3) <= bound);
    CHECK(std::fabs(r.dropped_m3 - l.dropped_m3) <= bound);
    CHECK(std::fabs(r.backflow_m3 - l.backflow_m3) <= bound);
    CHECK(std::fabs(r.store_m3 - link->store_m3()) <= bound);
    CHECK(std::fabs(r.landed_asleep_m3 - asleep) <= bound);
    // The momentum is a volume at a brink speed, under 3 m/s here.
    CHECK(std::fabs(r.store_momentum_m4_per_s - link->store_momentum_m4_per_s()) <= 3.0 * bound);
    // The card's own account, in single precision's half: nothing made, nothing lost.
    CHECK(std::fabs(r.in_m3 + r.filled_m3 - r.out_m3 - r.dropped_m3 - r.store_m3 - r.roundoff_m3) <=
          0.5 * bound);
    CHECK(std::fabs(a.open_edge_m3[1] - upper_ref->ledger().edge_out_m3[1]) <= bound);
    CHECK(std::fabs(b.source_m3 - lower_ref->ledger().source_m3) <= bound);
    if (own.empty()) CHECK(std::fabs(b.source_m3 - (r.out_m3 - r.landed_asleep_m3)) <= bound);
    CHECK(std::fabs(b.open_edge_m3[1] - lower_ref->ledger().edge_out_m3[1]) <= bound);
    grid(upper, *upper_ref, "reach", steps);
    grid(lower, *lower_ref, "pool", steps);
  }
  static void grid(DeviceStep& step, Solver& reference, const char* name, f64 steps) {
    std::string error;
    const usize cells = step.cell_count();
    std::vector<f64> h(cells), hu(cells), hv(cells);
    REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
    f64 dh = 0.0, nh = 0.0, du = 0.0, nu = 0.0;
    for (usize i = 0; i < cells; ++i) {
      dh += std::fabs(h[i] - reference.depth()[i]);
      nh += std::fabs(reference.depth()[i]);
      du += std::fabs(hu[i] - reference.momentum_x()[i]);
      nu += std::fabs(reference.momentum_x()[i]);
    }
    MESSAGE(std::string(name) << ": L1 h " << dh / nh << ", hu (reported) " << du / nu);
    CHECK(dh / nh <= steps * 2.0 * k_ulp_f32);
  }
};

}  // namespace

TEST_CASE("water_live: fall ring: the card's link between two live grids is the reference's") {
  // 240 ticks, 4 s of state time: the wake's fill lands over the first 86, and after them the
  // lip's own changing sums, each a delay after it left. The momentum is seen in the pool: its
  // water under the foot runs away from the lip, as the reference's does.
  gfx::Device device;
  if (!open_device(device)) return;
  for (const Ops ops : {Ops::native, Ops::fixed}) {
    CAPTURE(static_cast<u32>(ops));
    Pair pair(device, ops);
    pair.run(240, true, true);
    pair.compare(240);
    std::string error;
    const usize cells = pair.lower.cell_count();
    std::vector<f64> h(cells), hu(cells), hv(cells);
    REQUIRE(pair.lower.read_state(h, hu, hv, &error));
    CHECK(hu[usize{6} * k_pool + k_foot_x] > 0.0);
    CHECK(pair.lower_ref->momentum_x()[usize{6} * k_pool + k_foot_x] > 0.0);
  }
}

TEST_CASE("water_live: fall ring: the toe's branch on the card is the reference's") {
  // W377 (water_state.md, "The toe's branch"), both of its forms, the lip asleep so that the fall
  // carries the solved discharge from its first tick. Over a floor the run-out is a fast one, and
  // the ring, both grids' sums and their depths are held to the reference's as every case here is;
  // the momentum past the foot is held beside them, since it is what the branch is for. The card's
  // push is the reference's to about 1e-6 of itself (its powers, water_fall_toe.slang), which is
  // what nine steps are allowed, and there are hundreds.
  gfx::Device device;
  if (!open_device(device)) return;
  const usize past = usize{6} * k_pool + 17;  // halfway from the foot to the free edge
  const auto momentum = [](DeviceStep& step) {
    std::string error;
    std::vector<f64> h(step.cell_count()), hu(step.cell_count()), hv(step.cell_count());
    REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
    return std::pair<std::vector<f64>, std::vector<f64>>(std::move(h), std::move(hu));
  };
  // By hand (live_fall_tests.cpp) 1.5, 7.81 and 11.87 m/s, so each value is told from the others.
  f64 slow = 0.0;
  f64 by_toe = 0.0;
  for (const FootToe toe : {FootToe::jet, FootToe::toe, FootToe::pool}) {
    CAPTURE(static_cast<u32>(toe));
    Pair pair(device, Ops::fixed, floor_end(), {}, toe);
    pair.run(240, false, true);
    pair.compare(240);
    const auto [h, hu] = momentum(pair.lower);
    REQUIRE(h[past] > 0.0);
    const f64 speed = hu[past] / h[past];
    const f64 wanted = pair.lower_ref->momentum_x()[past] / pair.lower_ref->depth()[past];
    MESSAGE("past the foot " << speed << " m/s, the reference " << wanted);
    // Chosen, not derived: a thousandth of the speed, about nine times what compare() allows the
    // depths' sum over these steps. One cell's quotient has no bound of its own from the sums'.
    CHECK(std::fabs(speed - wanted) <= 1e-3 * wanted);
    // The default records no pass of its own; the others one a tick, the foot being awake.
    CHECK(pair.toe_passes == (toe == FootToe::jet ? 0u : 240u));
    if (toe == FootToe::jet) slow = speed;
    if (toe == FootToe::toe) {
      CHECK(speed > 2.0 * slow);
      by_toe = speed;
    }
    if (toe == FootToe::pool) CHECK(speed > 1.3 * by_toe);
  }
  // Over the deep pool the step gives the whole push, so the branch leaves the same bytes.
  Pair jet(device, Ops::fixed);
  Pair deep(device, Ops::fixed, pool(), {}, FootToe::toe);
  jet.run(120, true, true);
  deep.run(120, true, true);
  deep.compare(120);
  CHECK(momentum(jet.lower) == momentum(deep.lower));
}

TEST_CASE("water_live: fall ring: each of the four ends on the card is the reference's") {
  // One pair through every state in turn: the lip awake over a sleeping foot (what lands is
  // counted), both awake, the foot alone (the solved discharge pushed), and neither, until the ring
  // has drained and the link rests; then a wake, which fills it again, and a save.
  gfx::Device device;
  if (!open_device(device)) return;
  Pair pair(device, Ops::native);
  pair.run(60, true, false);
  pair.compare(60);
  pair.run(100, true, true);
  pair.compare(160);
  pair.run(100, false, true);
  pair.compare(260);
  CHECK(pair.fall.running());
  pair.run(96, false, false);  // the delay is 86 ticks
  CHECK_FALSE(pair.fall.running());
  CHECK_FALSE(pair.running);
  pair.compare(356);
  pair.run(20, false, true);
  CHECK(pair.fall.running());
  pair.compare(376);
  std::string error;
  REQUIRE_MESSAGE(pair.fall.save(&error), error);
  pair.link->drop();
  pair.running = false;
  CHECK_FALSE(pair.fall.running());
  pair.compare(376);
  FallReading r;
  REQUIRE(pair.fall.read(r, &error));
  CHECK(r.store_m3 == 0.0);
}

TEST_CASE("water_live: fall ring: a pool's own source and the landing are two terms") {
  // The landing is a term of its own after the pool's source, on the card and in the reference. A
  // rain over the pool with a sink under the foot, two seconds, held as the other cases are. Then
  // the one place where the order is worth water: a film 1 mm deep with a sink of 1 m/s under a
  // landing of 1.33 m/s. The sink finds the film alone, so the first tick's source is the landing
  // less the film, 0.0159 m^3; one sum of the two would be 0.0042, 0.012 m^3 away, thousands of
  // times the bound (two steps of the water involved). The ledgers are held there and the depths
  // only by the first part: a jet over a drained film is not a flow whose rounding the step's cases
  // have measured.
  gfx::Device device;
  if (!open_device(device)) return;
  std::vector<f64> rain(usize{k_pool} * k_across, 1e-3);
  for (const u32 c : foot_cells())
    rain[c] = -0.02;
  Pair wet(device, Ops::native, pool(), rain);
  wet.run(120, true, true);
  wet.compare(120);

  std::vector<f64> drain(usize{k_pool} * k_across, 0.0);
  for (const u32 c : foot_cells())
    drain[c] = -1.0;
  Pair film(device, Ops::native, end_of(k_pool, 1e-3, 0.0), drain);
  film.run(1, true, true);
  std::string error;
  water_live::Ledger b;
  REQUIRE_MESSAGE(film.lower.read_ledger(b, &error), error);
  const f64 reference = film.lower_ref->ledger().source_m3;
  const f64 bound = 2.0 * 2.0 * k_ulp_f32 * film.involved();
  MESSAGE("the film's source " << b.source_m3 << " (" << reference << "), bound " << bound);
  CHECK(std::fabs(reference - 0.0159) < 1e-4);
  CHECK(std::fabs(b.source_m3 - reference) <= bound);
}

TEST_CASE("water_live: fall ring: a pool that accepts feet and has none steps the same values") {
  // The feet's planes are zero between ticks, and adding them is adding zero: the pool with them
  // and the pool without hold the same values after 2 s (a zero's sign may differ, which == does
  // not see and no later step does). A grid that never calls accept_feet runs the shader's old
  // path; its hashes are the step's own cases'.
  gfx::Device device;
  if (!open_device(device)) return;
  End e = pool();
  for (u32 y = 0; y < k_across; ++y)
    e.h[usize{y} * k_pool + 3] = 1.8;
  std::string error;
  std::vector<f64> h[2], hu[2], hv[2];
  for (u32 k = 0; k < 2; ++k) {
    DeviceStep step;
    load(step, device, e, Ops::native, k == 1);
    CHECK(step.accepts_feet() == (k == 1));
    REQUIRE_MESSAGE(step.advance(2.0, &error) > 0u, error);
    h[k].resize(step.cell_count());
    hu[k].resize(step.cell_count());
    hv[k].resize(step.cell_count());
    REQUIRE_MESSAGE(step.read_state(h[k], hu[k], hv[k], &error), error);
  }
  CHECK(h[0] == h[1]);
  CHECK(hu[0] == hu[1]);
  CHECK(hv[0] == hv[1]);
}

TEST_CASE("water_live: fall ring: what the card cannot join is refused with a sentence") {
  gfx::Device device;
  if (!open_device(device)) return;
  const std::vector<u32> cells = foot_cells();
  DeviceStep upper, lower, dry;
  load(upper, device, reach(), Ops::native, false);
  load(lower, device, pool(), Ops::native, true);
  load(dry, device, pool(), Ops::native, false);
  const auto refused = [&](const DeviceFallDesc& d) {
    DeviceFall fall;
    std::string why;
    return !fall.create(device, d, &why) && !why.empty() && !fall.valid();
  };
  std::string error;
  DeviceFall fall;
  REQUIRE_MESSAGE(fall.create(device, fall_of(upper, lower, cells), &error), error);
  CHECK(refused(fall_of(upper, dry, cells)));  // accepts no feet
  CHECK(refused(fall_of(upper, upper, cells)));
  DeviceFallDesc d = fall_of(upper, lower, cells);
  d.side = 3;  // a wall
  CHECK(refused(d));
  d = fall_of(upper, lower, cells);
  d.direction_y = 1.0;
  CHECK(refused(d));
  d = fall_of(upper, lower, cells);
  d.delay_s = 0.0;
  CHECK(refused(d));
  d = fall_of(upper, lower, cells);
  d.toe = FootToe::toe;  // with no wall
  CHECK(refused(d));
  const std::vector<u32> outside{k_pool * k_across};
  CHECK(refused(fall_of(upper, lower, outside)));
  // A side of two runs that let water out has one sum on the card, and is no lip; one such run
  // between walls is.
  End split = reach();
  const std::vector<EdgeRun> two{EdgeRun{Edge::critical, 6}, EdgeRun{Edge::outflow, 6}};
  split.config.edge_runs[1] = two;
  DeviceStep both;
  load(both, device, split, Ops::native, false);
  CHECK(refused(fall_of(both, lower, cells)));
  const std::vector<EdgeRun> one{EdgeRun{Edge::closed, 3}, EdgeRun{Edge::critical, 6},
                                 EdgeRun{Edge::closed, 3}};
  split.config.edge_runs[1] = one;
  DeviceStep notch;
  load(notch, device, split, Ops::native, false);
  DeviceFall narrow;
  CHECK_MESSAGE(narrow.create(device, fall_of(notch, lower, cells), &error), error);
  // The feet's planes are made before a source is written.
  const std::vector<f64> source(dry.cell_count(), 0.0);
  REQUIRE(dry.set_source(source, 1, false, &error));
  CHECK_FALSE(dry.accept_feet(&error));
  // A grid that is not among a recording's places, and two falls of one id: nothing recorded.
  FallRecorder recorder;
  gfx::RenderGraph graph(device);
  const std::array<FallPlace, 1> half{FallPlace{&upper, true}};
  const std::array<DeviceFall*, 1> falls{&fall};
  const std::array<f32, 1> tick{k_length};
  CHECK_FALSE(recorder.record(graph, half, falls, tick, k_slots));
  DeviceFall twin;
  REQUIRE(twin.create(device, fall_of(upper, lower, cells), &error));
  const std::array<FallPlace, 2> places{FallPlace{&upper, true}, FallPlace{&lower, true}};
  const std::array<DeviceFall*, 2> twins{&fall, &twin};
  CHECK_FALSE(recorder.record(graph, places, twins, tick, k_slots));
}

TEST_CASE("water_live: fall ring: a tick's GPU time with one link and with none, reported") {
  // Measured by turns so that the card's clock is the same for both: the two grids' tick alone, and
  // with the ring between them. Reported, not held: the time belongs to the machine.
  gfx::Device device;
  if (!open_device(device)) return;
  Pair pair(device, Ops::native);
  gfx::GpuTimer timer;
  std::string error;
  REQUIRE_MESSAGE(timer.create(device, 1, 8, &error), error);
  if (!timer.supported()) return;
  const std::array<FallPlace, 2> places{FallPlace{&pair.upper, true}, FallPlace{&pair.lower, true}};
  const std::array<DeviceFall*, 1> falls{&pair.fall};
  const std::array<f32, 1> tick{k_length};
  std::vector<f64> with, without;
  for (u32 k = 0; k < 401; ++k) {
    gfx::RenderGraph graph(device);
    const bool linked = k % 2 == 1;
    REQUIRE(pair.recorder.record(
        graph, places,
        linked ? std::span<DeviceFall* const>(falls) : std::span<DeviceFall* const>{}, tick,
        k_slots, water_state::SleepingEnd::seam_count, &timer));
    REQUIRE_MESSAGE(graph.compile(&error), error);
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device,
                        [&](gfx::CommandList c) {
                          timer.begin_frame(c, 0);
                          // What this read is the submission before, the other kind.
                          for (const gfx::GpuTimer::Zone& z : timer.results())
                            if (k > 1 && std::strcmp(z.name, "water.falls") == 0)
                              (linked ? without : with).push_back(z.ms);
                          graph.execute(c);
                          timer.end_frame(c);
                        },
                        &error),
                    error);
  }
  REQUIRE(!with.empty());
  REQUIRE(!without.empty());
  std::sort(with.begin(), with.end());
  std::sort(without.begin(), without.end());
  MESSAGE("a tick of two grids, " << k_slots << " slots each: " << without[without.size() / 2]
                                  << " ms; with one link " << with[with.size() / 2]
                                  << " ms (medians of " << with.size() << ")");
}
