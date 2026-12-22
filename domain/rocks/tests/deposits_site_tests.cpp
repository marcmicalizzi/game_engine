// G193: a deposit's supply read from the site (docs/subsystems/rocks.md, "A supply read from the
// site"; docs/experiments/rockfall-deposits.md, G193).
#include <core/json/json.h>
#include <core/schema/json_reflect.h>
#include <domain/rocks/deposits.h>
#include <domain/scene_gen/site.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <limits>
#include <string>

using namespace engine;
using namespace engine::rocks;
namespace {
// One wall, 20 m high at 63 degrees over a gentle floor, standing `base_m` up the world and falling
// the way `falls` says: the same wall whichever way it faces and however high it stands, so what two
// of them hold differs by their site alone.
enum class Falls { West, East, South, North };
struct Wall {
  f64 base_m = 0;
  Falls falls = Falls::West;
};
f64 wall_height(const void* data, i64 x_mm, i64 z_mm) noexcept {
  const auto& w = *static_cast<const Wall*>(data);
  const f64 x = static_cast<f64>(x_mm) / 1000.0, z = static_cast<f64>(z_mm) / 1000.0;
  // Metres in from the edge the wall falls toward; the region is 80 m square.
  const f64 s = w.falls == Falls::West    ? x
                : w.falls == Falls::East  ? 80.0 - x
                : w.falls == Falls::South ? 80.0 - z
                                          : z;
  if (s < 40.0) return w.base_m + 0.125 * (s - 40.0);
  return w.base_m + std::min(2.0 * (s - 40.0), 20.0);
}
scene_gen::Ground ground_of(const Wall& wall) {
  scene_gen::Ground g;
  g.surface_fn = &wall_height;
  g.context = &wall;
  return g;
}
DepositLayer layer() {
  DepositLayer p;
  p.seed = 7;
  p.region_min = {0, 0};
  p.region_max = {80, 80};
  p.spacing_m = 1;
  p.patch.fragments = 8;
  p.patch.fragment_m = .2f;
  p.patch.triangle_budget = 20000;
  p.sediment_depth_m = 0;
  p.blocks_per_100m2 = 0;
  return p;
}
// The band the cases ask about: 10 degrees at the scene's zero, 6 colder a kilometre.
DepositClimate climate() {
  DepositClimate c;
  c.temperature_c = 10;
  c.lapse_c_per_km = 6;
  c.aspect_c = 0;
  c.frost_min_c = -5;
  c.frost_max_c = 1;
  c.soft_c = 4;
  c.outside = .25f;
  return c;
}
DepositPlan plan_of(const DepositLayer& p, const Wall& wall, const scene_gen::Site* site = nullptr) {
  DepositPlan plan;
  std::string error;
  REQUIRE_MESSAGE(plan_deposits(p, ground_of(wall), plan, error, nullptr, site), error);
  return plan;
}
f64 fed_m2(const DepositPlan& plan) {
  f64 sum = 0;
  for (const auto& pile : plan.piles)
    sum += pile.face_m2;
  return sum;
}
f64 held_m3(const DepositPlan& plan) {
  f64 sum = 0;
  for (const auto& pile : plan.piles)
    sum += pile.held_m3;
  return sum;
}
// Bit for bit: what the plan's readers read, and what its piles were fed.
void check_same(const DepositPlan& a, const DepositPlan& b) {
  REQUIRE(a.ground.size() == b.ground.size());
  REQUIRE(a.piles.size() == b.piles.size());
  CHECK(std::equal(a.thickness.begin(), a.thickness.end(), b.thickness.begin(), b.thickness.end()));
  CHECK(std::equal(a.coarse.begin(), a.coarse.end(), b.coarse.begin(), b.coarse.end()));
  CHECK(std::equal(a.sink.begin(), a.sink.end(), b.sink.begin(), b.sink.end()));
  CHECK(std::equal(a.slope.begin(), a.slope.end(), b.slope.begin(), b.slope.end()));
  u32 differ = 0;
  for (u32 k = 0; k < a.piles.size(); ++k)
    differ += a.piles[k].foot != b.piles[k].foot || a.piles[k].face_m2 != b.piles[k].face_m2 ||
                      a.piles[k].height_m != b.piles[k].height_m
                  ? 1u
                  : 0u;
  CHECK(differ == 0);
}
}  // namespace

