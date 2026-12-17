// A live domain beside the scene's baked water, without a device (roadmap W223; W213;
// docs/subsystems/water_live.md, "Beside baked water"): the rule judged by where each baked water
// is drawn, as the host answers it (`DomainWaters::drawn`), rather than by its rough footprint.
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <schemas/scene.h>
#include <string>
#include <vector>

using namespace engine;
using water_live::DomainDesc;

namespace {

// A domain 4 m by 2 m of 0.5 m cells, x 100 to 104 and z -50 to -48, its bed a flat floor.
scene::LiveWater meets_block() {
  scene::LiveWater block;
  block.name = "pool";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{100.0, 2.0, -50.0};
  block.size = Vec2{4.0f, 2.0f};
  block.cell_m = 0.5f;
  return block;
}

// A straight brook along world x at z = -47: a bankfull width of 4 m (the rough footprint's
// reach, 2 m) and a wet reach of half a metre each side.
scene::WaterChannel brook() {
  scene::WaterChannel c;
  c.name = "brook";
  for (const f64 x : {96.0, 108.0}) {
    c.points.push_back(WorldPos{x, 2.2, -47.0});
    c.width_m.push_back(4.0f);
    c.wet_left_m.push_back(0.5f);
    c.wet_right_m.push_back(0.5f);
  }
  return c;
}

// The host's answer, as a test writes it: the brook's sheet is the band within `half` of its
// line (its wet reach and the half metre under its bank); a body is drawn west of `body_east`.
struct Drawn {
  f64 half = 1.0;
  f64 body_east = 99.0;
  u64 asked = 0;
};

bool drawn_at(const void* context, bool channel, u32, f64 x, f64 z) {
  auto& d = *const_cast<Drawn*>(static_cast<const Drawn*>(context));
  ++d.asked;
  if (channel) return std::fabs(z + 47.0) < d.half;
  return x < d.body_east;
}

}  // namespace

TEST_CASE("water_live: a domain may stand right up to a channel's drawn water, not over it") {
  scene::LiveWater block = meets_block();
  std::vector<scene::WaterChannel> channels{brook()};
  water_live::DomainWaters waters;
  waters.channels = {channels.data(), channels.size()};
  DomainDesc d;
  std::string error;
  // W211's rule, kept for a host with no answer: the brook's bankfull half-width reaches z = -49,
  // inside the domain, so the domain is refused although no water is drawn there.
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"brook\"") != std::string::npos);
  // W223: judged by the water drawn. The sheet ends at z = -48, the domain's north edge.
  Drawn drawn;
  waters.drawn = water_live::BakedDrawn{&drawn_at, &drawn};
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  // Every cell whose centre lies within the rough footprint (z >= -49: two rows of 8) was asked.
  CHECK(d.baked_cells_asked == 16);
  CHECK(drawn.asked == 16);
  CHECK(d.baked_check_ms >= 0.0);
  // W246: the same by water, the channels together.
  REQUIRE(d.baked_by_water.size() == 1);
  CHECK(d.baked_by_water[0].channels);
  CHECK(d.baked_by_water[0].name.empty());
  CHECK(d.baked_by_water[0].cells_asked == 16);
  CHECK(d.baked_by_water[0].ms >= 0.0);
  // One cell north, the domain's last row of centres (z = -47.75) is in the sheet: refused, naming
  // the channel and the first place it is drawn.
  block.origin.z = -49.5;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"brook\"") != std::string::npos);
  CHECK(error.find("world (100.250, -47.750)") != std::string::npos);
  CHECK(error.find("cell (0, 3)") != std::string::npos);
  // A baked tier asks nothing.
  block.tier = scene::LiveWaterTier::Baked;
  drawn.asked = 0;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(drawn.asked == 0);
  CHECK(d.baked_cells_asked == 0);
}

