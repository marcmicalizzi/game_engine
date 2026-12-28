// The wind street (content/test-scenes/wind-street, W215; gfx.md, "The wind at a place"): the
// fixture read as a file, its declared boxes, its tile built through the wind field capability's
// builder, and what its trees and pools read, held by counts; and a turn of the wind moving the
// calm with it. Here and not in the renderer's tests because the fixture has water, which is this
// capability's; built only where the dunes, the sky and the wind field the scene names are, since
// its read is refused without any one of them (T508). No device.
#include <domain/gfx/wind.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/wind_places.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <cmath>
#include <string>

using namespace engine;
using namespace engine::renderer;
namespace {

struct Fixture {
  SceneDesc desc;
  Vector<gfx::WindFieldBox> boxes;
  WindFieldOptIn opt_in;
  gfx::WindFieldTile tile;
  gfx::WindFieldBuildReport report;
  bool ok = false;
};

// The fixture, read and built once for every case here (a build is a few seconds in msvc-debug).
const Fixture& fixture() {
  static Fixture f = [] {
    Fixture out;
    const std::string path =
        test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/wind-street/scene.json",
                        "content/test-scenes/wind-street/scene.json");
    std::string error;
    if (!read_scene_file(path, out.desc, error)) {
      MESSAGE("wind-street: ", error);
      return out;
    }
    REQUIRE(out.desc.sky.has_value());
    REQUIRE(out.desc.sky->wind.has_value());
    REQUIRE(out.desc.sky->wind->field.has_value());
    REQUIRE(read_scene_wind_field(*out.desc.sky->wind->field, path, out.opt_in, error));
    scene_wind_boxes(out.desc, out.boxes);
    gfx::WindFieldBuildDesc build;
    REQUIRE(scene_wind_tile(std::span<const gfx::WindFieldBox>(out.boxes.data(), out.boxes.size()),
                            out.opt_in, build, &error));
    build.z0_m = static_cast<f64>(out.desc.sky->wind->roughness_m);
    const gfx::WindFieldBuilder* builder = gfx::find_wind_field_builder(out.opt_in.builder);
    REQUIRE(builder != nullptr);
    out.ok = builder->build(build, out.tile, &out.report, &error);
    return out;
  }();
  return f;
}

gfx::WindFieldView view_of(const Fixture& f) {
  return gfx::WindFieldView{std::span<const gfx::WindFieldTile>(&f.tile, 1)};
}

Vec2 unit_deg(f64 deg) {
  const f64 a = deg * gfx::k_wind_pi / 180.0;
  return Vec2{static_cast<f32>(std::cos(a)), static_cast<f32>(std::sin(a))};
}

// A tree's mean sway strength at its crown (6 m, the fixture's crown slice) under a free wind of
// strength 1 blowing to `to`: the trees' rule with its gust term at zero, and where it leans.
f32 sway_at(const gfx::WindFieldView& view, Vec2 to, f64 x, f64 z, Vec2* lean = nullptr) {
  const gfx::WindResponse r = gfx::wind_response(view, to, WorldPos{x, 6.0, z}, 6.0);
  const FloraPlace place{static_cast<f32>(r.along), static_cast<f32>(r.across),
                         static_cast<f32>(r.turbulence)};
  Vec2 here{};
  f32 strength = 0.0f;
  flora_place_wind(place, 1.0f, to, 1.0f, 1.0f, here, strength);
  if (lean != nullptr) *lean = here;
  return strength;
}

// A pool's sea: the area's speed factor times the fixture's 8 m/s, its fetch-limited height.
f64 pool_sea(const gfx::WindFieldView& view, Vec2 to, f64 x, f64 z, f64 r, f64* factor) {
  const gfx::WindAreaResponse a =
      gfx::wind_area_response(view, to, x - r, z - r, x + r, z + r, 0.6);
  if (factor != nullptr) *factor = a.speed;
  gfx::WindDesc w;
  w.kind = gfx::WindKind::fixed;
  w.speed_m_s = 8.0 * a.speed;
  return gfx::sea_state(w, 0.0, 2.0 * r).sea_height_m;
}

}  // namespace