TEST_CASE("deposits: a face's share of the supply is its site's, by height and by aspect") {
  DepositClimate c = climate();
  auto share = [&](f64 elevation, f64 sunward) {
    scene_gen::SiteSample at;
    at.elevation = elevation;
    at.sunward = sunward;
    return deposit_supply_share(c, at);
  };
  // 10 degrees at 0 m, nine past the band; -2 at 2,000 m, inside it; -20 at 5,000 m, fifteen past.
  CHECK(share(0, 0) == doctest::Approx(.25));
  CHECK(share(2000, 0) == 1.0);
  CHECK(share(5000, 0) == doctest::Approx(.25));
  // Half the soft edge past the band: half way between the two, whichever end it is past.
  CHECK(share(7000.0 / 6.0, 0) == doctest::Approx(.625));   // 3 degrees
  CHECK(share(17000.0 / 6.0, 0) == doctest::Approx(.625));  // -7 degrees
  // The datum moves the profile with it.
  c.datum_m = 500;
  CHECK(share(2500, 0) == 1.0);
  CHECK(share(500, 0) == doctest::Approx(.25));
  c.datum_m = 0;
  // Aspect: at 1,000 m the air is 4 degrees; a wall facing away is in the band, one facing the sun
  // is out of it.
  c.aspect_c = 4;
  CHECK(share(1000, -1) == 1.0);
  CHECK(share(1000, 1) == doctest::Approx(.25));
  CHECK(share(1000, 0) > .25);
  CHECK(share(1000, 0) < 1.0);
  // No soft edge: a step, and never outside [outside, 1].
  c.soft_c = 0;
  CHECK(share(1000, -1) == 1.0);
  CHECK(share(1000, 0) == doctest::Approx(.25));
  c.soft_c = 4;
  for (i32 e = -20; e <= 80; ++e)
    for (i32 s = -4; s <= 4; ++s) {
      const f64 v = share(100.0 * e, .25 * s);
      CHECK(v >= .25 - 1e-12);
      CHECK(v <= 1.0);
    }
}

TEST_CASE("deposits: a layer with no climate lays what it laid, whatever the site") {
  // The off case: no climate asks the site nothing. And a climate whose share is 1 everywhere is
  // the same plan bit for bit, so the climate enters through the share alone.
  scene_gen::Site south;
  REQUIRE(south.build(-45.0, {}, {}));
  const Wall wall{300, Falls::South};
  const DepositPlan base = plan_of(layer(), wall);
  REQUIRE_FALSE(base.piles.empty());
  check_same(base, plan_of(layer(), wall, &south));
  DepositLayer whole = layer();
  whole.climate = climate();
  whole.climate->outside = 1;
  check_same(base, plan_of(whole, wall, &south));
}

TEST_CASE("deposits: a site's height changes what the same wall lays") {
  DepositLayer p = layer();
  const Wall low{0, Falls::West}, high{2000, Falls::West};
  // Without a climate the two walls are one: the case's own control.
  CHECK(fed_m2(plan_of(p, high)) == doctest::Approx(fed_m2(plan_of(p, low))));
  p.climate = climate();
  const DepositPlan at_low = plan_of(p, low), at_high = plan_of(p, high);
  REQUIRE_FALSE(at_low.piles.empty());
  REQUIRE_FALSE(at_high.piles.empty());
  MESSAGE("fed ", fed_m2(at_low), " m2 and held ", held_m3(at_low), " m3 at 0 m; ", fed_m2(at_high),
          " and ", held_m3(at_high), " at 2,000 m");
  // 20 m of wall is 0.12 degrees: the low one is wholly outside the band, the high wholly inside.
  CHECK(fed_m2(at_low) == doctest::Approx(.25 * fed_m2(at_high)));
  CHECK(held_m3(at_low) < .6 * held_m3(at_high));
}

TEST_CASE("deposits: a wall in the shade lays more than one in the sun, in either hemisphere") {
  DepositLayer p = layer();
  p.climate = climate();
  p.climate->temperature_c = 3;
  p.climate->aspect_c = 6;
  scene_gen::Site north, south;
  REQUIRE(north.build(45.0, {}, {}));
  REQUIRE(south.build(-45.0, {}, {}));
  // The reference sun stands in the south-west north of the equator, in the north-west south of it.
  const Wall to_south{0, Falls::South}, to_north{0, Falls::North};
  const f64 n_sun = fed_m2(plan_of(p, to_south, &north));
  const f64 n_shade = fed_m2(plan_of(p, to_north, &north));
  const f64 s_sun = fed_m2(plan_of(p, to_north, &south));
  const f64 s_shade = fed_m2(plan_of(p, to_south, &south));
  MESSAGE("north of the equator: ", n_sun, " m2 facing the sun, ", n_shade, " away; south of it: ",
          s_sun, ", ", s_shade);
  CHECK(n_sun > 0);
  CHECK(n_shade > 1.5 * n_sun);
  CHECK(s_shade > 1.5 * s_sun);
  // With no aspect the four are one wall.
  p.climate->aspect_c = 0;
  CHECK(fed_m2(plan_of(p, to_south, &north)) ==
        doctest::Approx(fed_m2(plan_of(p, to_north, &north))));
}

