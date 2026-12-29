// W360 (docs/experiments/live-water-start-body.md, "The plunge"; water.md, "The plunge"): a fall
// whose foot lands at a live domain's edge is drawn as white water on the body that draws the
// domain. Since R266 the pond a live domain starts from has no mesh, so `find_plunges` met no body
// there; the body that draws the domain is a grid body, whose depth map holds the ground at the
// level it was written with and whose water is the state's. So the reader offers a fall to the
// still bodies first and then to a grid body whose drawn rectangle the fall's disc reaches, with no
// level test and no texel test, and the resolve's live arm draws the disc where the state holds
// water, cut by the film's fade over its last 3 cm.
//
// The fall is channel_scene_tests.cpp's spout (a solved description by closed forms: a 5 m drop,
// Rand's foot 3.13 m from the lip, 1.973 m^3/s), moved so its foot stands two cells (0.5 m) west of
// the grid's west edge, where a stream that runs into a live domain ends (water_live.md, "A stream
// that runs in": its last station on the edge's line or at most two cells outside it). The ground
// is flat at the grid's datum, so the scene names nothing git ignores.

#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/resources.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_device.h>
#include <test_temp_dir.h>

#include <cmath>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;
using namespace engine::renderer;

#if ENGINE_WATER_TESTS_DUNES

namespace {

constexpr u32 k_nx = 64;  // the grid: 16 m by 12 m of 0.25 m cells, its corner at (-8, 0, -6)
constexpr u32 k_nz = 48;

// `level`: the grid body's level (the depth map's, not the water's). `shift_x`: metres the spout
// moves along x from where its foot stands 0.5 m west of the grid's west edge (x = -8.5).
// `after_grid`: more bodies for the `water` block, listed after the grid (with a leading comma).
std::string plunge_scene(const std::string& level, f64 shift_x, const std::string& after_grid) {
  const auto x = [shift_x](f64 v) { return std::to_string(v + shift_x); };
  std::string text = R"({
  "format": "engine.scene.v1",
  "name": "live-plunge",
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "live", "level_m": )";
  text += level;
  text += R"(,
    "shape": {"grid": {"corner": [-8, 0, -6], "nx": 64, "nz": 48, "cell_m": 0.25}},
    "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0})";
  text += after_grid;
  text += R"(],
  "water_channels": [{"name": "spout",
    "points": [[)";
  text += x(-23.63) + ", 5.7, 0], [" + x(-11.63) + ", 5.3, 0], [" + x(-8.5) + ", 0.3, 0]],";
  text += R"(
    "width_m": [2, 2, 2], "depth_m": [0.4, 0.4, 0.13], "slope": [0.033, 0.033, 0.033],
    "discharge_m3s": [1.973, 1.973, 1.973], "speed_mps": [2.466, 2.466, 7.59],
    "froude": [1.245, 1.245, 6.72], "wet_left_m": [1, 1, 1], "wet_right_m": [1, 1, 1],
    "flags": [0, 32, 67], "seed": 5}]
}
)";
  return text;
}

bool read_text(const test::TempDir& tmp, const std::string& text, SceneDesc& desc,
               std::string& error) {
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  return read_scene_file(path, desc, error);
}

// The first body's mesh whose shape is (or is not) a grid, or ~0u.
u32 body_mesh(const SceneDesc& desc, bool grid) {
  for (u32 m = 0; m < desc.mesh_info.size(); ++m) {
    if (!desc.mesh_info[m].water || desc.mesh_info[m].water->channel) continue;
    if (desc.mesh_info[m].water->body.shape.grid.has_value() == grid) return m;
  }
  return ~0u;
}

}  // namespace

