// The spaces under a terrain (terrain_spaces.h; docs/subsystems/terrain.md, "Spaces under the
// ground"; roadmap W323): what is inside one to the millimetre, the bins against a list of them,
// the water each names, and what is refused with a sentence.
#include <domain/scene_gen/terrain_spaces.h>

#include <doctest/doctest.h>

#include <algorithm>
#include <limits>
#include <span>
#include <string>
#include <utility>

using namespace engine;
using namespace engine::scene_gen;

namespace {

// A corner in whole millimetres, which is what the test's points are counted in too.
struct Corner {
  i64 x = 0;
  i64 z = 0;
};

f64 metres(i64 mm) { return static_cast<f64>(mm) / 1000.0; }

// An L: a 10 m square less its (4, 4) to (10, 10) quarter, so one corner is concave.
constexpr Corner k_ell[6] = {{0, 0}, {10000, 0}, {10000, 4000}, {4000, 4000}, {4000, 10000},
                             {0, 10000}};

scene::TerrainSpace prism(std::span<const Corner> corners, Corner at, f64 floor_m, f64 roof_m,
                          const char* name = "room") {
  scene::TerrainSpace space;
  space.name = name;
  for (const Corner& c : corners)
    space.polygon.push_back(WorldPos{metres(at.x + c.x), 0.0, metres(at.z + c.z)});
  space.floor_m = floor_m;
  space.roof_m = roof_m;
  return space;
}

// A square of `side` millimetres with its low corner at `at`.
scene::TerrainSpace box(Corner at, i64 side, f64 floor_m, f64 roof_m, const char* name = "box") {
  const Corner corners[4] = {{0, 0}, {side, 0}, {side, side}, {0, side}};
  return prism(corners, at, floor_m, roof_m, name);
}

scene::WaterBody pond(const char* name, f64 x, f64 z, f32 radius) {
  scene::WaterBody body;
  body.name = name;
  scene::WaterCircle circle;
  circle.center = WorldPos{x, 0.0, z};
  circle.radius_m = radius;
  body.shape.circle = circle;
  return body;
}

}  // namespace

TEST_CASE(
    "scene_gen: a point inside a declared space is under it, and on its edges and outside it is "
    "not") {
  constexpr f64 k_floor = -14.0, k_roof = -9.0, k_mid = -11.5;
  // By the origin and 420 km out, wound either way: the same answers at the same millimetres.
  for (const Corner at : {Corner{0, 0}, Corner{420000000, -77000000}}) {
    for (const bool reversed : {false, true}) {
      CAPTURE(at.x);
      CAPTURE(reversed);
      scene::TerrainSpace space = prism(k_ell, at, k_floor, k_roof);
      if (reversed) std::reverse(space.polygon.begin(), space.polygon.end());
      TerrainSpaces spaces;
      std::string error;
      REQUIRE_MESSAGE(spaces.build({&space, 1}, {}, &error), error);
      CHECK_FALSE(spaces.empty());
      CHECK(spaces.count() == 1u);
      const auto in = [&](i64 x, i64 z, f64 y) {
        return spaces.contains(WorldPos{metres(at.x + x), y, metres(at.z + z)});
      };
      // Every point of a 250 mm lattice over the L and past it, corners and edges among them:
      // strictly inside by the L's own arithmetic, in integers.
      u32 wrong = 0, inside = 0;
      for (i64 z = -1000; z <= 11000; z += 250) {
        for (i64 x = -1000; x <= 11000; x += 250) {
          const bool expected =
              x > 0 && z > 0 && ((x < 10000 && z < 4000) || (x < 4000 && z < 10000));
          inside += expected ? 1u : 0u;
          wrong += in(x, z, k_mid) != expected ? 1u : 0u;
        }
      }
      CHECK(inside > 900u);
      CHECK(wrong == 0u);
      // Every corner and every edge's middle is outside, and a millimetre either side of the two
      // edges at the concave corner is what it is.
      for (u32 k = 0; k < 6; ++k) {
        const Corner a = k_ell[k], b = k_ell[(k + 1) % 6];
        CAPTURE(k);
        CHECK_FALSE(in(a.x, a.z, k_mid));
        CHECK_FALSE(in((a.x + b.x) / 2, (a.z + b.z) / 2, k_mid));
      }
      CHECK(in(3999, 7000, k_mid));
      CHECK_FALSE(in(4001, 7000, k_mid));
      CHECK(in(7000, 3999, k_mid));
      CHECK_FALSE(in(7000, 4001, k_mid));
      CHECK(in(3999, 3999, k_mid));
      CHECK(in(1, 1, k_mid));
      CHECK_FALSE(in(-1, 1, k_mid));
      // The heights: the floor and the roof are in it, a millimetre past each is not.
      CHECK(in(2000, 2000, k_floor));
      CHECK(in(2000, 2000, k_roof));
      CHECK_FALSE(in(2000, 2000, k_floor - 0.001));
      CHECK_FALSE(in(2000, 2000, k_roof + 0.001));
      CHECK_FALSE(in(2000, 2000, 0.0));
    }
  }
}