TEST_CASE("water_live: a fill seeded outside the domain is judged by what it flooded (W213)") {
  scene::LiveWater block = meets_block();
  std::vector<scene::WaterBody> bodies(1);
  bodies[0].name = "pond";
  bodies[0].level_m = 2.5;
  scene::WaterFill fill;
  fill.seed = WorldPos{95.0, 0.0, -49.0};
  bodies[0].shape.fill = fill;
  water_live::DomainWaters waters;
  waters.bodies = {bodies.data(), bodies.size()};
  DomainDesc d;
  std::string error;
  // W211's rule judged a fill with no bound by its seed alone: it passed, whatever it flooded.
  CHECK(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  // Flooded to x = 100.6, over the domain's first column of centres (x = 100.25): refused.
  Drawn drawn;
  drawn.body_east = 100.6;
  waters.drawn = water_live::BakedDrawn{&drawn_at, &drawn};
  CHECK_FALSE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(error.find("\"pond\"") != std::string::npos);
  CHECK(error.find("world (100.250, -49.750)") != std::string::npos);
  // Flooded to x = 100.2, short of every centre: the domain loads beside it.
  drawn.body_east = 100.2;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK(d.baked_cells_asked == 32);
  // W246: by name; no channel, so no channels' entry.
  REQUIRE(d.baked_by_water.size() == 1);
  CHECK_FALSE(d.baked_by_water[0].channels);
  CHECK(d.baked_by_water[0].name == "pond");
  CHECK(d.baked_by_water[0].index == 0);
  CHECK(d.baked_by_water[0].cells_asked == 32);
}

TEST_CASE("water_live: a domain with no baked water near it asks nothing") {
  scene::LiveWater block = meets_block();
  std::vector<scene::WaterChannel> channels{brook()};
  for (WorldPos& p : channels[0].points)
    p.z = 0.0;  // 47 m away
  water_live::DomainWaters waters;
  waters.channels = {channels.data(), channels.size()};
  Drawn drawn;
  waters.drawn = water_live::BakedDrawn{&drawn_at, &drawn};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK(drawn.asked == 0);
  CHECK(d.baked_cells_asked == 0);
}

TEST_CASE("water_live: an open edge meets the baked water drawn just past it, or nothing") {
  // W223, part 2 (water_live.md, "An open edge meets the water beside it"): the north edge at
  // z = -48 against the brook's sheet, the south edge open on dry ground.
  scene::LiveWater block = meets_block();
  block.north.kind = scene::LiveWaterEdgeKind::Open;
  block.south.kind = scene::LiveWaterEdgeKind::Open;
  std::vector<scene::WaterChannel> channels{brook()};
  water_live::DomainWaters waters;
  waters.channels = {channels.data(), channels.size()};
  Drawn drawn;  // the sheet from z = -48
  waters.drawn = water_live::BakedDrawn{&drawn_at, &drawn};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  const water_live::EdgeMeets& north = d.meets[water_live::k_edge_north];
  CHECK(north.name == "brook");
  CHECK(north.channel);
  CHECK(north.index == 0);
  CHECK(north.cells == 8);
  CHECK(north.edge_cells == 8);
  CHECK(north.first == 0);
  CHECK(north.last == 7);
  const water_live::EdgeMeets& south = d.meets[water_live::k_edge_south];
  CHECK(south.name.empty());
  CHECK(south.edge_cells == 8);
  CHECK(d.meets[water_live::k_edge_west].edge_cells == 0);  // a wall
  // A sheet that starts 0.4 m past the edge is met by the second row of points (0.75 m out).
  drawn.half = 0.6;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.meets[water_live::k_edge_north].name == "brook");
  // One that starts 0.8 m past it is not: the edge lets its water into nothing.
  drawn.half = 0.2;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.meets[water_live::k_edge_north].name.empty());
  // Without the host's answer nothing is met.
  waters.drawn = water_live::BakedDrawn{};
  drawn.half = 1.0;
  block.size = Vec2{4.0f, 1.0f};  // clear of W211's rough rule
  block.origin.z = -51.0;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  CHECK(d.meets[water_live::k_edge_north].name.empty());
}

