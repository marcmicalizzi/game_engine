// W360 (docs/experiments/live-water-start-body.md, "The plunge"; water.md, "The plunge"): a fall
// whose foot lands at a live domain's edge is drawn as white water on the body that draws the
// domain. Since R266 the pond a live domain starts from has no mesh, so `find_plunges` met no body
// there; the body that draws the domain is a grid body, whose depth map holds the ground at the
// level it was written with and whose water is the state's. So the reader gives a grid body every
// fall whose disc reaches its rectangle, with no level test and no texel test, and the resolve's
// live arm draws the disc only where the state holds water.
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
std::string plunge_scene(const std::string& level, f64 shift_x) {
  const auto x = [shift_x](f64 v) { return std::to_string(v + shift_x); };
  std::string text = R"({
  "format": "engine.scene.v1",
  "name": "live-plunge",
  "terrain": {"size": 65, "extent": 96, "seed": 1, "dune_height": 0, "dune_wavelength": 40},
  "water": [{"name": "live", "level_m": )";
  text += level;
  text += R"(,
    "shape": {"grid": {"corner": [-8, 0, -6], "nx": 64, "nz": 48, "cell_m": 0.25}},
    "wave_amplitude_m": 0, "wet_m": 0, "foam_m": 0}],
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

bool read_text(const test::TempDir& tmp, const std::string& text, SceneDesc& desc, std::string& error) {
  const std::string path = tmp.file("scene.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  return read_scene_file(path, desc, error);
}

// The grid body's mesh, or ~0u.
u32 grid_mesh(const SceneDesc& desc) {
  for (u32 m = 0; m < desc.mesh_info.size(); ++m)
    if (desc.mesh_info[m].water && desc.mesh_info[m].water->body.shape.grid.has_value()) return m;
  return ~0u;
}

}  // namespace

TEST_CASE("water: a fall whose disc reaches a live grid body is that body's plunge") {
  const test::TempDir tmp("water_live_plunge_read");
  std::string error;
  // The grid's level 1.5 m: the depth map's reference, which any level within its range draws the
  // same water from (water.md, "A body drawn from the live state"), 1.2 m over the foot. The rule
  // before W360 read it as the water's level and refused the fall (`k_plunge_level_m`, a metre), and
  // its texel test met no texel 0.5 m outside the grid: this case is red with the old records.
  SceneDesc desc;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", 0.0), desc, error), error);
  const u32 grid = grid_mesh(desc);
  REQUIRE(grid != ~0u);
  const SceneWater& live = *desc.mesh_info[grid].water;
  REQUIRE(live.plunges.size() == 1);
  // The foot (-8.5, 0.3, 0) less the grid body's place, the grid's centre (0, 1.5, 0); the radius
  // the 5 m fall over four, the speed the free fall's from rest: the still body's record exactly.
  CHECK(live.plunges[0].at.x == doctest::Approx(-8.5f).epsilon(1e-6));
  CHECK(live.plunges[0].at.y == doctest::Approx(0.0f));
  CHECK(live.plunges[0].radius_m == doctest::Approx(1.25f));
  CHECK(live.plunges[0].speed_m_s == doctest::Approx(std::sqrt(2.0 * 9.81 * 5.0)).epsilon(1e-5));
  // A fall whose disc stops short of the rectangle is not the grid's: the foot 3.0 m west of the
  // edge (2.5 m further), past the disc's 1.25 m.
  SceneDesc beyond;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", -2.5), beyond, error), error);
  const u32 beyond_grid = grid_mesh(beyond);
  REQUIRE(beyond_grid != ~0u);
  CHECK(beyond.mesh_info[beyond_grid].water->plunges.empty());
  // And one whose disc's edge just reaches it is: the foot 1.2 m west of the edge, inside 1.25 m.
  SceneDesc reaching;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("1.5", -0.7), reaching, error), error);
  const u32 reaching_grid = grid_mesh(reaching);
  REQUIRE(reaching_grid != ~0u);
  CHECK(reaching.mesh_info[reaching_grid].water->plunges.size() == 1u);
}

