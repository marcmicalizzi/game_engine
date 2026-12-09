// A mixed area's start through `LiveWater` (roadmap W312; docs/subsystems/water_live.md, "A mixed
// area"): W252's device case drives `DeviceStep` itself, so nothing held that `LiveWater::create`
// writes a domain's start momentum and its edges' values, or that `restart` puts the moving start
// back. Here the generated stream's domain goes through `LiveWater`: the state it writes is the
// start's to float, the flux edge passes its discharge, and a restart after stepping gives the same
// start, momentum included, with the ledger emptied and the edges kept.

#include "mixed_stream.h"
#include "water_live_test_device.h"

#include <domain/gfx/device.h>
#include <systems/water_live/live_water.h>
#include <systems/water_live/mixed_area.h>
#include <systems/water_live/water_live.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

using namespace engine;
using water_live_test::MixedStream;

TEST_CASE("water_live: LiveWater starts and restarts a mixed reach with its momentum and edges") {
  gfx::Device device;
  if (!water_live_test::open_device(device)) return;
  const MixedStream s = water_live_test::make_mixed_stream();
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  const scene::LiveWater area = water_live_test::mixed_stream_area();
  Vector<water_live::MixedReach> reaches;
  water_live::mixed_reaches(area, waters.channels, reaches);
  water_live::DomainDesc domain;
  std::string error;
  REQUIRE_MESSAGE(
      water_live::mixed_domain(area, reaches, 0, waters, ground, domain, nullptr, &error), error);
  REQUIRE(domain.edges.west == water_state::Edge::flux);
  REQUIRE(domain.edges.east == water_state::Edge::critical);
  const u32 cells = domain.grid.nx * domain.grid.ny;
  REQUIRE(domain.hu_m2s.size() == cells);

  water_live::LiveWater live;
  REQUIRE_MESSAGE(live.create(device, domain, water_live::LiveOptions{}, &error), error);
  water_live::DeviceStep& step = live.step();
  std::vector<f64> h(cells), hu(cells), hv(cells);
  // The start as the card holds it: the domain's depth and momentum, each rounded to float once.
  const auto is_start = [&](const char* when) {
    REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
    u32 off = 0, moving = 0;
    for (u32 i = 0; i < cells; ++i) {
      if (h[i] != static_cast<f64>(static_cast<f32>(domain.depth_m[i])) ||
          hu[i] != static_cast<f64>(static_cast<f32>(domain.hu_m2s[i])) ||
          hv[i] != static_cast<f64>(static_cast<f32>(domain.hv_m2s[i])))
        ++off;
      if (hu[i] != 0.0) ++moving;
    }
    MESSAGE(std::string(when) << ": " << off << " cells off the start, " << moving << " moving");
    CHECK(off == 0u);
    CHECK(moving > 0u);  // the stream's start runs along its reach, not at rest
  };
  is_start("after create");

  // The edges' values reached the step: over 2 s the flux edge takes in its discharge (a flux edge
  // given none would take nothing), to the card's rounding, as W252's case holds it.
  constexpr f64 k_span_s = 2.0;
  const auto flux_edge_passes = [&](const char* when) {
    water_live::Ledger before;
    REQUIRE(step.read_ledger(before, &error));
    REQUIRE(step.advance(k_span_s, &error) > 0u);
    water_live::Ledger after;
    REQUIRE(step.read_ledger(after, &error));
    const f64 steps = static_cast<f64>(after.steps - before.steps);
    const f64 in = -(after.open_edge_m3[water_live::k_edge_west] -
                     before.open_edge_m3[water_live::k_edge_west]);
    const f64 owed = MixedStream::k_discharge * k_span_s;
    MESSAGE(std::string(when) << ": the flux edge took in " << in << " m3 against " << owed
                              << " over " << steps << " steps");
    CHECK(std::fabs(in - owed) <= steps * 0x1p-23 * owed);
  };
  flux_edge_passes("from the start");

  // Stepped on, the water is no longer the start; a restart puts the start back, momentum and all,
  // empties the ledger and keeps the edges.
  REQUIRE(step.advance(10.0, &error) > 0u);
  REQUIRE_MESSAGE(step.read_state(h, hu, hv, &error), error);
  u32 moved = 0;
  for (u32 i = 0; i < cells; ++i)
    if (h[i] != static_cast<f64>(static_cast<f32>(domain.depth_m[i]))) ++moved;
  CHECK(moved > 0u);
  REQUIRE_MESSAGE(live.restart(&error), error);
  CHECK(live.stats().restarts == 1u);
  is_start("after restart");
  water_live::Ledger emptied;
  REQUIRE(step.read_ledger(emptied, &error));
  CHECK(emptied.steps == 0u);
  for (u32 e = 0; e < water_state::k_edge_count; ++e)
    CHECK(emptied.open_edge_m3[e] == 0.0);
  flux_edge_passes("after restart");
}