// An edge is outside, so rooms declared wall to wall leave the wall's own line under the street: a
// walker crossing it has the heightfield for a ground wherever a tick lands there. A decimetre of
// overlap closes it, which is what the schema and terrain.md ask of the author.
TEST_CASE("scene_gen: declared spaces that only share an edge leave it out, overlapping ones not") {
  const auto left_out = [](i64 second_x) {
    const scene::TerrainSpace two[2] = {box({0, 0}, 10000, -8.0, -2.0, "hall"),
                                        box({second_x, 0}, 10000, -8.0, -2.0, "tunnel")};
    TerrainSpaces spaces;
    std::string error;
    REQUIRE_MESSAGE(spaces.build(two, {}, &error), error);
    u32 out = 0;
    for (i64 x = 9000; x <= 11000; ++x)
      out += spaces.contains(WorldPos{metres(x), -7.0, 5.0}) ? 0u : 1u;
    return out;
  };
  CHECK(left_out(10000) == 1u);  // the shared edge's own millimetre
  CHECK(left_out(9900) == 0u);
}

TEST_CASE("scene_gen: a set with no space is asked nothing, and one with some asks a bin once") {
  const TerrainSpaces none;
  u32 bins = 0;
  CHECK(none.empty());
  CHECK_FALSE(none.contains(WorldPos{1.0, -1.0, 1.0}, &bins));
  CHECK(bins == 0u);
  CHECK_FALSE(none.roofs(1.0, 1.0, -1.0));
  CHECK_FALSE(none.names_body(WorldPos{1.0, -1.0, 1.0}, "sump"));
  // Built from an empty list, the same.
  TerrainSpaces built;
  REQUIRE(built.build({}, {}));
  CHECK(built.empty());
  CHECK_FALSE(built.contains(WorldPos{1.0, -1.0, 1.0}, &bins));
  CHECK(bins == 0u);
  // One space: a point past its bounds, or not a number, looks up nothing; one near it, one bin.
  const scene::TerrainSpace room = box({0, 0}, 8000, -5.0, -2.0);
  REQUIRE(built.build({&room, 1}, {}));
  const f64 nan = std::numeric_limits<f64>::quiet_NaN();
  CHECK_FALSE(built.contains(WorldPos{500.0, -3.0, 4.0}, &bins));
  CHECK_FALSE(built.contains(WorldPos{4.0, 30.0, 4.0}, &bins));
  CHECK_FALSE(built.contains(WorldPos{nan, -3.0, 4.0}, &bins));
  CHECK_FALSE(built.contains(WorldPos{4.0, nan, 4.0}, &bins));
  CHECK(bins == 0u);
  CHECK(built.contains(WorldPos{4.0, -3.0, 4.0}, &bins));
  CHECK(bins == 1u);
}

