// A scene's edge kinds without a device (roadmap W279; docs/subsystems/water_live.md, "An edge's
// kind"): each edge's kind and value reach the domain the step is made from, a value its kind does
// not read is refused, and a scene written before `LiveWater` version 4 reads its open flags
// through the scene's one grammar as `Open` for true and a `Wall` for false.
#include <domain/scene_gen/scene_text.h>
#include <domain/water_state/water_state.h>
#include <systems/water_live/live_water.h>

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <schemas/scene.h>
#include <string>

using namespace engine;

namespace {

// A live block of 0.25 m cells, 2 m by 1 m, on a flat floor at its datum; every edge a wall.
scene::LiveWater edge_block() {
  scene::LiveWater block;
  block.name = "edges";
  block.tier = scene::LiveWaterTier::Live;
  block.origin = WorldPos{0.0, 0.0, 0.0};
  block.size = Vec2{2.0f, 1.0f};
  block.cell_m = 0.25f;
  return block;
}

}  // namespace

TEST_CASE("water_live: a scene's edge kinds and their values reach the domain") {
  scene::LiveWater block = edge_block();
  block.west.kind = scene::LiveWaterEdgeKind::Outflow;
  block.east.kind = scene::LiveWaterEdgeKind::Flux;
  block.east.discharge_m3s = 0.4f;
  block.south.kind = scene::LiveWaterEdgeKind::Stage;
  block.south.level_m = 112.5;
  block.north.kind = scene::LiveWaterEdgeKind::Critical;
  water_live::DomainDesc d;
  std::string error;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error), error);
  CHECK(d.edges.west == water_state::Edge::outflow);
  CHECK(d.edges.east == water_state::Edge::flux);
  CHECK(d.edges.south == water_state::Edge::stage);
  CHECK(d.edges.north == water_state::Edge::critical);
  CHECK(d.edge_discharge_m3s[water_live::k_edge_east] == static_cast<f64>(0.4f));
  CHECK(d.edge_level_m[water_live::k_edge_south] == 112.5);
  CHECK(d.edge_discharge_m3s[water_live::k_edge_west] == 0.0);
  CHECK(d.edge_level_m[water_live::k_edge_north] == 0.0);
  // Open and a wall, the two version 2 could name.
  block = edge_block();
  block.east.kind = scene::LiveWaterEdgeKind::Open;
  REQUIRE_MESSAGE(water_live::domain_from_block(block, d, &error), error);
  CHECK(d.edges.east == water_state::Edge::open);
  CHECK(d.edges.west == water_state::Edge::closed);
}

TEST_CASE("water_live: an edge's value its kind does not read is refused") {
  water_live::DomainDesc d;
  std::string error;
  scene::LiveWater block = edge_block();
  block.east.kind = scene::LiveWaterEdgeKind::Flux;
  block.east.discharge_m3s = -0.1f;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK_MESSAGE(
      error.find("live_water.east.discharge_m3s must be a finite discharge") != std::string::npos,
      error);
  block = edge_block();
  block.south.kind = scene::LiveWaterEdgeKind::Stage;
  block.south.discharge_m3s = 0.1f;  // a stage edge reads a level, not a discharge
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK_MESSAGE(
      error.find("live_water.south.discharge_m3s is read only by a Flux edge") != std::string::npos,
      error);
  block = edge_block();
  block.north.kind = scene::LiveWaterEdgeKind::Outflow;
  block.north.level_m = 3.0;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK_MESSAGE(
      error.find("live_water.north.level_m is read only by a Stage edge") != std::string::npos,
      error);
  block = edge_block();
  block.west.kind = scene::LiveWaterEdgeKind::Stage;
  block.west.level_m = std::numeric_limits<f64>::quiet_NaN();
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK_MESSAGE(
      error.find("live_water.west.level_m must be a finite world height") != std::string::npos,
      error);
}