TEST_CASE("deposits: a climate out of its range is refused by name") {
  const Wall wall;
  const f32 nan = std::numeric_limits<f32>::quiet_NaN();
  Vector<DepositClimate> bad(11, climate());
  bad[0].temperature_c = 41;
  bad[1].temperature_c = nan;
  bad[2].datum_m = 2e6;
  bad[3].lapse_c_per_km = -1;
  bad[4].aspect_c = 11;
  bad[5].frost_min_c = 2;  // over frost_max_c
  bad[6].frost_max_c = 50;
  bad[7].soft_c = -1;
  bad[8].outside = 1.5f;
  bad[9].outside = nan;
  bad[10].soft_c = nan;
  for (u32 k = 0; k < bad.size(); ++k) {
    CAPTURE(k);
    DepositLayer p = layer();
    p.climate = bad[k];
    DepositPlan plan;
    std::string error;
    CHECK_FALSE(plan_deposits(p, ground_of(wall), plan, error));
    CHECK(error.find("invalid climate") != std::string::npos);
  }
}

TEST_CASE("deposits: the generator plans by the host's site, and a layer at another latitude again") {
  // The plan is kept once a process by what it is a function of (T120): with a climate that is the
  // site's latitude too, or the second host's walls would shed by the first's sun.
  test::TempDir scratch;
  const std::string dir = scratch.path();
  scene_gen::Site north, south;
  REQUIRE(north.build(45.0, {}, {}));
  REQUIRE(south.build(-45.0, {}, {}));
  const Wall wall{0, Falls::South};
  scene_gen::Context c;
  c.dir = dir;
  c.ddc = dir;
  c.ground = ground_of(wall);
  c.tile_size = 16;
  const auto* desc = scene_gen::GeneratorRegistry::global().find_placement("deposits");
  REQUIRE(desc != nullptr);
  auto recipes = [&](const DepositLayer& p, const scene_gen::Site* site, u64& made) {
    c.site = site;
    std::string error;
    void* state = nullptr;
    const u64 before = deposit_plans_made();
    REQUIRE_MESSAGE(desc->open(schema::to_json(p), c, &state, &error), error);
    made = deposit_plans_made() - before;
    scene_gen::Placements whole;
    CHECK(desc->expand(state, c, whole, &error));
    desc->close(state);
    std::string all;
    for (const auto& mesh : whole.meshes)
      all += mesh.recipe;
    return all;
  };
  DepositLayer p = layer();
  p.seed = 19301;
  p.climate = climate();
  p.climate->temperature_c = 3;
  p.climate->aspect_c = 6;
  u64 made = 0;
  const std::string sun = recipes(p, &north, made);
  CHECK(made == 1);
  const std::string shade = recipes(p, &south, made);
  CHECK(made == 1);
  REQUIRE_FALSE(shade.empty());
  CHECK(sun != shade);
  // Without a climate the latitude is nothing to the layer: one plan, the same recipes.
  p.climate.reset();
  const std::string plain = recipes(p, &north, made);
  CHECK(made == 1);
  CHECK(recipes(p, &south, made) == plain);
  CHECK(made == 0);
}

TEST_CASE("deposits: a layer written before the climate reads as one without, and one with it back") {
  DepositLayer p = layer();
  JsonValue json = schema::to_json(p);
  REQUIRE(json.is_object());
  json.as_object().erase(std::string("climate"));
  DepositLayer read;
  schema::ReadContext old;
  REQUIRE(schema::from_json_versioned(read, json, 4, old));
  CHECK_FALSE(read.climate.has_value());
  p.climate = climate();
  p.climate->datum_m = 125.5;
  schema::ReadContext now;
  REQUIRE(schema::from_json(read, schema::to_json(p), now));
  REQUIRE(read.climate.has_value());
  CHECK(read.climate->datum_m == 125.5);
  CHECK(read.climate->outside == .25f);
}