TEST_CASE("scene_gen: many spaces answer as a list of them does, the first in the scene's order") {
  // Rooms of 6 to 20 m on a 23 m pitch across the 64 m cells and across the origin, two levels of
  // them overlapping by 3 m in plan, and a mine 5 km a side under them all, which no bin holds.
  Vector<scene::TerrainSpace> list;
  for (i64 j = -6; j < 6; ++j) {
    for (i64 i = -6; i < 6; ++i) {
      const i64 side = 6000 + ((i * 7 + j * 13) % 8 + 8) % 8 * 2000;
      list.push_back(box({i * 23000 + 170, j * 23000 - 410}, side, -6.0, -2.0, "upper"));
      list.push_back(box({i * 23000 + 3170, j * 23000 - 3410}, side, -9.0, -5.0, "lower"));
    }
  }
  list.push_back(box({-2500000, -2500000}, 5000000, -400.0, -8.0, "mine"));
  TerrainSpaces spaces;
  std::string error;
  REQUIRE_MESSAGE(spaces.build({list.data(), list.size()}, {}, &error), error);
  REQUIRE(spaces.count() == list.size());
  u32 wrong = 0, held = 0, asked = 0, bins = 0;
  for (i64 z = -170000; z <= 170000; z += 4730) {
    for (i64 x = -170000; x <= 170000; x += 5310) {
      for (const f64 y : {-300.0, -8.5, -5.5, -3.0, -2.0}) {
        u32 expected = TerrainSpaces::k_none;
        for (u32 k = 0; k < list.size() && expected == TerrainSpaces::k_none; ++k) {
          const scene::TerrainSpace& s = list[k];
          const WorldPos lo = s.polygon[0], hi = s.polygon[2];
          if (metres(x) > lo.x && metres(x) < hi.x && metres(z) > lo.z && metres(z) < hi.z &&
              y >= s.floor_m && y <= s.roof_m)
            expected = k;
        }
        ++asked;
        held += expected != TerrainSpaces::k_none ? 1u : 0u;
        wrong += spaces.find(WorldPos{metres(x), y, metres(z)}, &bins) != expected ? 1u : 0u;
      }
    }
  }
  MESSAGE(asked << " points, " << held << " in a space, " << bins << " bins looked up");
  CHECK(wrong == 0u);
  CHECK(held > asked / 4u);
  CHECK(held < asked);
  CHECK(bins == asked);  // every point is inside the mine's bounds, and is one look-up
  CHECK(std::string(spaces.name(list.size() - 1u)) == "mine");
}

TEST_CASE("scene_gen: a space's water is the bodies it names, and overlapping ones share them") {
  const scene::WaterBody water[3] = {pond("lake", 5.0, 5.0, 40.0f), pond("sump", 3.0, 3.0, 1.0f),
                                     pond("far", 900.0, 0.0, 5.0f)};
  scene::TerrainSpace two[2] = {box({0, 0}, 10000, -8.0, -2.0, "dry"),
                                box({0, 0}, 5000, -8.0, -2.0, "pit")};
  two[1].water.push_back("sump");
  TerrainSpaces spaces;
  std::string error;
  REQUIRE_MESSAGE(spaces.build(two, water, &error), error);
  CHECK(spaces.names_body(WorldPos{3.0, -7.0, 3.0}, "sump"));  // in both, and one names it
  CHECK_FALSE(spaces.names_body(WorldPos{3.0, -7.0, 3.0}, "lake"));
  CHECK_FALSE(spaces.names_body(WorldPos{8.0, -7.0, 8.0}, "sump"));  // in the dry one alone
  CHECK_FALSE(spaces.names_body(WorldPos{3.0, 1.0, 3.0}, "sump"));   // over the roof
  // A footprint wholly inside a body's outline, and a body wholly inside a footprint, both reach.
  two[0].water.push_back("lake");
  CHECK_MESSAGE(spaces.build(two, water, &error), error);
  // An open body's shore is the ground's to say: its outline is not held to reaching.
  scene::WaterBody sea = pond("sea", 900.0, 0.0, 5.0f);
  sea.open = true;
  two[0].water[0] = "sea";
  two[1].water.clear();
  CHECK_MESSAGE(spaces.build(two, {&sea, 1}, &error), error);
}