namespace {

bool gpu_here() {
  gfx::Device probe;
  std::string why;
  if (!probe.create(gfx::DeviceOptions{}, &why)) {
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

// The scene at the grid's level 0.4 m, every cell 0.3 m deep over a bed at the datum, seen from
// above the grid's west end, with the grid body's plunges as read or cleared.
void shoot(const gfx::Device& device, const test::TempDir& tmp, bool plunges, PlungeShot& out) {
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_text(tmp, plunge_scene("0.4", 0.0), desc, error), error);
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
  const std::vector<f32> h(u64{k_nx} * k_nz, 0.3f);
  const std::vector<f32> bed(h.size(), 0.0f);
  constexpr gfx::BufferUsage k_usage =
      gfx::BufferUsage::Storage | gfx::BufferUsage::ShaderDeviceAddress;
  gfx::BufferResource state_buffer;
  gfx::BufferResource bed_buffer;
  REQUIRE_MESSAGE(gfx::upload_buffer(device, h.data(), h.size() * sizeof(f32), k_usage,
                                     state_buffer, &error),
                  error);
  REQUIRE_MESSAGE(gfx::upload_buffer(device, bed.data(), bed.size() * sizeof(f32), k_usage,
                                     bed_buffer, &error),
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
    // Steeply down on the grid's west end, so the water's colour is its bed's through 0.3 m and
    // not a grazing reflection of the sky (the brighter-than-water argument below).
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

}  // namespace

// **White water on the live body, and nowhere else.** Without W360's line in the live arm, or with
// the reader's old rule, no pixel differs between the two shots (the revert moves `changed` from the
// count below to 0, against a bound of more than 0). Every pixel the disc changes is the grid body's
// (the disc is drawn by its material alone, and bodies are met by no ray). And the disc is white
// laid over water: a changed pixel moves by white x (lit white - lit water) in each channel, which
// is positive wherever the lit white (albedo 0.8 under the sun and the sky) is brighter than the
// water seen steeply over its bed (the bed's albedo under Lekner and Dorf's darkening, through
// 0.3 m), so the pixels made brighter outnumber the ones made darker, and the mean lift is positive.
TEST_CASE("water: a fall's foot at a live body's edge draws white water on the live state") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_live_plunge_picture");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  PlungeShot with;
  PlungeShot without;
  shoot(device, tmp, true, with);
  shoot(device, tmp, false, without);
  device.destroy();
  const CapturedFrame& a = with.frame;
  const CapturedFrame& b = without.frame;
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  const u32 pixels = a.width * a.height;
  u32 grid = 0;
  u32 changed = 0;
  u32 brighter = 0;
  u32 darker = 0;
  u32 elsewhere = 0;
  f64 lift = 0.0;
  for (u32 p = 0; p < pixels; ++p) {
    const u32 id = a.ids[p * k_id_words];
    if (id == with.grid) ++grid;
    bool same = true;
    for (u32 c = 0; c < 4; ++c)
      same = same && a.color[p * 4 + c] == b.color[p * 4 + c];
    if (same) continue;
    if (id != with.grid) {
      ++elsewhere;
      continue;
    }
    ++changed;
    const f32 d = luminance(a, p) - luminance(b, p);
    lift += static_cast<f64>(d);
    if (d > 0.0f) ++brighter;
    if (d < 0.0f) ++darker;
  }
  MESSAGE(grid << " grid pixels, " << changed << " changed by the plunge (" << brighter
               << " brighter, " << darker << " darker, mean lift "
               << lift / static_cast<f64>(changed > 0 ? changed : 1) << "); " << elsewhere
               << " elsewhere");
  CHECK(grid > 0u);
  CHECK(changed > 0u);
  CHECK(elsewhere == 0u);
  CHECK(brighter > darker);
  CHECK(lift > 0.0);
  if (changed == 0u || elsewhere != 0u) {
    tmp.keep();
    CaptureFiles files;
    std::string why;
    (void)write_capture(tmp.path(), "with", a, files, why);
    (void)write_capture(tmp.path(), "without", b, files, why);
  }
}

#endif