TEST_CASE("water_live: a scene's open flags before version 4 read as Open and as a wall") {
  // A scene stores no version: an area that names `open_<side>` was written before version 4, and
  // the scene's one grammar reads true as `Open` and false as a `Wall` (scene_gen/scene_text.cpp).
  scene::Scene s;
  std::string error;
  REQUIRE_MESSAGE(scene_gen::read_scene_text(
                      R"({"live_water": [{"name": "a", "origin": [0, 0, 0], "size": [2, 1],
                         "open_east": true, "open_west": false},
                        {"name": "b", "origin": [4, 0, 0], "size": [2, 1],
                         "north": {"kind": "Outflow"}}]})",
                      "flags.json", scene_gen::SceneTextOptions{}, s, error),
                  error);
  REQUIRE(s.live_water.size() == 2);
  CHECK(s.live_water[0].east.kind == scene::LiveWaterEdgeKind::Open);
  CHECK(s.live_water[0].west.kind == scene::LiveWaterEdgeKind::Wall);
  CHECK(s.live_water[0].south.kind == scene::LiveWaterEdgeKind::Wall);
  CHECK(s.live_water[0].north.kind == scene::LiveWaterEdgeKind::Wall);
  CHECK(s.live_water[1].north.kind == scene::LiveWaterEdgeKind::Outflow);
  // Version 15's one object, read as a list of one, takes its flags the same way.
  scene::Scene one;
  REQUIRE_MESSAGE(
      scene_gen::read_scene_text(
          R"({"live_water": {"name": "a", "origin": [0, 0, 0], "size": [2, 1], "open_north": true}})",
          "one.json", scene_gen::SceneTextOptions{}, one, error),
      error);
  REQUIRE(one.live_water.size() == 1);
  CHECK(one.live_water[0].north.kind == scene::LiveWaterEdgeKind::Open);
  // A side named both ways, or a flag that is not a bool, is refused naming the key.
  scene::Scene refused;
  CHECK_FALSE(scene_gen::read_scene_text(
      R"({"live_water": [{"name": "a", "open_east": true, "east": {"kind": "Flux"}}]})",
      "twice.json", scene_gen::SceneTextOptions{}, refused, error));
  CHECK_MESSAGE(error.find("live_water[0].open_east: names its edge twice") != std::string::npos,
                error);
  CHECK_FALSE(scene_gen::read_scene_text(R"({"live_water": [{"name": "a", "open_east": 1}]})",
                                         "number.json", scene_gen::SceneTextOptions{}, refused,
                                         error));
  CHECK_MESSAGE(error.find("live_water[0].open_east: expected a bool") != std::string::npos, error);
}

TEST_CASE("water_live: an edge kind the step does not have is refused, by name and by number") {
  // The schema reads an enumerator by its number as well as its name and takes any byte; the
  // grammar refuses a number past the last kind and a name not among them, naming the key and
  // what was written. A number in range reads as that kind.
  scene::Scene s;
  std::string error;
  CHECK_FALSE(
      scene_gen::read_scene_text(R"({"live_water": [{"name": "a", "north": {"kind": "Outlet"}}]})",
                                 "name.json", scene_gen::SceneTextOptions{}, s, error));
  CHECK_MESSAGE(
      error.find("live_water[0].north.kind: unknown edge kind 'Outlet'") != std::string::npos,
      error);
  CHECK_MESSAGE(error.find("Wall, Open, Outflow, Flux, Stage, Critical") != std::string::npos,
                error);
  CHECK_FALSE(scene_gen::read_scene_text(R"({"live_water": [{"name": "a", "west": {"kind": 9}}]})",
                                         "number.json", scene_gen::SceneTextOptions{}, s, error));
  CHECK_MESSAGE(
      error.find("live_water[0].west.kind: edge kind 9 is not one of 0 to 5") != std::string::npos,
      error);
  scene::Scene by_number;
  REQUIRE_MESSAGE(
      scene_gen::read_scene_text(R"({"live_water": [{"name": "a", "west": {"kind": 2}}]})",
                                 "two.json", scene_gen::SceneTextOptions{}, by_number, error),
      error);
  REQUIRE(by_number.live_water.size() == 1);
  CHECK(by_number.live_water[0].west.kind == scene::LiveWaterEdgeKind::Outflow);
  // A block made in code is held to the same kinds.
  scene::LiveWater block = edge_block();
  block.south.kind = static_cast<scene::LiveWaterEdgeKind>(9);
  water_live::DomainDesc d;
  CHECK_FALSE(water_live::domain_from_block(block, d, &error));
  CHECK_MESSAGE(error.find("live_water.south.kind 9 is not an edge kind") != std::string::npos,
                error);
}
