// A mixed area (roadmap W252; docs/subsystems/water_live.md, "A mixed area"): the reach found from
// the stream's own stations, the domain cut at its ends, the edges by the stations' Froude
// numbers, and the stations' answer laid on the cells. No device.

#include "mixed_stream.h"

#include <systems/water_live/mixed_area.h>

#include <doctest/doctest.h>

#include <cmath>
#include <string>

using namespace engine;
using water_live::DomainDesc;
using water_live::MixedReach;
using water_live::MixedStart;
using water_live_test::MixedStream;

namespace {

struct Made {
  bool ok = false;
  std::string error;
  DomainDesc domain;
  MixedReach reach;
  MixedStart start;
};

Made make(const MixedStream& s, const scene::LiveWater& area, bool with_pool = true) {
  water_live::DomainWaters waters;
  waters.channels = {&s.channel, 1};
  if (with_pool) waters.bodies = {&s.pool, 1};
  waters.drawn = water_live::BakedDrawn{&water_live_test::mixed_stream_drawn, &s};
  const water_live::DomainGround ground{&water_live_test::mixed_stream_ground, &s};
  Made m;
  m.ok = water_live::mixed_domain(area, waters, ground, m.domain, &m.reach, &m.start, &m.error);
  return m;
}

}  // namespace

TEST_CASE("water_live: a mixed area's reach is the stream's live stations, cut at its ends") {
  const MixedStream s = water_live_test::make_mixed_stream();
  const Made m = make(s, water_live_test::mixed_stream_area());
  REQUIRE_MESSAGE(m.ok, m.error);
  // The run of pool-riffle stations, its last the brink; the step-pool reach below left baked.
  CHECK(m.reach.first == 0u);
  CHECK(s.channel.points[m.reach.last].x == MixedStream::k_run);
  CHECK(m.reach.steep_below);
  CHECK_FALSE(m.reach.steep_above);
  CHECK(m.reach.axis == 0u);
  CHECK(m.reach.forward);
  // The domain is the area cut at the run's two ends: 100 m of 0.25 m cells, its width the area's.
  CHECK(m.domain.grid.nx == 400u);
  CHECK(m.domain.grid.ny == 34u);
  CHECK(m.domain.grid.origin.x == 0.0);
  // Decision 4: a flux edge of the head station's discharge upstream, a critical edge onto the
  // steep reach, outflow-only banks.
  CHECK(m.domain.edges.west == water_state::Edge::flux);
  CHECK(m.domain.edges.east == water_state::Edge::critical);
  CHECK(m.domain.edges.south == water_state::Edge::outflow);
  CHECK(m.domain.edges.north == water_state::Edge::outflow);
  CHECK(m.domain.edge_discharge_m3s[water_live::k_edge_west] ==
        doctest::Approx(MixedStream::k_discharge).epsilon(1e-7));
  CHECK(m.domain.manning == doctest::Approx(MixedStream::k_manning).epsilon(1e-7));
  // The stream is 14 cells across, wet over the whole run, its banks dry.
  CHECK(m.start.wet_cells == 400u * 14u);
  CHECK(m.start.sections == 400u);
  // The start's discharge is the stations' in every row across the run, to the rounding; its
  // volume is the stations' own (their wetted areas along the line) to the rounding of the
  // stations' f32 arrays.
  MESSAGE("start: " << m.start.volume_m3 << " m3 against the stations' " << m.start.stations_m3
                    << " m3; worst row " << m.start.worst_section << " m3/s off");
  CHECK(m.start.worst_section <= 1e-12);
  CHECK(std::fabs(m.start.volume_m3 - m.start.stations_m3) <= 1e-5 * m.start.stations_m3);
  // Each wet cell's level is its stations' level, and its momentum runs along the line.
  for (u32 x = 0; x < m.domain.grid.nx; x += 37) {
    const u32 i = 17u * m.domain.grid.nx + x;
    REQUIRE(m.domain.depth_m[i] > 0.0);
    const f64 cx = (x + 0.5) * MixedStream::k_cell;
    const f64 level = MixedStream::floor_at(cx) + s.run_depth(MixedStream::k_run - cx);
    CHECK(std::fabs(m.domain.depth_m[i] + m.domain.bed_m[i] + MixedStream::k_datum - level) <=
          2e-3);  // the stations every metre, the drawdown between them a straight line
    CHECK(m.domain.hv_m2s[i] == 0.0);
    CHECK(m.domain.hu_m2s[i] == doctest::Approx(MixedStream::k_q).epsilon(1e-6));
  }
  CHECK(m.domain.depth_m[3u * m.domain.grid.nx + 100] == 0.0);  // a bank
}

TEST_CASE("water_live: a mixed area names no water and refuses what it cannot make") {
  const MixedStream s = water_live_test::make_mixed_stream();
  {
    scene::LiveWater area = water_live_test::mixed_stream_area();
    scene::LiveWaterBox box;
    area.boxes.push_back(box);
    const Made m = make(s, area);
    CHECK_FALSE(m.ok);
    CHECK(m.error.find("not named") != std::string::npos);
  }
  {
    scene::LiveWater area = water_live_test::mixed_stream_area();
    area.bed_from_ground = false;
    CHECK_FALSE(make(s, area).ok);
  }
  {
    scene::LiveWater area = water_live_test::mixed_stream_area();
    area.origin.x = 0.1;  // off its cells' grid
    CHECK_FALSE(make(s, area).ok);
  }
  {  // only the steep reach inside: nothing live
    scene::LiveWater area = water_live_test::mixed_stream_area();
    area.origin.x = 102.0;
    area.size.x = 20.0f;
    const Made m = make(s, area);
    CHECK_FALSE(m.ok);
    CHECK(m.error.find("no live reach") != std::string::npos);
  }
  {  // a supercritical inflow takes its depth from outside: no such edge yet
    MixedStream fast = s;
    for (f32& fr : fast.channel.froude)
      fr = 1.5f;
    const Made m = make(fast, water_live_test::mixed_stream_area());
    CHECK_FALSE(m.ok);
    CHECK(m.error.find("supercritical") != std::string::npos);
  }
  {  // without a class, a station is live by its slope: past 0.03 it is not, nor past 0.10 ever
    scene::WaterChannel c = s.channel;
    c.reach.clear();
    CHECK(water_live::station_live(c, 0));
    c.slope[0] = 0.05f;
    CHECK_FALSE(water_live::station_live(c, 0));
    scene::WaterChannel classed = s.channel;
    classed.slope[0] = 0.2f;  // a pool-riffle station past the ceiling
    CHECK_FALSE(water_live::station_live(classed, 0));
  }
  {  // the pool at the head stands outside the cut; one drawn inside it is refused by the rule
    MixedStream near = s;
    near.pool.shape.circle->center.x = 2.0;
    near.pool.shape.circle->center.z = 0.5;
    near.pool.shape.circle->radius_m = 1.0f;
    const Made m = make(near, water_live_test::mixed_stream_area());
    CHECK_FALSE(m.ok);
    CHECK(m.error.find("head pool") != std::string::npos);
  }
}