TEST_CASE("scene_gen: what stands under a space's roof is asked by its middle and its top") {
  const scene::TerrainSpace room = box({0, 0}, 10000, -8.0, -2.0);
  TerrainSpaces spaces;
  REQUIRE(spaces.build({&room, 1}, {}));
  CHECK(spaces.roofs(5.0, 5.0, -3.0));
  CHECK(spaces.roofs(5.0, 5.0, -2.0));   // the ceiling's own slab, its top at the roof
  CHECK(spaces.roofs(5.0, 5.0, -20.0));  // a footing under the floor
  CHECK_FALSE(spaces.roofs(5.0, 5.0, -1.999));
  CHECK_FALSE(spaces.roofs(11.0, 5.0, -3.0));
}

TEST_CASE("scene_gen: a malformed space is refused, naming it, and leaves none") {
  const scene::WaterBody water[2] = {pond("lake", 5.0, 5.0, 40.0f), pond("far", 900.0, 0.0, 5.0f)};
  const scene::TerrainSpace good = box({0, 0}, 10000, -8.0, -2.0, "hall");
  const f64 nan = std::numeric_limits<f64>::quiet_NaN();
  const f64 inf = std::numeric_limits<f64>::infinity();
  struct Bad {
    scene::TerrainSpace space;
    const char* says;
  };
  Vector<Bad> bad;
  const auto add = [&](const char* says) -> scene::TerrainSpace& {
    bad.push_back(Bad{good, says});
    return bad.back().space;
  };
  add("fewer than three points").polygon.resize(2);
  add("fewer than three points").polygon.clear();
  {
    scene::TerrainSpace& bow = add("crosses itself");
    std::swap(bow.polygon[1], bow.polygon[2]);
  }
  add("repeats a point").polygon.push_back(good.polygon[1]);
  add("not a number").polygon[2].x = nan;
  add("outside the world").polygon[1].x = 1.0e15;
  add("floor_m is not under its roof_m").roof_m = -8.0;
  add("floor_m is not under its roof_m").roof_m = -9.0;
  add("not a height in the world").floor_m = nan;
  add("not a height in the world").roof_m = inf;
  {
    scene::TerrainSpace& wide = add("2000 km across");
    wide.polygon[1].x = 3.0e6;
    wide.polygon[2].x = 3.0e6;
  }
  {
    // Ten metres by one millimetre: a simple polygon with an area, and no point strictly inside.
    scene::TerrainSpace& thin = add("under two millimetres across");
    thin.polygon[2].z = metres(1);
    thin.polygon[3].z = metres(1);
  }
  {
    // Three points on a line: no area.
    scene::TerrainSpace& line = add("folds back on itself");
    line.polygon.resize(3);
    line.polygon[1] = WorldPos{5.0, 0.0, 0.0};
    line.polygon[2] = WorldPos{10.0, 0.0, 0.0};
  }
  add("which the scene does not have").water.push_back("sump");
  add("which the scene does not have").water.push_back("");
  add("does not reach the space's polygon").water.push_back("far");
  for (const Bad& b : bad) {
    INFO(std::string(b.says));
    const scene::TerrainSpace list[2] = {box({50000, 0}, 4000, -8.0, -2.0, "first"), b.space};
    TerrainSpaces spaces;
    std::string error;
    CHECK_FALSE(spaces.build(list, water, &error));
    MESSAGE(error);
    CHECK(error.find("terrain space 1 (\"hall\")") != std::string::npos);
    CHECK(error.find(b.says) != std::string::npos);
    CHECK(spaces.empty());  // not the first alone
    CHECK_FALSE(spaces.contains(WorldPos{51.0, -4.0, 1.0}));
  }
  // One with no name is named by its place in the list.
  scene::TerrainSpace unnamed = good;
  unnamed.name.clear();
  unnamed.roof_m = -8.0;
  TerrainSpaces spaces;
  std::string error;
  CHECK_FALSE(spaces.build({&unnamed, 1}, {}, &error));
  CHECK(error.find("terrain space 0: ") == 0);
}