// The fixture's places, held by counts (README.md of the fixture names them): with the wind to +x
// along the street, the lee oak 6 m behind the lone block sways less than the open oak; the street
// oaks lean along the street; the open oak reads the free wind. Each bound is the grounding's
// (docs/experiments/wind-among-obstacles.md) for that place, not the model's value.
TEST_CASE("wind places: the fixture's lee, street and open trees and its two pools") {
  const Fixture& f = fixture();
  REQUIRE(f.ok);
  CHECK(f.boxes.size() == 3u);
  CHECK(f.report.clamped == 0u);
  MESSAGE("wind-street's tile: ", f.tile.nx, " x ", f.tile.nz, " cells of ", f.tile.cell_m, " m, ",
          f.tile.layers_m.size(), " slices, ", f.tile.bytes(), " bytes, ", f.report.cells_solved,
          " cells solved, ", f.report.sweeps_max, " sweeps at most, ", f.report.seconds, " s");
  const gfx::WindFieldView view = view_of(f);
  const Vec2 to = unit_deg(0.0);
  const f32 open = sway_at(view, to, 20.0, -55.0);
  const f32 lee = sway_at(view, to, 86.0, 64.0);
  Vec2 lean{};
  const f32 street = sway_at(view, to, 0.0, 0.0, &lean);
  const gfx::WindResponse lee_r = gfx::wind_response(view, to, WorldPos{86.0, 6.0, 64.0}, 6.0);
  MESSAGE("sway at 6 m over the free wind's: open ", open, ", lee ", lee, " (along ", lee_r.along,
          ", gusts ", lee_r.turbulence, "), street ", street, " leaning (", lean.x, ", ", lean.y,
          ")");
  // The open oak, 27 m off the street's blocks across the wind: the free wind.
  CHECK(static_cast<f64>(open) == doctest::Approx(1.0).epsilon(0.1));
  // The lee: a solid obstacle's near lee is at most 0.70 of the open wind to 10 heights and 0.25 at
  // five (the extension service's fence row), the cavity gustier than the open wind.
  CHECK(lee <= 0.70f * open);
  CHECK(lee_r.turbulence > 1.0);
  // The street along the wind: channelled, so it leans along the street (within 10 degrees).
  CHECK(std::fabs(lean.y) < std::sin(10.0f * 3.14159265f / 180.0f));
  CHECK(street > 0.5f * open);
}

// **The row's open promise** (W215): the lee pool's sea under the open pool's (G-T72: a sheltered
// pool glassy while the open water chops; the fetch is the pool's diameter). The model gives the
// lee pool 1.05 of the open wind, reversed: the pool lies in the lone block's cavity, whose floor
// the reference draws at about the free wind's speed blowing back towards the block (URock's cavity
// profile as read, `-(1 - d/D)(1 - z^2/H^2)^2` of the wind at the roof, over the free wind at 2 m;
// wind_field.md, "Choices that are the engine's"). The grounding gives no number for a
// cavity's floor wind, so neither the model's value nor the promise is judged here: the case is
// committed failing (`may_fail`), its message printing both, and the cavity profile is not retuned
// to pass it. What it waits for: a measured cavity floor (W214's next leg).
TEST_CASE("wind places: the lee pool is calmer than the open pool" * doctest::may_fail()) {
  const Fixture& f = fixture();
  REQUIRE(f.ok);
  const gfx::WindFieldView view = view_of(f);
  const Vec2 to = unit_deg(0.0);
  f64 lee_factor = 0.0, open_factor = 0.0;
  const f64 lee_sea = pool_sea(view, to, 94.0, 58.0, 5.0, &lee_factor);
  const f64 open_sea = pool_sea(view, to, 50.0, -55.0, 5.0, &open_factor);
  MESSAGE("pools: lee speed factor ", lee_factor, " sea ", lee_sea, " m; open ", open_factor,
          " sea ", open_sea, " m");
  CHECK(open_factor == doctest::Approx(1.0).epsilon(0.1));
  CHECK(lee_sea < open_sea);
}

// **The field turns with the wind** (W151's keys, a game's calls): the response is stored by
// direction and the speed only scales it, so turning the free wind a quarter moves the lone block's
// calm off the lee oak (now beside the block, across the wind), and a wind 22.5 degrees off the
// street still runs along it at the street's floor.
TEST_CASE("wind places: a turn of the wind moves the calm with it") {
  const Fixture& f = fixture();
  REQUIRE(f.ok);
  const gfx::WindFieldView view = view_of(f);
  const f32 lee_along = sway_at(view, unit_deg(0.0), 86.0, 64.0);
  const f32 lee_turned = sway_at(view, unit_deg(90.0), 86.0, 64.0);
  Vec2 lean{};
  sway_at(view, unit_deg(22.5), 0.0, 0.0, &lean);
  const f32 off_street = std::fabs(std::atan2(lean.y, lean.x)) * 180.0f / 3.14159265f;
  MESSAGE("the lee oak: ", lee_along, " with the wind along, ", lee_turned,
          " turned a quarter; a wind 22.5 degrees off the street leans the street oak ", off_street,
          " degrees off it");
  CHECK(lee_turned > lee_along);
  CHECK(lee_turned > 0.7f);
  CHECK(off_street < 22.5f);
  // The speed scales a response and never changes it: twice the wind, twice the sway.
  const gfx::WindResponse r = gfx::wind_response(view, unit_deg(0.0), WorldPos{86, 6, 64}, 6.0);
  const FloraPlace place{static_cast<f32>(r.along), static_cast<f32>(r.across),
                         static_cast<f32>(r.turbulence)};
  Vec2 a{}, b{};
  f32 s1 = 0.0f, s2 = 0.0f;
  flora_place_wind(place, 1.0f, unit_deg(0.0), 1.0f, 1.0f, a, s1);
  flora_place_wind(place, 1.0f, unit_deg(0.0), 2.0f, 2.0f, b, s2);
  CHECK(static_cast<f64>(s2) == doctest::Approx(2.0 * static_cast<f64>(s1)));
  CHECK(a.x == b.x);
  CHECK(a.y == b.y);
}
