// The wind at a place (wind_place.h, W215; docs/subsystems/gfx.md, "The wind at a place"): the
// sampler's sector blend, its height blend and its edges, the area mean a water body reads, and the
// builders' registry. No device.
#include <domain/gfx/wind_place.h>

#include <doctest/doctest.h>

#include <cmath>

using namespace engine;
using namespace engine::gfx;

namespace {

// A tile of 4 by 4 cells of 4 m from (-8, -8) m, every cell and sector open, the blending
// height 10.
WindFieldTile open_tile() {
  WindFieldTile t;
  t.corner_x_mm = -8000;
  t.corner_z_mm = -8000;
  t.nx = 4;
  t.nz = 4;
  t.cell_m = 4.0f;
  t.layers_m.push_back(2.0f);
  t.cells.resize(16 * k_wind_place_sectors, WindCell{});
  t.blend_m.resize(16, u8{10});
  return t;
}

Vec2 unit_deg(f64 deg) {
  const f64 a = deg * 3.14159265358979323846 / 180.0;
  return Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))};
}

}  // namespace

TEST_CASE("wind_place: an empty view and a place outside every tile read the free wind") {
  const WindFieldView none;
  const WindResponse r = wind_response(none, Vec2{1.0f, 0.0f}, WorldPos{0, 2, 0}, 2.0);
  CHECK_FALSE(r.inside);
  CHECK(r.along == 1.0);
  CHECK(r.across == 0.0);
  const WindFieldTile t = open_tile();
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  CHECK_FALSE(wind_response(view, Vec2{1.0f, 0.0f}, WorldPos{9.0, 2.0, 0.0}, 2.0).inside);
  CHECK(wind_response(view, Vec2{1.0f, 0.0f}, WorldPos{7.9, 2.0, -7.9}, 2.0).inside);
}

// Open air between two sectors: the plain blend of two unit responses 22.5 degrees apart loses
// 1.9 % at the middle (the design page); the renormalised one reads 1, along the wind, everywhere.
TEST_CASE("wind_place: open air reads the free wind at every direction, between sectors too") {
  const WindFieldTile t = open_tile();
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  f64 worst = 0.0;
  for (u32 n = 0; n < 720; ++n) {
    const WindResponse r =
        wind_response(view, unit_deg(0.5 * static_cast<f64>(n)), WorldPos{1.0, 2.0, 1.0}, 2.0);
    REQUIRE(r.inside);
    worst = std::max(worst, std::fabs(r.along - 1.0) + std::fabs(r.across));
  }
  CHECK(worst < 1.0e-6);
}

// A cell whose sector 0 holds a turned, slowed response: read at sector 0's centre, it is that;
// at sector 1's it is the open air; between them a blend, and turned with the wind: the response
// is the place's to a wind from its direction, so the calm a sector holds moves with the wind.
TEST_CASE("wind_place: a sector's response is read at its centre and blended to the next") {
  WindFieldTile t = open_tile();
  for (u32 c = 0; c < 16; ++c)
    t.cells[c * k_wind_place_sectors + 0] = WindCell{8, 4, 0, 96};  // 0.25 along, 0.125 across
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  const WorldPos at{0.0, 2.0, 0.0};
  const WindResponse r0 = wind_response(view, unit_deg(0.0), at, 2.0);
  CHECK(r0.along == doctest::Approx(0.25));
  CHECK(r0.across == doctest::Approx(0.125));
  CHECK(r0.turbulence == doctest::Approx(1.5));
  const WindResponse r1 = wind_response(view, unit_deg(22.5), at, 2.0);
  CHECK(r1.along == doctest::Approx(1.0));
  CHECK(r1.turbulence == doctest::Approx(1.0));
  const WindResponse mid = wind_response(view, unit_deg(11.25), at, 2.0);
  CHECK(mid.along > 0.25);
  CHECK(mid.along < 1.0);
  CHECK(mid.turbulence == doctest::Approx(1.25));
  // The sector below 0 (sector 15) is open: the calm is sector 0's alone.
  CHECK(wind_response(view, unit_deg(-22.5), at, 2.0).along == doctest::Approx(1.0));
}