TEST_CASE("water: a fall whose disc reaches a live grid body is that body's plunge") {
  const test::TempDir tmp("water_live_plunge_read");
  std::string error;
  // The grid's level 1.5 m: the depth map's reference, which any level within its range draws the
  // same water from (water.md, "A body drawn from the live state"), 1.2 m over the foot. The rule
  // before W360 read it as the water's level and refused the fall (`k_plunge_level_m`, a metre),
  // and its texel test met no texel 0.5 m outside the grid: this case is red with the old records.
  SceneDesc desc;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", 0.0, ""), desc, error), error);
  const u32 grid = body_mesh(desc, true);
  REQUIRE(grid != ~0u);
  const SceneWater& live = *desc.mesh_info[grid].water;
  REQUIRE(live.plunges.size() == 1);
  // The foot (-8.5, 0.3, 0) less the grid body's place, the grid's centre (0, 1.5, 0); the radius
  // the 5 m fall over four, the speed the free fall's from rest: the still body's record exactly.
  CHECK(live.plunges[0].at.x == doctest::Approx(-8.5f).epsilon(1e-6));
  CHECK(live.plunges[0].at.y == doctest::Approx(0.0f));
  CHECK(live.plunges[0].radius_m == doctest::Approx(1.25f));
  CHECK(live.plunges[0].speed_m_s == doctest::Approx(std::sqrt(2.0 * 9.81 * 5.0)).epsilon(1e-5));
  // The drawn rectangle is the vertices', half a cell inside the cells' edges: x = -7.875. A disc
  // that stops short of it is not the grid's: the foot at -11.0, 3.125 m off, past 1.25 m.
  SceneDesc beyond;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", -2.5, ""), beyond, error), error);
  const u32 beyond_grid = body_mesh(beyond, true);
  REQUIRE(beyond_grid != ~0u);
  CHECK(beyond.mesh_info[beyond_grid].water->plunges.empty());
  // One whose disc reaches it is: the foot at -9.0, 1.125 m off, inside 1.25 m.
  SceneDesc reaching;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", -0.5, ""), reaching, error), error);
  const u32 reaching_grid = body_mesh(reaching, true);
  REQUIRE(reaching_grid != ~0u);
  CHECK(reaching.mesh_info[reaching_grid].water->plunges.size() == 1u);
}

// **A still pool keeps its plunge whatever the block's order.** A host that draws the start pool
// baked (engine-host, a baked tier, a run whose live domain is refused) has both the pool and the
// grid; the fall lands in the pool (its foot over the pool's water at the pool's level) and its
// disc reaches the grid too. The pool is listed after the grid, so the body loop's first body in
// instance order was the grid: before the still bodies were asked first, the grid took the fall
// and the pool drew none.
TEST_CASE("water: a fall into a still pool stays the pool's when a grid body is listed first") {
  const test::TempDir tmp("water_live_plunge_order");
  std::string error;
  const std::string pool = R"(,
    {"name": "pool", "level_m": 0.3, "shape": {"circle": {"center": [-6, 0, 0], "radius_m": 3}},
     "wind_follow": false, "wave_amplitude_m": 0})";
  SceneDesc desc;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", 0.0, pool), desc, error), error);
  const u32 grid = body_mesh(desc, true);
  const u32 still = body_mesh(desc, false);
  REQUIRE(grid != ~0u);
  REQUIRE(still != ~0u);
  CHECK(grid < still);  // the grid's mesh comes first, as the block lists it
  const SceneWater& pool_water = *desc.mesh_info[still].water;
  REQUIRE(pool_water.plunges.size() == 1);
  // The foot (-8.5, 0.3, 0) from the pool's centre (-6, 0.3, 0).
  CHECK(pool_water.plunges[0].at.x == doctest::Approx(-2.5f).epsilon(1e-6));
  CHECK(desc.mesh_info[grid].water->plunges.empty());
}

