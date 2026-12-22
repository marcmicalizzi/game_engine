// Where an open body's water can get to (roadmap W325; docs/subsystems/scene_gen.md, "Water that is
// joined"; docs/experiments/open-water-reach.md): no device. A walled basin under the level is dry
// and a bay joined by a channel is not, a one-node diagonal touch joins nothing, the domain's border
// and a scene's own declarations, the rim, a scene with nothing to dry holding no mask, the lattice
// grown past its cap, the whole mask against a flood written the plain way over seeded grounds and
// the same bytes from a pool, the exclusion's two answers with the switch off and on, and the flood
// from a seed a filling body is drawn by.
#include <core/jobs/job_system.h>
#include <domain/scene_gen/flood.h>
#include <domain/scene_gen/open_reach.h>
#include <domain/scene_gen/scene_gen.h>
#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <span>
#include <vector>

using namespace engine;
using namespace engine::scene_gen;

namespace {

// A plain 1 m over the level (0) with rectangles let into it, their edges not theirs.
struct Pit {
  f64 x0, z0, x1, z1;
  f64 height;
};
struct Plain {
  std::vector<Pit> pits;
};
f64 plain_height(const void* context, i64 x_mm, i64 z_mm) noexcept {
  const Plain& plain = *static_cast<const Plain*>(context);
  const f64 x = static_cast<f64>(x_mm) * 0.001;
  const f64 z = static_cast<f64>(z_mm) * 0.001;
  f64 height = 1.0;
  for (const Pit& p : plain.pits)
    if (x > p.x0 && x < p.x1 && z > p.z0 && z < p.z1) height = std::min(height, p.height);
  return height;
}
Ground ground_of(const Plain& plain) {
  Ground g;
  g.surface_fn = &plain_height;
  g.context = &plain;
  return g;
}

void rectangle(Vector<WorldPos>& out, f64 x0, f64 z0, f64 x1, f64 z1) {
  out.push_back(WorldPos{x0, 0.0, z0});
  out.push_back(WorldPos{x1, 0.0, z0});
  out.push_back(WorldPos{x1, 0.0, z1});
  out.push_back(WorldPos{x0, 0.0, z1});
}

// The sea of these cases: open, at level 0, its outline within the pit x < -40.
scene::WaterBody sea() {
  scene::WaterBody b;
  b.name = "sea";
  b.level_m = 0.0;
  b.open = true;
  rectangle(b.shape.polygon, -60.0, -20.0, -44.0, 20.0);
  return b;
}
const Pit k_sea_pit{-60.5, -50.0, -40.0, 50.0, -8.0};
// 19 by 19 nodes, eight metres under the level, walled by the plain a metre over it.
const Pit k_basin{10.0, 10.0, 30.0, 30.0, -8.0};
// The passage between them, four metres wide: nodes at z 19, 20 and 21.
const Pit k_channel{-40.5, 18.0, 10.5, 22.0, -2.0};

OpenReach reach_of(const scene::WaterBody& body, const Plain& plain,
                   OpenReachReport* report = nullptr, f64 extent = 64.0,
                   const OpenReachOptions& options = {}, jobs::JobSystem* jobs = nullptr) {
  OpenReach out;
  REQUIRE(build_open_reach(body, ground_of(plain), open_reach_domain(extent), options, jobs, out,
                           report));
  return out;
}

// `water.open_reach`, put back at the end.
struct Switch {
  Switch() = default;
  Switch(const Switch&) = delete;
  Switch& operator=(const Switch&) = delete;
  ~Switch() { (void)tunables::apply_overrides("water.open_reach=false"); }
  void set(bool on) {
    REQUIRE(tunables::apply_overrides(on ? "water.open_reach=true" : "water.open_reach=false"));
  }
};

}  // namespace