// Above a cell's blending height the response goes to the free wind's by twice it.
TEST_CASE("wind_place: above twice the blending height a place reads the free wind") {
  WindFieldTile t = open_tile();
  for (u32 c = 0; c < 16; ++c)
    t.cells[c * k_wind_place_sectors] = WindCell{0, 0, 0, 64};
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  const WorldPos at{0.0, 0.0, 0.0};
  CHECK(wind_response(view, unit_deg(0.0), at, 8.0).along == doctest::Approx(0.0));
  CHECK(wind_response(view, unit_deg(0.0), at, 15.0).along == doctest::Approx(0.5));
  CHECK(wind_response(view, unit_deg(0.0), at, 25.0).along == doctest::Approx(1.0));
}

// A water body's mean: the root of the mean square, so half a pool in a calm and half in the open
// reads 1/sqrt(2) of the open wind, not a half.
TEST_CASE("wind_place: an area's speed is the root of its mean square") {
  WindFieldTile t = open_tile();
  for (u32 k = 0; k < 4; ++k)
    for (u32 i = 0; i < 2; ++i)
      for (u32 s = 0; s < k_wind_place_sectors; ++s)
        t.cells[(k * 4 + i) * k_wind_place_sectors + s] = WindCell{0, 0, 0, 64};
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  const WindAreaResponse a = wind_area_response(view, unit_deg(0.0), -8.0, -8.0, 8.0, 8.0, 1.0);
  CHECK(a.inside);
  // The bilinear read is cell-centred: of the four columns sampled, the two inner ones blend.
  CHECK(a.speed > 0.5);
  CHECK(a.speed < 0.8);
  CHECK(a.along < a.speed);
  CHECK(wind_area_response(WindFieldView{}, unit_deg(0.0), 0, 0, 1, 1, 1.0).speed == 1.0);
}

// A sea far larger than the tile (the Toronto shape, a city on a lake): only the tile's share is
// sampled, on a lattice of at most `k_wind_area_samples_side` a side, and the rest reads the free
// wind with no sample taken. Unclipped and unbounded it was 5000 x 5000 responses a frame.
TEST_CASE("wind_place: a body larger than the tile samples the tile's share, at most the bound") {
  WindFieldTile t;
  t.nx = 64;
  t.nz = 64;
  t.cell_m = 16.0f;
  t.layers_m.push_back(2.0f);
  t.cells.resize(64 * 64 * k_wind_place_sectors, WindCell{0, 0, 0, 64});  // calm everywhere
  t.blend_m.resize(64 * 64, u8{10});
  const WindFieldView view{std::span<const WindFieldTile>(&t, 1)};
  const WindAreaResponse a =
      wind_area_response(view, unit_deg(0.0), -10000.0, -10000.0, 10000.0, 10000.0, 1.0);
  const u32 side = k_wind_area_samples_side;
  CHECK(a.inside);
  CHECK(a.samples <= side * side);
  // The tile's 1024 m square of a 20 km one is calm; everything else is the free wind.
  const f64 share = (1024.0 * 1024.0) / (20000.0 * 20000.0);
  CHECK(a.along == doctest::Approx(1.0 - share).epsilon(1e-12));
  CHECK(a.across == doctest::Approx(0.0));
  CHECK(a.speed == doctest::Approx(std::sqrt(1.0 - share)).epsilon(1e-12));
  // A body wholly outside the tile takes no sample and reads the free wind.
  const WindAreaResponse out = wind_area_response(view, unit_deg(0.0), 2000, 2000, 3000, 3000, 1.0);
  CHECK_FALSE(out.inside);
  CHECK(out.samples == 0u);
  CHECK(out.speed == 1.0);
}

