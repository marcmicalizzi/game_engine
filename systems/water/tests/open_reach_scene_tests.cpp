// An open body's plane kept to where its water can get to, drawn (roadmap W325;
// docs/subsystems/water.md, "Where its water can get to"). A plain of the renderer's own ground with
// two bowls eight metres deep: one holds the sea's outline, the other is inland, below the level and
// joined to nothing. As it was, the sea's plane stands in the inland bowl; with `water.open_reach`
// on, that bowl is the ground the same scene shows with no water in it, and no other pixel moves; nor
// is its ground wetted where the sea's wet band is asked. A third bowl that joins the two leaves the
// scene with no mask and the picture its own bytes.
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>

using namespace engine;
using namespace engine::renderer;

namespace {

// A bowl's depth is 8 (1 - (d / r)^2)^2, so the level's contour in one of radius 14 is 10.5 m out:
// the sea's from x = -40.5 to -19.5, the inland one's from 14.5 to 35.5. The bowl of radius 24
// between them holds water from -20.5 to 15.5 by itself, so it overlaps both.
constexpr f64 k_level = -1.5;

std::string bowls(bool joined, bool water) {
  std::string text = R"({"format": "engine.scene.v1", "name": "open-reach-test",
  "terrain": {"size": 257, "extent": 64, "seed": 2, "dune_height": 0,
    "basins": [{"center": [-30, 0], "radius": 14, "depth": 8},
               {"center": [25, 0], "radius": 14, "depth": 8})";
  if (joined) text += R"(, {"center": [-2.5, 0], "radius": 24, "depth": 8})";
  text += "]}";
  if (water)
    text += R"(,
  "water": [{"name": "sea", "level_m": -1.5, "open": true, "wind_follow": false,
    "wave_amplitude_m": 0.03, "wave_length_m": 1.5,
    "shape": {"polygon": [[-36, 0, -6], [-24, 0, -6], [-24, 0, 6], [-36, 0, 6]]}}])";
  return text + "}\n";
}

// The same inland bowl with the sea's moved to within reach of it: the sea's water stands from
// x = -14.5 to 6.5 and a ridge at the plain's height, 1.5 m over the level, from x = 10 to 11. The
// wet ground's record is the outline's square, x = -10 to 2, and 25 m more for each metre of the
// larger of `wet_m` and the tide: with 1.4 for both it ends past x = 37, over all of the inland
// bowl, and the plain is above everything it wets. Under a tide the ground below the water's level
// and within the tide's height of it is soaked, a whole film on it; with neither there is no record.
std::string near_bowls(const std::string& metres) {
  return R"({"format": "engine.scene.v1", "name": "open-reach-wet-test",
  "terrain": {"size": 257, "extent": 64, "seed": 2, "dune_height": 0,
    "basins": [{"center": [-4, 0], "radius": 14, "depth": 8},
               {"center": [25, 0], "radius": 14, "depth": 8}]},
  "water": [{"name": "sea", "level_m": -1.5, "open": true, "wind_follow": false,
    "wave_amplitude_m": 0.03, "wave_length_m": 1.5, "wet_m": )" +
         metres + R"(, "tide_m": )" + metres + R"(,
    "shape": {"polygon": [[-10, 0, -6], [2, 0, -6], [2, 0, 6], [-10, 0, 6]]}}]}
)";
}

// `water.open_reach` for one load.
void load(const test::TempDir& tmp, const std::string& name, const std::string& text, bool on,
          SceneData& data) {
  const std::string path = tmp.file(name + ".json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  REQUIRE(tunables::apply_overrides(on ? "water.open_reach=true" : "water.open_reach=false"));
  SceneDesc desc;
  std::string error;
  const bool read = read_scene_file(path, desc, error);
  desc.ddc = tmp.file("ddc");
  const bool loaded = read && load_scene(desc, data, error);
  REQUIRE(tunables::apply_overrides("water.open_reach=false"));
  REQUIRE_MESSAGE(loaded, error);
}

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

// From over the plain between the bowls, east and down into the inland one.
constexpr f64 k_eye[3] = {8.0, 9.0, 3.0};
constexpr f64 k_target[3] = {25.0, -5.0, 0.0};

struct Shot {
  CapturedFrame frame;
  bool drawn = false;
  bool masked = false;  // the GPU scene holds a mask
};

void shoot(const gfx::Device& device, const SceneData& data, RasterMode raster,
           WaterQuality quality, Shot& out) {
  std::string error;
  RenderSettings settings;
  settings.raster = raster;
  settings.water_quality = quality;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) return;
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  out.masked = scene.has_water_open_reach();
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = WorldPos{k_eye[0], k_eye[1], k_eye[2]};
  frame.camera.target = WorldPos{k_target[0], k_target[1], k_target[2]};
  frame.sky_time_s = 0.0;
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  channels.depth = true;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
  out.drawn = true;
}

