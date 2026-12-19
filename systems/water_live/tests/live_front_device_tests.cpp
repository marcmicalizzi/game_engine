// The drawn front's own-cell step on the card (roadmap W250; live_front.h says what is measured and
// why): the dam break and the hollow as a live domain, a tick handed over a frame the way
// engine-view hands them over at 60 frames a second, the state read back after every frame and
// measured as the reference's is in live_front_tests.cpp, by the rule as built, by the fresh
// front's candidate and by its weight kept from frame to frame (W282) from the same states.
#include "live_front.h"
#include "water_live_test_device.h"

#include <domain/gfx/commands.h>
#include <domain/gfx/device.h>
#include <domain/gfx/render_graph.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <string>
#include <vector>

using namespace engine;
using namespace engine::live_front;

namespace {

using water_live_test::open_device;

// `ticks` frames of one tick each over `d` on the card, each frame's state read back and measured
// by every one of `measures`.
void run_card(gfx::Device& device, const water_live::DomainDesc& d, const Field& f, u32 ticks,
              const std::vector<Measure*>& measures) {
  std::string error;
  water_live::LiveWater live;
  REQUIRE_MESSAGE(live.create(device, d, water_live::LiveOptions{}, &error), error);
  gfx::RenderGraph graph(device);
  const usize cells = usize{f.nx} * f.ny;
  std::vector<f64> before(cells);
  std::vector<f64> after(cells);
  std::vector<f64> hu(cells);
  std::vector<f64> hv(cells);
  REQUIRE_MESSAGE(live.step().read_state(after, hu, hv, &error), error);
  before.swap(after);
  for (u32 t = 0; t < ticks; ++t) {
    live.owe_tick(t + 1);
    live.prepare();
    graph.reset();
    REQUIRE_MESSAGE(live.record(graph, nullptr, "water_live", t % 2, &error), error);
    REQUIRE_MESSAGE(graph.compile(&error), error);
    REQUIRE_MESSAGE(gfx::submit_immediate(
                        device, [&](gfx::CommandList c) { graph.execute(c); }, &error),
                    error);
    live.commit(t % 2);
    REQUIRE_MESSAGE(live.step().read_state(after, hu, hv, &error), error);
    for (Measure* m : measures)
      m->frame(f, before, after);
    before.swap(after);
  }
  live.finish();
  CHECK(live.stats().overruns == 0);
  CHECK(live.owed().dropped() == 0);
}

}  // namespace

TEST_CASE("water_live: a dam break's fresh cells and the drawn edge, on the card") {
  gfx::Device device;
  if (!open_device(device)) return;
  const water_live::DomainDesc d = dam_domain();
  const Field f = field_of(d);
  Measure m;
  Measure fresh;
  Measure kept;
  fresh.rule = Rule::fresh_front;
  kept.rule = Rule::kept;
  follow_dam(m, f);
  follow_dam(fresh, f);
  follow_dam(kept, f);
  run_card(device, d, f, 300, {&m, &fresh, &kept});
  m.report("dam break, card, as built");
  fresh.report("dam break, card, fresh front");
  kept.report("dam break, card, kept");
  CHECK(m.wettings > 0);
  CHECK(m.jumps > 0);
  CHECK(m.tracks[0].frames > 200);
  CHECK(m.tracks[0].last_at > m.tracks[0].first_at + 20.0);
  for (const Track& t : m.tracks)
    CHECK(t.retreats == 0u);  // as on the reference
  check_kept(m, fresh, kept);  // W282, as on the reference
}

TEST_CASE("water_live: a hollow's fresh cells and the drawn edge, on the card") {
  gfx::Device device;
  if (!open_device(device)) return;
  const HollowGround ground = hollow_ground();
  const water_live::DomainDesc d = hollow_domain(ground);
  const Field f = field_of(d);
  Measure m;
  Measure fresh;
  Measure kept;
  fresh.rule = Rule::fresh_front;
  kept.rule = Rule::kept;
  follow_hollow(m);
  follow_hollow(fresh);
  follow_hollow(kept);
  run_card(device, d, f, 1200, {&m, &fresh, &kept});
  m.report("hollow, card, as built");
  fresh.report("hollow, card, fresh front");
  kept.report("hollow, card, kept");
  CHECK(m.wettings > 0);
  CHECK(m.jumps > 0);
  CHECK(m.source_cells > 0);
  for (const Track& t : m.tracks)
    CHECK(t.retreats == 0u);  // as on the reference
  check_kept(m, fresh, kept);  // W282, as on the reference
}