TEST_CASE("open reach: a walled basin under the level is dry, with the rim its walls leave") {
  const Plain plain{{k_sea_pit, k_basin}};
  OpenReachReport report;
  const OpenReach reach = reach_of(sea(), plain, &report);
  CHECK_FALSE(reach.empty());
  CHECK(report.spacing_mm == 1000);
  CHECK(report.nodes_x == 129u);
  CHECK(report.nodes_z == 129u);
  CHECK(report.heights == 129u * 129u);
  CHECK(report.basins == 1u);
  CHECK(report.dry_nodes == 19u * 19u);
  CHECK(report.rim_nodes == 21u * 21u - 19u * 19u);
  REQUIRE(report.largest.size() == 1u);
  CHECK(report.largest[0].x == doctest::Approx(20.0));
  CHECK(report.largest[0].z == doctest::Approx(20.0));
  CHECK(report.largest[0].area_m2 == doctest::Approx(361.0));
  CHECK_FALSE(report.largest[0].declared);
  // Its middle, a node from its wall, and the wall's foot, where the nearest node is on the plain.
  CHECK(reach.dry(20.0, 20.0));
  CHECK(reach.dry(11.0, 29.0));
  CHECK(reach.dry(10.2, 20.0));
  CHECK(reach.dry(29.9, 29.9));
  // The sea, inside its outline and past it, the plain, and past the mask altogether.
  CHECK_FALSE(reach.dry(-50.0, 0.0));
  CHECK_FALSE(reach.dry(-41.0, 45.0));
  CHECK_FALSE(reach.dry(0.0, 0.0));
  CHECK_FALSE(reach.dry(1.0e7, -1.0e7));
}

TEST_CASE("open reach: a bay joined by a channel 4 m wide is the sea's, and holds no mask") {
  const Plain plain{{k_sea_pit, k_basin, k_channel}};
  OpenReachReport report;
  const OpenReach reach = reach_of(sea(), plain, &report);
  CHECK(reach.empty());
  CHECK(reach.bytes() == 0u);
  CHECK(report.dry_nodes == 0u);
  CHECK(report.rim_nodes == 0u);
  CHECK(report.basins == 0u);
  CHECK(report.largest.empty());
}

TEST_CASE("open reach: a gap one node wide on the diagonal joins nothing") {
  // The sea's corner node (-41, 0) and the hollow's (-40, 1) touch at a corner; with the hollow a
  // row lower, (-41, 0) and (-40, 0) share a side.
  scene::WaterBody body = sea();
  body.shape.polygon.clear();
  rectangle(body.shape.polygon, -58.0, -40.0, -44.0, -5.0);
  const Pit corner{-60.5, -50.0, -40.5, 0.5, -8.0};
  Plain plain{{corner, Pit{-40.5, 0.5, -20.5, 20.5, -8.0}}};
  OpenReachReport report;
  const OpenReach apart = reach_of(body, plain, &report);
  CHECK(report.basins == 1u);
  CHECK(report.dry_nodes == 20u * 20u);
  CHECK(apart.dry(-40.0, 1.0));
  CHECK(apart.dry(-30.0, 10.0));
  CHECK_FALSE(apart.dry(-41.0, 0.0));
  plain.pits[1].z0 = -0.5;
  CHECK(reach_of(body, plain, &report).empty());
  CHECK(report.dry_nodes == 0u);
}

TEST_CASE("open reach: a scene with no basin and a body it is not asked of hold no mask") {
  const Plain plain{{k_sea_pit}};
  OpenReachReport report;
  CHECK(reach_of(sea(), plain, &report).empty());
  CHECK(report.basins == 0u);
  CHECK(report.runs == 99u);  // the sea's one run a row, z -49 to 49

  const Plain with{{k_sea_pit, k_basin}};
  const OpenReachDomain domain = open_reach_domain(64.0);
  OpenReach reach;
  scene::WaterBody closed = sea();
  closed.open = false;
  CHECK_FALSE(build_open_reach(closed, ground_of(with), domain, {}, nullptr, reach));
  CHECK(reach.empty());
  CHECK_FALSE(build_open_reach(sea(), Ground{}, domain, {}, nullptr, reach));
  CHECK(reach.empty());
  scene::WaterBody line = sea();
  line.shape.polygon.resize(2);
  CHECK_FALSE(build_open_reach(line, ground_of(with), domain, {}, nullptr, reach));
  CHECK(reach.empty());
}