// The world height a pixel's depth names (the reversed depth is znear over the distance along the
// view axis), or a height far over everything where the pixel holds nothing.
f64 height_of(const CapturedFrame& f, u32 p) {
  const Camera camera;  // the capture's: fov_y and znear at their defaults
  const f32 depth = f.depth[p];
  if (!(depth > 0.0f)) return 1.0e9;
  const f64 fx = k_target[0] - k_eye[0], fy = k_target[1] - k_eye[1], fz = k_target[2] - k_eye[2];
  const f64 length = std::sqrt(fx * fx + fy * fy + fz * fz);
  // up' is right x forward with right = forward x up, so its height is the level part's length.
  const f64 up_y = std::sqrt(fx * fx + fz * fz) / length;
  const f64 t = std::tan(0.5 * static_cast<f64>(camera.fov_y));
  const f64 row = static_cast<f64>(p / f.width) + 0.5;
  const f64 sy = (1.0 - row / static_cast<f64>(f.height) * 2.0) * t;
  const f64 along = static_cast<f64>(camera.znear) / static_cast<f64>(depth);
  return k_eye[1] + along * (fy / length + up_y * sy);
}

u32 channel_step(const CapturedFrame& a, const CapturedFrame& b, u32 p) {
  u32 worst = 0;
  for (u32 c = 0; c < 3; ++c) {
    const u32 x = a.color[p * 4 + c];
    const u32 y = b.color[p * 4 + c];
    worst = std::max(worst, x > y ? x - y : y - x);
  }
  return worst;
}

}  // namespace

TEST_CASE("water: the load floods an open body's scene, names its basin, and nothing with it off") {
  const test::TempDir tmp("water_open_reach_load");
  SceneData off, on, joined, dry;
  load(tmp, "off", bowls(false, true), false, off);
  load(tmp, "on", bowls(false, true), true, on);
  load(tmp, "joined", bowls(true, true), true, joined);
  load(tmp, "dry", bowls(false, false), true, dry);
  CHECK_FALSE(off.load.open_reach.flooded);
  CHECK(off.terrain.exclusion.open_reach().empty());
  CHECK_FALSE(dry.load.open_reach.flooded);  // no open body
  REQUIRE(on.load.open_reach.flooded);
  const scene_gen::OpenReachReport& report = on.load.open_reach.report;
  CHECK(report.basins == 1u);
  REQUIRE(report.largest.size() == 1u);
  CHECK(std::fabs(report.largest[0].x - 25.0) < 0.5);
  CHECK(std::fabs(report.largest[0].z) < 0.5);
  CHECK(on.load.open_reach.mask_bytes == on.terrain.exclusion.open_reach().bytes());
  CHECK(on.terrain.exclusion.open_reach().dry(25.0, 0.0));
  CHECK_FALSE(on.terrain.exclusion.open_reach().dry(-30.0, 0.0));
  REQUIRE(joined.load.open_reach.flooded);
  CHECK(joined.load.open_reach.report.basins == 0u);
  CHECK(joined.load.open_reach.mask_bytes == 0u);
  // The water's mesh and its place are the scene's without a mask: only who asks it differs.
  REQUIRE(off.instances.size() == on.instances.size());
}

TEST_CASE("water: the open plane is not drawn in a basin the sea cannot get to") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_reach");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  SceneData off, on, none;
  load(tmp, "off", bowls(false, true), false, off);
  load(tmp, "on", bowls(false, true), true, on);
  load(tmp, "none", bowls(false, false), false, none);
  struct Tier {
    const char* name;
    RasterMode raster;
    WaterQuality quality;
  };
  const Tier tiers[] = {{"mesh, high", RasterMode::Hardware, WaterQuality::High},
                        {"mesh, low", RasterMode::Hardware, WaterQuality::Low},
                        {"vertex pipeline, high", RasterMode::Vertex, WaterQuality::High}};
  u32 drawn = 0;
  for (const Tier& tier : tiers) {
    INFO(std::string(tier.name));
    Shot was, is, bare;
    shoot(device, off, tier.raster, tier.quality, was);
    shoot(device, on, tier.raster, tier.quality, is);
    shoot(device, none, tier.raster, tier.quality, bare);
    if (!was.drawn || !is.drawn || !bare.drawn) {
      MESSAGE(std::string(tier.name) << ": not available on this device");
      continue;
    }
    ++drawn;
    CHECK_FALSE(was.masked);
    CHECK(is.masked);
    const u32 pixels = is.frame.width * is.frame.height;
    REQUIRE(was.frame.width * was.frame.height == pixels);
    REQUIRE(bare.frame.width * bare.frame.height == pixels);
    u32 under = 0, under_was_sea = 0, under_worst = 0;  // ground 2 cm and more under the level
    u32 other = 0, other_moved = 0, other_worst = 0;    // and all the rest
    for (u32 p = 0; p < pixels; ++p) {
      const u32 to_bare = channel_step(is.frame, bare.frame, p);
      if (height_of(is.frame, p) < k_level - 0.02) {
        ++under;
        under_was_sea += channel_step(was.frame, is.frame, p) != 0 ? 1u : 0u;
        under_worst = std::max(under_worst, to_bare);
      } else if (height_of(is.frame, p) > k_level + 0.02) {
        ++other;
        other_moved += channel_step(was.frame, is.frame, p) != 0 ? 1u : 0u;
        other_worst = std::max(other_worst, to_bare);
      }
    }
    MESSAGE(std::string(tier.name)
            << ": " << under << " pixels of the basin under the level, " << under_was_sea
            << " of them the sea's with the switch off, " << under_worst
            << " codes at worst from the scene with no water (the rest of the frame: "
            << other_worst << "); " << other_moved << " of " << other << " others moved");
    if (under_worst > other_worst || other_moved != 0) {
      tmp.keep();
      CaptureFiles files;
      std::string why;
      const std::string k = std::to_string(drawn);
      (void)write_capture(tmp.path(), "off-" + k, was.frame, files, why);
      (void)write_capture(tmp.path(), "on-" + k, is.frame, files, why);
      (void)write_capture(tmp.path(), "none-" + k, bare.frame, files, why);
    }
    CHECK(under > 5000u);
    CHECK(under_was_sea > under / 10u * 9u);  // the control: the plane stood here
    CHECK(under_worst <= other_worst);        // no water pixel: the ground the bare scene shows
    CHECK(other > 5000u);
    CHECK(other_moved == 0u);
  }
  CHECK(drawn > 0u);
  device.destroy();
}