TEST_CASE("water_live: a channel that runs in through an edge is a source of its discharge") {
  // W223, part 3 (water_live.md, "A stream that runs in"): a rill heading north whose last station
  // stands a quarter metre south of the domain's south edge (z = -50), its wet reach 0.75 m either
  // side of x = 102, 0.3 m^3/s there.
  scene::LiveWater block = meets_block();
  std::vector<scene::WaterChannel> channels(1);
  channels[0].name = "rill";
  for (const f64 z : {-56.0, -50.25}) {
    channels[0].points.push_back(WorldPos{102.0, 2.1, z});
    channels[0].width_m.push_back(2.0f);
    channels[0].wet_left_m.push_back(0.75f);
    channels[0].wet_right_m.push_back(0.75f);
    channels[0].discharge_m3s.push_back(0.3f);
  }
  water_live::DomainWaters waters;
  waters.channels = {channels.data(), channels.size()};
  Drawn drawn;
  drawn.half = 0.0;  // its sheet ends at its last station, outside the domain
  waters.drawn = water_live::BakedDrawn{&drawn_at, &drawn};
  DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  REQUIRE(d.inflows.size() == 1);
  const water_live::EdgeInflow& in = d.inflows[0];
  CHECK(in.channel == "rill");
  CHECK(in.edge == water_live::k_edge_south);
  // The south row's centres at x = 101.25 to 102.75 (cells 2 to 5) are under the wet reach.
  CHECK(in.first == 2);
  CHECK(in.last == 5);
  CHECK(in.discharge_m3s == doctest::Approx(0.3));
  CHECK(d.discharge_m3s == doctest::Approx(0.3));
  REQUIRE(d.source_m_per_s.size() == d.bed_m.size());
  f64 sum = 0.0;
  for (const f64 r : d.source_m_per_s)
    sum += r * 0.25;
  CHECK(sum == doctest::Approx(0.3));
  CHECK(d.source_m_per_s[0 * 8 + 2] == doctest::Approx(0.3));
  CHECK(d.source_m_per_s[0 * 8 + 1] == 0.0);
  CHECK(d.source_m_per_s[1 * 8 + 3] == 0.0);  // the edge's own row only
  // Through an open edge it is listed and not taken: a source on an open edge's own row draws
  // water in through the copied ghost (W229), so the stream adds nothing.
  block.south.kind = scene::LiveWaterEdgeKind::Open;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  REQUIRE(d.inflows.size() == 1);
  CHECK_FALSE(d.inflows[0].taken);
  CHECK(d.source_m_per_s.empty());
  CHECK(d.discharge_m3s == 0.0);
  // Through an outflow-only edge it is taken, as through a wall (W279: the edge lets nothing in of
  // its own); through a flux edge it is not, since that edge brings in its own discharge.
  block.south.kind = scene::LiveWaterEdgeKind::Outflow;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  REQUIRE(d.inflows.size() == 1);
  CHECK(d.inflows[0].taken);
  CHECK(d.discharge_m3s == doctest::Approx(0.3));
  CHECK(d.source_m_per_s[0 * 8 + 2] == doctest::Approx(0.3));
  block.south.kind = scene::LiveWaterEdgeKind::Flux;
  block.south.discharge_m3s = 0.1f;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error, nullptr, &waters), error);
  REQUIRE(d.inflows.size() == 1);
  CHECK_FALSE(d.inflows[0].taken);
  CHECK(d.source_m_per_s.empty());
  block.south.discharge_m3s = 0.0f;
  block.south.kind = scene::LiveWaterEdgeKind::Wall;
  // Its last stretch at a slant: taken within 60 degrees of the edge's inward normal (50 here),
  // not past it (70).
  channels[0].points[0] =
      WorldPos{102.0 - 5.75 * std::sin(0.8727), 2.1, -50.25 - 5.75 * std::cos(0.8727)};
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  REQUIRE(d.inflows.size() == 1);
  CHECK(d.inflows[0].taken);
  channels[0].points[0] =
      WorldPos{102.0 - 5.75 * std::sin(1.2217), 2.1, -50.25 - 5.75 * std::cos(1.2217)};
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.inflows.empty());
  // Arrays shorter than the points: no inflow, and nothing read past their ends.
  channels[0].points[0] = WorldPos{102.0, 2.1, -56.0};
  channels[0].wet_left_m.pop_back();
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.inflows.empty());
  channels[0].wet_left_m.push_back(0.75f);
  // Heading away from the domain it is no source: its last stretch runs south, from 0.1 m outside
  // the edge to 0.25 m outside it.
  channels[0].points[0].z = -50.1;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.inflows.empty());
  CHECK(d.source_m_per_s.empty());
  // Nor is a course that ends more than two cells short of the edge.
  channels[0].points[0].z = -56.0;
  channels[0].points[1].z = -51.25;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.inflows.empty());
  // A baked tier steps nothing and takes nothing in.
  channels[0].points[1].z = -50.25;
  block.tier = scene::LiveWaterTier::Baked;
  REQUIRE(water_live::domain_from_block(block, d, &error, nullptr, &waters));
  CHECK(d.inflows.empty());
}
