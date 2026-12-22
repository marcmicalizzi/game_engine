// A named plan made over a sea that is not there (roadmap W383; docs/subsystems/channels.md, "One
// plan"): a valley into a closed basin below the level of a sea it is not joined to. The plan made
// with the sea in every hollow is taken by a scene that holds none of it to its reach, and refused,
// with the option to make it again with, by one that does; the plan made with the mask is taken;
// and nothing is refused where the mask is of another ground, where no water is handed, or where a
// lake of the scene stands in the basin at the sea's own level.
#include <domain/channels/channels.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::channels;

namespace {

// The floor along x = 128 m falls 5 % to the level at z = 100.3, on to two metres under it at
// z = 50, and stands two over it again at z = 0; the sides rise 15 %. West of the plan's region,
// a pit three metres deep: the sea's.
f64 basin_valley(const void*, i64 x_mm, i64 z_mm) noexcept {
  const f64 x = static_cast<f64>(x_mm) / 1000.0, z = static_cast<f64>(z_mm) / 1000.0;
  if (x > -80 && x < -40 && z > -40 && z < 40) return -3;
  const f64 bed = z >= 100.3 ? .05 * (z - 100.3)
                             : (z >= 50 ? -.04 * (100.3 - z) : -.04 * 50.3 + .08 * (50 - z));
  return bed + .15 * std::abs(x - 128);
}

scene_gen::Ground valley_ground() {
  scene_gen::Ground g;
  g.surface_fn = &basin_valley;
  return g;
}

scene::WaterBody box(const char* name, bool open, f64 x0, f64 z0, f64 x1, f64 z1) {
  scene::WaterBody b;
  b.name = name;
  b.level_m = 0;
  b.open = open;
  for (const auto& [x, z] : std::initializer_list<std::pair<f64, f64>>{
           {x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}})
    b.shape.polygon.push_back(WorldPos{x, 0, z});
  return b;
}
scene::WaterBody sea() { return box("sea", true, -70, -30, -50, 30); }

// The scene's water, the open body held to its reach or not.
void build_water(scene_gen::Exclusion& out, const Vector<scene::WaterBody>& bodies, bool held) {
  std::string error;
  REQUIRE_MESSAGE(out.build({}, {bodies.data(), bodies.size()}, {}, &error), error);
  if (!held) return;
  scene_gen::OpenReach reach;
  scene_gen::OpenReachReport report;
  REQUIRE(scene_gen::build_open_reach(bodies[0], valley_ground(),
                                      scene_gen::open_reach_domain(256.0), {}, nullptr, reach,
                                      &report));
  REQUIRE(report.basins == 1);
  REQUIRE(reach.dry(128, 60));
  out.set_open_reach(std::move(reach));
}

u32 mouths_at(const ChannelNetwork& network, f64 level) {
  u32 count = 0;
  for (const ChannelLink& link : network.links)
    count += link.mouth && std::abs(link.mouth_level - level) < 1e-6 ? 1u : 0u;
  return count;
}

}  // namespace

TEST_CASE("channels: a named plan that ends in a sea its water cannot get to is refused") {
  test::TempDir scratch;
  REQUIRE(scratch.ok());
  const std::string dir = scratch.path();
  std::string plans, error;
  REQUIRE_MESSAGE(derived_dir(dir, dir, plans, error), error);
  Vector<scene::WaterBody> bodies;
  bodies.push_back(sea());
  scene_gen::Exclusion everywhere, held;
  build_water(everywhere, bodies, false);
  build_water(held, bodies, true);

  ChannelLayer layer;
  layer.name = "test";
  layer.region_min = {0, 0};
  layer.region_max = {256, 512};
  scene_gen::Context c;
  c.dir = dir;
  c.ddc = dir;
  c.ground = valley_ground();
  c.tile_size = 64;
  c.world_seed = 7;

  // The two plans: with the sea in the basin a link ends at its level, without it none does.
  ChannelPlan drowned, dry;
  c.exclusion = &everywhere;
  REQUIRE_MESSAGE(ensure_plan(layer, c, plans, drowned, error), error);
  REQUIRE(mouths_at(drowned.network, 0) >= 1);
  c.exclusion = &held;
  REQUIRE_MESSAGE(ensure_plan(layer, c, plans, dry, error), error);
  CHECK(dry.key != drowned.key);
  CHECK(mouths_at(dry.network, 0) == 0);
  CHECK_FALSE(dry.network.links.empty());

  ChannelLayer named = layer;
  named.plan = plan_key_text(drowned.key);
  ChannelPlan read;
  const u64 made = plans_made();
  // The mask empty, as with the switch off: taken as it was.
  c.exclusion = &everywhere;
  CHECK_MESSAGE(ensure_plan(named, c, plans, read, error), error);
  CHECK(read.key == drowned.key);
  // Held: refused, with nothing handed back and the way to make it again.
  c.exclusion = &held;
  CHECK_FALSE(ensure_plan(named, c, plans, read, error));
  MESSAGE(error);
  CHECK(error.find("cannot get to") != std::string::npos);
  CHECK(error.find("--tunable water.open_reach=true") != std::string::npos);
  CHECK(read.network.links.empty());
  // On the ground the edits left, with the uncut one beside it, the mask is of another ground.
  scene_gen::Context cut = c;
  cut.uncut_ground.fn = [](void*, scene_gen::Ground& out) {
    out = valley_ground();
    return true;
  };
  CHECK_MESSAGE(ensure_plan(named, cut, plans, read, error), error);
  // No water handed: nothing to ask.
  c.exclusion = nullptr;
  CHECK_MESSAGE(ensure_plan(named, c, plans, read, error), error);

  // The plan made with the mask, named under it.
  named.plan = plan_key_text(dry.key);
  c.exclusion = &held;
  CHECK_MESSAGE(ensure_plan(named, c, plans, read, error), error);
  CHECK(read.key == dry.key);

  // A lake of the scene's own in the dry basin, at the sea's level: the mouths are the lake's.
  bodies.push_back(box("lake", false, 100, 20, 156, 105));
  scene_gen::Exclusion lake;
  build_water(lake, bodies, true);
  named.plan = plan_key_text(drowned.key);
  c.exclusion = &lake;
  CHECK_MESSAGE(ensure_plan(named, c, plans, read, error), error);
  CHECK(plans_made() == made);
}