TEST_CASE("open reach: a hollow that runs off the domain stays the sea's") {
  // Past the border the ground is not known, so what crosses it is left as it was.
  const Plain plain{{k_sea_pit, Pit{50.0, 10.0, 80.0, 30.0, -8.0}}};
  OpenReachReport report;
  CHECK(reach_of(sea(), plain, &report).empty());
  // The same hollow a metre short of the border is dry.
  const Plain inside{{k_sea_pit, Pit{50.0, 10.0, 63.5, 30.0, -8.0}}};
  CHECK(reach_of(sea(), inside, &report).dry(60.0, 20.0));
}

TEST_CASE("open reach: a scene declares a basin wet or dry whatever the ground shows") {
  OpenReachReport report;
  {
    // Wet: the walled basin with a culvert the ground does not hold. All of it, from a corner.
    scene::WaterBody body = sea();
    scene::WaterBasin wet;
    wet.wet = true;
    rectangle(wet.outline, 11.5, 11.5, 14.5, 14.5);
    body.basins.push_back(wet);
    CHECK(reach_of(body, Plain{{k_sea_pit, k_basin}}, &report).empty());
    CHECK(report.basins == 0u);
  }
  {
    // Dry: a gate across the channel. Its own ground is dry, and with it the bay it shuts off.
    scene::WaterBody body = sea();
    scene::WaterBasin gate;
    rectangle(gate.outline, -20.0, 15.0, -10.0, 25.0);
    body.basins.push_back(gate);
    const OpenReach reach = reach_of(body, Plain{{k_sea_pit, k_basin, k_channel}}, &report);
    CHECK(reach.dry(-15.0, 20.0));
    CHECK(reach.dry(20.0, 20.0));
    CHECK(reach.dry(-5.0, 20.0));
    CHECK_FALSE(reach.dry(-25.0, 20.0));  // the channel on the sea's side
    CHECK_FALSE(reach.dry(-50.0, 0.0));
    CHECK(report.basins == 2u);  // the gate, and what it shuts off
    u32 declared = 0;
    for (const OpenReachBasin& basin : report.largest) declared += basin.declared ? 1u : 0u;
    CHECK(declared == 1u);
  }
}

TEST_CASE("open reach: a domain past the cap is asked at a wider spacing, and says so") {
  const Plain plain{{k_sea_pit, k_basin}};
  OpenReachOptions options;
  options.max_side = 65;
  OpenReachReport report;
  const OpenReach reach = reach_of(sea(), plain, &report, 64.0, options);
  CHECK(report.spacing_asked_mm == 1000);
  CHECK(report.spacing_mm > 1000);
  CHECK(report.nodes_x <= 65u);
  CHECK(report.nodes_z <= 65u);
  CHECK(reach.spacing_mm() == report.spacing_mm);
  CHECK(reach.dry(20.0, 20.0));
  CHECK_FALSE(reach.dry(-50.0, 0.0));
}

namespace {

// Ground under the level at about `share` of the nodes, by a hash of the node (SplitMix64, public
// domain): hollows, lagoons, one-node walls and diagonal touches of every kind.
struct Speckle {
  u64 seed = 0;
  u64 share = 0;  // of 1024
};
f64 speckle_height(const void* context, i64 x_mm, i64 z_mm) noexcept {
  const Speckle& s = *static_cast<const Speckle*>(context);
  u64 v = s.seed + static_cast<u64>(x_mm) * 0x9e3779b97f4a7c15ull +
          static_cast<u64>(z_mm) * 0xc2b2ae3d27d4eb4full;
  v = (v ^ (v >> 30u)) * 0xbf58476d1ce4e5b9ull;
  v = (v ^ (v >> 27u)) * 0x94d049bb133111ebull;
  v ^= v >> 31u;
  return (v & 1023u) < s.share ? -1.0 : 1.0;
}

}  // namespace