TEST_CASE("water: the ground of a basin the sea cannot get to is not wetted by it") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_reach_wet");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  // One scene twice, both with the mask: with a tide and a wet band whose record covers the inland
  // bowl, and with neither. Under the level the two are the same picture, where without the mask's
  // read the tide's film lies on 1.4 m of the bowl's side; on the bank above the mask's rim the band
  // darkens the ground still, which says that the record is there and reaches the bowl.
  SceneData wetted, plain;
  load(tmp, "wetted", near_bowls("1.4"), true, wetted);
  load(tmp, "plain", near_bowls("0"), true, plain);
  for (const WaterQuality quality : {WaterQuality::High, WaterQuality::Low}) {
    CAPTURE(static_cast<int>(quality));
    Shot band, none;
    shoot(device, wetted, RasterMode::Hardware, quality, band);
    shoot(device, plain, RasterMode::Hardware, quality, none);
    if (!band.drawn || !none.drawn) {
      MESSAGE("the mesh path is not available on this device");
      break;
    }
    REQUIRE(band.masked);
    REQUIRE(none.masked);
    const u32 pixels = band.frame.width * band.frame.height;
    REQUIRE(none.frame.width * none.frame.height == pixels);
    u32 under = 0, under_worst = 0;
    u32 bank_darkened = 0;
    for (u32 p = 0; p < pixels; ++p) {
      const f64 height = height_of(band.frame, p);
      const u32 step = channel_step(band.frame, none.frame, p);
      if (height < k_level - 0.02) {
        ++under;
        under_worst = std::max(under_worst, step);
      } else if (height > k_level + 0.02 && height < k_level + 1.4) {
        bank_darkened += step > 1u ? 1u : 0u;
      }
    }
    MESSAGE(under << " pixels of the basin under the level, " << under_worst
                  << " codes at worst from the scene with no tide and no band; " << bank_darkened
                  << " pixels of the bank over it moved");
    CHECK(under > 5000u);
    CHECK(under_worst <= 1u);
    CHECK(bank_darkened > 100u);  // the control: without a record here the case says nothing
  }
  device.destroy();
}

TEST_CASE("water: a bay joined to the sea is drawn byte for byte as without the mask") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_reach_joined");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  SceneData off, on;
  load(tmp, "off", bowls(true, true), false, off);
  load(tmp, "on", bowls(true, true), true, on);
  for (const WaterQuality quality : {WaterQuality::High, WaterQuality::Low}) {
    Shot was, is;
    shoot(device, off, RasterMode::Hardware, quality, was);
    shoot(device, on, RasterMode::Hardware, quality, is);
    if (!was.drawn || !is.drawn) {
      MESSAGE("the mesh path is not available on this device");
      break;
    }
    CHECK_FALSE(is.masked);
    REQUIRE(was.frame.color.size() == is.frame.color.size());
    REQUIRE(was.frame.color.size() > 0u);
    CHECK(std::equal(was.frame.color.begin(), was.frame.color.end(), is.frame.color.begin()));
    CHECK(std::equal(was.frame.depth.begin(), was.frame.depth.end(), is.frame.depth.begin()));
    CHECK(std::equal(was.frame.ids.begin(), was.frame.ids.end(), is.frame.ids.begin()));
  }
  device.destroy();
}