TEST_CASE("wind_place: the builders' registry refuses a nameless one and a second of a name") {
  auto build = [](const WindFieldBuildDesc&, WindFieldTile&, WindFieldBuildReport*, std::string*) {
    return true;
  };
  CHECK_FALSE(add_wind_field_builder(WindFieldBuilder{nullptr, +build}));
  CHECK_FALSE(add_wind_field_builder(WindFieldBuilder{"wind-place-test", nullptr}));
  CHECK(add_wind_field_builder(WindFieldBuilder{"wind-place-test", +build}));
  CHECK_FALSE(add_wind_field_builder(WindFieldBuilder{"wind-place-test", +build}));
  CHECK(find_wind_field_builder("wind-place-test") != nullptr);
  CHECK(find_wind_field_builder("no such builder") == nullptr);
  CHECK(wind_turned(Vec2{1.0f, 0.0f}, 0.0, 2.0).y == doctest::Approx(1.0));
}

// **Across a seam between two tiles** (W271; wind_field.md, "A field over a city"): two tiles of
// one lattice side by side, the first calm (0.25 along) and the second stirring (0.75). Between the
// last cell centre of the first and the first of the second the sampler reads the two, so the seam
// itself reads their middle and a quarter cell either side reads the blend there, as two cells of
// one tile would; the second tile alone clamps at its edge, as one tile always has. Without the
// neighbour's read the seam steps from 0.25 to 0.75.
TEST_CASE("wind_place: the sampler reads across a seam between two tiles of one lattice") {
  WindFieldTile calm = open_tile();
  calm.corner_x_mm = 0;
  calm.corner_z_mm = 0;
  for (WindCell& c : calm.cells)
    c.along = 8;
  calm.blend_m.clear();
  calm.blend_m.resize(16, u8{0});
  WindFieldTile stirring = calm;
  stirring.corner_x_mm = 16000;
  for (WindCell& c : stirring.cells)
    c.along = 24;
  const WindFieldTile both[2] = {calm, stirring};
  const WindFieldView view{std::span<const WindFieldTile>(both, 2)};
  const Vec2 to{1.0f, 0.0f};
  CHECK(wind_response(view, to, WorldPos{16.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.5));
  CHECK(wind_response(view, to, WorldPos{15.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.375));
  CHECK(wind_response(view, to, WorldPos{17.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.625));
  CHECK(wind_response(view, to, WorldPos{12.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.25));
  CHECK(wind_response(view, to, WorldPos{20.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.75));
  // The second tile alone: its edge clamps.
  const WindFieldView alone{std::span<const WindFieldTile>(&stirring, 1)};
  CHECK(wind_response(alone, to, WorldPos{16.0, 2.0, 8.0}, 2.0).along == doctest::Approx(0.75));
  // A tile off the lattice (its corner 1 m over) is not read across: each clamps at its own edge.
  WindFieldTile off = stirring;
  off.corner_x_mm = 17000;
  const WindFieldTile apart[2] = {calm, off};
  const WindFieldView skew{std::span<const WindFieldTile>(apart, 2)};
  CHECK(wind_response(skew, to, WorldPos{15.5, 2.0, 8.0}, 2.0).along == doctest::Approx(0.25));
  // Where four tiles meet, each corner of the bilinear read is its own tile's cell, the diagonal
  // neighbour's included: the meeting point reads the four's mean, (0.25 + 0.75 + 0.5 + 0) / 4.
  WindFieldTile north_calm = calm;
  north_calm.corner_z_mm = 16000;
  for (WindCell& c : north_calm.cells)
    c.along = 16;
  WindFieldTile north_still = north_calm;
  north_still.corner_x_mm = 16000;
  for (WindCell& c : north_still.cells)
    c.along = 0;
  const WindFieldTile four[4] = {calm, stirring, north_calm, north_still};
  const WindFieldView corner{std::span<const WindFieldTile>(four, 4)};
  CHECK(wind_response(corner, to, WorldPos{16.0, 2.0, 16.0}, 2.0).along == doctest::Approx(0.375));
  // The outer edge of a field of several tiles, where no tile stands: it clamps, as one tile does.
  CHECK(wind_response(corner, to, WorldPos{0.5, 2.0, 8.0}, 2.0).along == doctest::Approx(0.25));
}