// The rule as its header states it, a node at a time: the flood by a stack, then the rim.
TEST_CASE("open reach: the mask is the plain flood's, node for node, on a pool or without one") {
  constexpr i32 k_half = 100;
  constexpr i32 k_side = 2 * k_half + 1;
  jobs::JobSystemConfig config;
  config.performance_workers = 4;
  config.efficiency_workers = 0;
  config.pin_threads = false;
  jobs::JobSystem pool(config);
  scene::WaterBody body = sea();
  body.shape.polygon.clear();
  rectangle(body.shape.polygon, -20.5, -20.5, 10.5, 15.5);
  u64 dry_seen = 0;
  for (u64 seed = 1; seed <= 6; ++seed) {
    CAPTURE(seed);
    // Either side of where such a ground joins up across a lattice (about 0.593 of its nodes), so
    // some seeds are mostly basins and some mostly sea.
    const Speckle speckle{seed, 520u + seed * 32u};
    Ground ground;
    ground.surface_fn = &speckle_height;
    ground.context = &speckle;
    const auto at = [](i32 x, i32 z) {
      return static_cast<usize>(z + k_half) * k_side + static_cast<usize>(x + k_half);
    };
    std::vector<u8> below(static_cast<usize>(k_side) * k_side, u8{0});
    std::vector<u8> wet(below.size(), u8{0});
    std::vector<i32> stack;
    for (i32 z = -k_half; z <= k_half; ++z)
      for (i32 x = -k_half; x <= k_half; ++x) {
        below[at(x, z)] = speckle_height(&speckle, i64{x} * 1000, i64{z} * 1000) < 0.0 ? 1 : 0;
        const bool outline = x >= -20 && x <= 10 && z >= -20 && z <= 15;
        const bool border = x == -k_half || x == k_half || z == -k_half || z == k_half;
        if (below[at(x, z)] != 0 && (outline || border)) {
          wet[at(x, z)] = 1;
          stack.push_back(x);
          stack.push_back(z);
        }
      }
    while (!stack.empty()) {
      const i32 z = stack.back();
      stack.pop_back();
      const i32 x = stack.back();
      stack.pop_back();
      const i32 next[4][2] = {{x + 1, z}, {x - 1, z}, {x, z + 1}, {x, z - 1}};
      for (const auto& n : next) {
        if (std::abs(n[0]) > k_half || std::abs(n[1]) > k_half) continue;
        if (below[at(n[0], n[1])] == 0 || wet[at(n[0], n[1])] != 0) continue;
        wet[at(n[0], n[1])] = 1;
        stack.push_back(n[0]);
        stack.push_back(n[1]);
      }
    }
    OpenReach reach;
    OpenReachReport report;
    REQUIRE(build_open_reach(body, ground, open_reach_domain(100.0), {}, nullptr, reach, &report));
    u32 wrong = 0;
    u64 dry = 0;
    for (i32 z = -k_half; z <= k_half; ++z)
      for (i32 x = -k_half; x <= k_half; ++x) {
        bool want = below[at(x, z)] != 0 && wet[at(x, z)] == 0;
        dry += want ? 1u : 0u;
        if (below[at(x, z)] == 0) {
          bool beside_dry = false;
          bool beside_wet = false;
          for (i32 v = std::max(z - 1, -k_half); v <= std::min(z + 1, k_half); ++v)
            for (i32 u = std::max(x - 1, -k_half); u <= std::min(x + 1, k_half); ++u) {
              beside_dry = beside_dry || (below[at(u, v)] != 0 && wet[at(u, v)] == 0);
              beside_wet = beside_wet || wet[at(u, v)] != 0;
            }
          want = beside_dry && !beside_wet;
        }
        wrong += reach.dry_mm(i64{x} * 1000, i64{z} * 1000) == want ? 0u : 1u;
      }
    CHECK(wrong == 0u);
    CHECK(report.dry_nodes == dry);
    dry_seen += dry;

    OpenReach pooled;
    REQUIRE(build_open_reach(body, ground, open_reach_domain(100.0), {}, &pool, pooled));
    REQUIRE(pooled.table().size() == reach.table().size());
    REQUIRE(pooled.bits().size() == reach.bits().size());
    CHECK(std::equal(pooled.table().begin(), pooled.table().end(), reach.table().begin()));
    CHECK(std::equal(pooled.bits().begin(), pooled.bits().end(), reach.bits().begin()));
    CHECK(pooled.corner_x_mm() == reach.corner_x_mm());
    CHECK(pooled.corner_z_mm() == reach.corner_z_mm());
  }
  CHECK(dry_seen > 1000u);
}

