// The drawn front's own-cell step on the reference (roadmap W250; live_front.h says what is
// measured and why): the dam break and the hollow stepped a tick a frame by domain/water_state's
// solver, as the card steps them, each frame's freshly wet cells and the edge they move, drawn by
// the rule as built, by the fresh front's candidate and by the candidate's weight kept from frame
// to frame (W282) from the same states.
#include "live_front.h"

#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <vector>

using namespace engine;
using namespace engine::live_front;

namespace {

// `ticks` ticks of the reference over `d`, each frame measured by every one of `measures`.
void run_reference(const water_live::DomainDesc& d, const Field& f, u32 ticks,
                   std::vector<Measure*> measures) {
  water_state::Config config;
  config.nx = d.grid.nx;
  config.ny = d.grid.ny;
  config.cell_m = static_cast<f64>(d.grid.cell_m);
  config.edges = d.edges;
  water_state::Solver solver(config);
  const u32 cells = f.nx * f.ny;
  for (u32 i = 0; i < cells; ++i)
    solver.depth()[i] = static_cast<f64>(static_cast<f32>(d.depth_m[i]));
  std::vector<f64> manning;
  if (d.manning > 0.0) manning.resize(cells, d.manning);
  water_state::Inputs in;
  in.bed_m = {f.bed.data(), f.bed.size()};
  in.manning = {manning.data(), manning.size()};
  in.source_m_per_s = {d.source_m_per_s.data(), d.source_m_per_s.size()};
  std::vector<f64> before(solver.depth().begin(), solver.depth().end());
  std::vector<f64> after(cells);
  for (u32 t = 0; t < ticks; ++t) {
    REQUIRE(solver.advance(in, k_tick_s) != 0);
    std::copy(solver.depth().begin(), solver.depth().end(), after.begin());
    for (Measure* m : measures)
      m->frame(f, before, after);
    before.swap(after);
  }
}

}  // namespace

TEST_CASE("water_live: a dam break's fresh cells and the drawn edge, on the reference") {
  const water_live::DomainDesc d = dam_domain();
  const Field f = field_of(d);
  Measure built;
  Measure fresh;
  Measure kept;
  fresh.rule = Rule::fresh_front;
  kept.rule = Rule::kept;
  follow_dam(built, f);
  follow_dam(fresh, f);
  follow_dam(kept, f);
  run_reference(d, f, 300, {&built, &fresh, &kept});  // the line's five seconds
  built.report("dam break, reference, as built");
  fresh.report("dam break, reference, fresh front");
  kept.report("dam break, reference, kept");
  // The front crossed dry floor every way it was measured: cells wetted, each beside the water it
  // came from, and the followed line's edge ran on from the dam.
  CHECK(built.wettings > 0);
  CHECK(built.jumps > 0);
  CHECK(built.tracks[0].frames > 200);
  CHECK(built.tracks[0].last_at > built.tracks[0].first_at + 20.0);
  // As built, no contour of the break's line ever moves back towards the dam (2026-12-03); the
  // candidate does not either here: the hollow's case below tells the two apart.
  for (const Track& t : built.tracks)
    CHECK(t.retreats == 0u);
  // W282 (2026-12-16): the weight kept from frame to frame, held to the row's acceptance.
  check_kept(built, fresh, kept);
}

TEST_CASE("water_live: a hollow's fresh cells and the drawn edge, on the reference") {
  const HollowGround ground = hollow_ground();
  const water_live::DomainDesc d = hollow_domain(ground);
  const Field f = field_of(d);
  Measure built;
  Measure fresh;
  Measure kept;
  fresh.rule = Rule::fresh_front;
  kept.rule = Rule::kept;
  follow_hollow(built);
  follow_hollow(fresh);
  follow_hollow(kept);
  run_reference(d, f, 1200, {&built, &fresh, &kept});  // twenty seconds: the hollow fills, spills
  built.report("hollow, reference, as built");
  fresh.report("hollow, reference, fresh front");
  kept.report("hollow, reference, kept");
  CHECK(built.wettings > 0);
  CHECK(built.jumps > 0);
  CHECK(built.source_cells > 0);
  // What the candidate was dropped for (2026-12-03): as built no contour of the hollow's line moves
  // back, and with the candidate its drawn edge does (6 frames on the reference).
  for (const Track& t : built.tracks)
    CHECK(t.retreats == 0u);
  CHECK(fresh.tracks[0].retreats > 0u);
  // W282: where the candidate moved back, the kept weight is held not to.
  check_kept(built, fresh, kept);
}