namespace {

bool gpu_here() {
  gfx::Device probe;
  std::string why;
  if (!probe.create(renderer_test::device_options(), &why)) {
    MESSAGE("renderer unavailable here: " << why);
    return false;
  }
  const bool atomics = probe.features().buffer_int64_atomics;
  probe.destroy();
  if (!atomics) MESSAGE("no 64-bit buffer atomics here");
  return atomics;
}

f32 luminance(const CapturedFrame& f, u32 p) {
  return 0.2126f * static_cast<f32>(f.color[p * 4 + 0]) +
         0.7152f * static_cast<f32>(f.color[p * 4 + 1]) +
         0.0722f * static_cast<f32>(f.color[p * 4 + 2]);
}

struct PlungeShot {
  CapturedFrame frame;
  u32 grid = ~0u;  // the grid body's instance
};

// The scene at the grid's level 0.4 m, every cell `depth_m` deep over a bed at the datum, seen
// from above the grid's west end, with the grid body's plunges as read or cleared.
void shoot(const gfx::Device& device, const test::TempDir& tmp, f32 depth_m, bool plunges,
           PlungeShot& out) {
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("0.4", 0.0, ""), desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh >= data.mesh_info.size() || !data.mesh_info[mesh].water.has_value()) continue;
    SceneWater& water = *data.mesh_info[mesh].water;
    if (!water.body.shape.grid.has_value()) continue;
    out.grid = i;
    REQUIRE(water.plunges.size() == 1);
    if (!plunges) water.plunges.clear();
  }
  REQUIRE(out.grid != ~0u);
  RenderSettings settings;
  settings.shadows = ShadowMode::Off;  // what is held is the white water, not a shadow on it
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  const std::vector<f32> h(u64{k_nx} * k_nz, depth_m);
  const std::vector<f32> bed(h.size(), 0.0f);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, h.data(), h.size() * sizeof(f32), k_usage, state_buffer, &error),
      error);
  REQUIRE_MESSAGE(
      gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage, bed_buffer, &error),
      error);
  bool ok = false;
  {
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
    REQUIRE(scene.water_live_count() == 1);
    REQUIRE(scene.set_water_live_source(0, state_buffer.address, bed_buffer.address));
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = 480;
    rd.height = 320;
    REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
    FrameDesc frame;
    // Steeply down on the grid's west end, so the water's colour is its bed's through the water
    // and not a grazing reflection of the sky (the brighter-than-water argument below).
    frame.camera.position = WorldPos{-5.0, 6.0, 3.0};
    frame.camera.target = WorldPos{-7.6, 0.3, 0.0};
    frame.world_time_s = 10.0;
    frame.lod_px = 0.0f;  // the grid's own triangles
    CaptureChannels channels;
    channels.ids = true;
    ok = renderer.render_offscreen(frame, &error);
    frame.frame_index = 1;
    ok = ok && renderer.capture(frame, channels, out.frame, &error);
  }
  gfx::destroy_buffer(device, bed_buffer);
  gfx::destroy_buffer(device, state_buffer);
  REQUIRE_MESSAGE(ok, error);
}

// What the plunge changed between two shots of one state.
struct Change {
  u32 grid = 0;       // the grid body's pixels
  u32 changed = 0;    // of them, changed by the plunge
  u32 brighter = 0;   // of those, brighter
  u32 elsewhere = 0;  // pixels not the grid's that changed
  f64 lift = 0.0;     // the changed pixels' summed luminance lift
  f64 mean_lift() const { return lift / static_cast<f64>(changed > 0 ? changed : 1); }
};

Change compare(const PlungeShot& with, const PlungeShot& without) {
  Change c;
  const CapturedFrame& a = with.frame;
  const CapturedFrame& b = without.frame;
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  const u32 pixels = a.width * a.height;
  for (u32 p = 0; p < pixels; ++p) {
    const u32 id = a.ids[p * k_id_words];
    if (id == with.grid) ++c.grid;
    bool same = true;
    for (u32 k = 0; k < 4; ++k)
      same = same && a.color[p * 4 + k] == b.color[p * 4 + k];
    if (same) continue;
    if (id != with.grid) {
      ++c.elsewhere;
      continue;
    }
    ++c.changed;
    const f32 d = luminance(a, p) - luminance(b, p);
    c.lift += static_cast<f64>(d);
    if (d > 0.0f) ++c.brighter;
  }
  return c;
}

}  // namespace