TEST_CASE("open reach: the exclusion holds the sea out of a basin with the switch on alone") {
  Switch held;
  CHECK_FALSE(open_reach_enabled());  // the default
  const Plain plain{{k_sea_pit, k_basin}};
  const Ground ground = ground_of(plain);
  Vector<scene::WaterBody> water;
  water.push_back(sea());
  const std::span<const scene::WaterBody> bodies(water.data(), water.size());
  Exclusion exclusion;
  REQUIRE(exclusion.build({}, bodies, {}));
  f64 level = -1.0;
  CHECK_FALSE(hold_open_water(bodies, 64.0, ground, nullptr, exclusion));
  CHECK(exclusion.open_reach().empty());
  CHECK(exclusion.excluded_mm(ground, 20000, 20000, k_exclude_water));  // as before there was one
  CHECK(exclusion.water_level_mm(ground, 20000, 20000, level));

  held.set(true);
  OpenReachReport report;
  CHECK(hold_open_water(bodies, 64.0, ground, nullptr, exclusion, &report));
  CHECK(report.basins == 1u);
  CHECK_FALSE(exclusion.excluded_mm(ground, 20000, 20000, k_exclude_water));
  CHECK_FALSE(exclusion.water_level_mm(ground, 20000, 20000, level));
  // The sea past its outline as before, and the plain.
  CHECK(exclusion.excluded_mm(ground, -42000, 40000, k_exclude_water));
  CHECK(exclusion.water_level_mm(ground, -42000, 40000, level));
  CHECK(level == 0.0);
  CHECK_FALSE(exclusion.excluded_mm(ground, 0, 0, k_exclude_water));
  // Built again it holds none: a mask is of the ground it was flooded on.
  REQUIRE(exclusion.build({}, bodies, {}));
  CHECK(exclusion.open_reach().empty());
}

namespace {

struct Hollow {
  f64 half = 1.5;
};
bool hollow_wet(const void* context, f64 dx, f64 dz) {
  const Hollow& h = *static_cast<const Hollow*>(context);
  return std::fabs(dx) < h.half && std::fabs(dz) < h.half;
}
bool west_of_one(const void*, f64 dx, f64) { return dx < 0.5; }

}  // namespace

TEST_CASE("flood: a hollow from its seed, its bound, and a spill at the lattice's border") {
  Hollow hollow;
  FloodGround ground;
  ground.context = &hollow;
  ground.wet = &hollow_wet;
  Flood flood;
  flood_from_seed(ground, 5.0f, 1.0f, flood);
  CHECK(flood.inside == 9u);  // three nodes by three
  CHECK_FALSE(flood.spilled);
  CHECK(flood.i1 - flood.i0 == 2u);
  CHECK(flood.j1 - flood.j0 == 2u);
  CHECK(flood_crossings(flood) == 12u);
  ground.bounded = &west_of_one;
  flood_from_seed(ground, 5.0f, 1.0f, flood);
  CHECK(flood.inside == 6u);
  ground.bounded = nullptr;
  hollow.half = 50.0;
  flood_from_seed(ground, 5.0f, 1.0f, flood);
  CHECK(flood.spilled);
}