// **White water on the live body where the state holds water, cut where it holds a film.** Two
// states, each drawn with the grid body's plunges as read and cleared: 0.3 m everywhere (`edge`,
// the film's fade, is 1) and a 0.4 mm film everywhere (`edge` = 0.3 / 1.9, about a sixth: since
// R273 a live body that reads its film fades it from 0.1 to 2 mm, `water_live_film`, where it faded
// over S108's 3 cm when this case was first written with a 5 mm film).
//
// Over the water the disc's part on the grid is the circle segment beyond the drawn rectangle's
// west side, 0.625 m from the foot, out to where the disc's white is under a hundredth (r / R about
// 0.95, 1.19 m): R^2 acos(d / R) - d sqrt(R^2 - d^2) with R = 1.19, d = 0.625 is 0.80 m^2. The
// camera stands 6.95 m from its target, 55 degrees above the water, with a 55 degree field over
// 320 rows: a pixel is 2.1 cm across at that range and covers 5.3e-4 m^2 of the water, so the
// segment is about 1,500 pixels; the disc is broken by its noise and its outer part changes a byte
// only where the white is brighter than a level's step, so the bound is a fifth of that, 300.
// Without the live arm's call no pixel changes (0 against 300).
//
// Over the film the same white is laid at a sixth of its share, so the film's mean lift is about a
// sixth of the water's (the white against the wet bed there, against the bed through 0.3 m of water
// there, which the steep view makes alike); the bound is a half, over at least 60 changed film
// pixels. Without the film's cut the two lifts are alike (a ratio near 1 against 0.5, the count
// unmoved); with it, near 0.17 against 0.5. Without the arm's call both counts go to 0.
TEST_CASE("water: a fall's foot at a live body's edge draws white water on the live state") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_live_plunge_picture");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(renderer_test::device_options(), &error), error);
  PlungeShot wet_with;
  PlungeShot wet_without;
  PlungeShot film_with;
  PlungeShot film_without;
  shoot(device, tmp, 0.3f, true, wet_with);
  shoot(device, tmp, 0.3f, false, wet_without);
  shoot(device, tmp, 0.0004f, true, film_with);
  shoot(device, tmp, 0.0004f, false, film_without);
  device.destroy();
  const Change wet = compare(wet_with, wet_without);
  const Change film = compare(film_with, film_without);
  MESSAGE("water: " << wet.grid << " grid pixels, " << wet.changed << " changed (" << wet.brighter
                    << " brighter, mean lift " << wet.mean_lift() << "), " << wet.elsewhere
                    << " elsewhere; film: " << film.grid << " grid pixels, " << film.changed
                    << " changed (mean lift " << film.mean_lift() << "), " << film.elsewhere
                    << " elsewhere");
  CHECK(wet.grid > 0u);
  CHECK(wet.changed > 300u);
  CHECK(wet.elsewhere == 0u);
  CHECK(wet.brighter * 10u > wet.changed * 9u);
  CHECK(wet.mean_lift() > 0.0);
  CHECK(film.elsewhere == 0u);
  // The film half must have pixels to judge: a mean lift of nothing is under any bound. The same
  // segment at a sixth of the white still changes a byte wherever the white is above a level's
  // step over six, most of the 1,500; the bound is a fifth of the water's, 60.
  CHECK(film.changed > 60u);
  const bool cut = film.mean_lift() < 0.5 * wet.mean_lift();
  CHECK(cut);
  if (wet.changed <= 300u || wet.elsewhere != 0u || film.changed <= 60u || !cut) {
    tmp.keep();
    CaptureFiles files;
    std::string why;
    (void)write_capture(tmp.path(), "water_with", wet_with.frame, files, why);
    (void)write_capture(tmp.path(), "water_without", wet_without.frame, files, why);
    (void)write_capture(tmp.path(), "film_with", film_with.frame, files, why);
    (void)write_capture(tmp.path(), "film_without", film_without.frame, files, why);
  }
}

#endif
