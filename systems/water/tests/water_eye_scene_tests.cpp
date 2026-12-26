// engine-lint: allow-test-device-profile every picture here is traced: titanxp has no ray queries
//
// An eye under the water, on a GPU (roadmap W370; docs/subsystems/water.md, "An eye under the
// water"): the host's answer at the eye, the open sea's plane gone from under a closed body, the
// medium's switch, Snell's window, the water's own light outside it, and a thing in the water with
// the eye, each against the double-precision reference (`water_reference.h`) where it has one. The
// pool and its shots are refract_shot.h's; the file is its own because the medium is a constant of
// every pipeline here, minutes of a card that has not met them (T454).
#include "refract_shot.h"

#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/visibility_resolve.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/water_eye.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

// W370 (water_eye.h): the host's answer at the eye, from the query's and the eye's height. In
// where wet and under the level by more than the band, out where dry or over it by more, and
// between the last frame's answer, so a view at the waterline does not flicker.
TEST_CASE("water eye: in under the band, out over it, the last answer between") {
  const f64 level = -2.0;
  const f64 band = k_eye_water_band_m;
  const EyeWater dry{};
  const EyeWater under = eye_water_next(dry, true, level, false, level - 0.7);
  CHECK(under.in_water);
  CHECK(!under.open);
  CHECK(under.level == level);
  CHECK(!eye_water_next(dry, false, level, false, level - 0.7).in_water);  // dry column: out
  CHECK(!eye_water_next(under, true, level, false, level + band + 0.01).in_water);
  // Inside the band either side of the level: the last frame's answer, in or out.
  CHECK(eye_water_next(under, true, level, false, level + 0.5 * band).in_water);
  CHECK(eye_water_next(under, true, level, false, level - 0.5 * band).in_water);
  CHECK(!eye_water_next(dry, true, level, false, level - 0.5 * band).in_water);
  CHECK(eye_water_next(dry, true, level, true, level - 1.0).open);  // the open sea says so
  // As the resolve reads it: dry writes the block's zeros; in, the flag and the depth over the eye.
  gfx::ResolveParams block;
  eye_water_resolve(dry, level - 0.7, block);
  CHECK(block.eye_water_flags == 0u);
  eye_water_resolve(under, level - 0.7, block);
  CHECK(block.eye_water_flags == gfx::k_eye_water_in);
  CHECK(std::fabs(block.eye_water_depth_m - 0.7f) < 1e-5f);
}

#if ENGINE_WATER_TESTS_DUNES

using namespace engine::refract_test;

// W370, the stray lower surface (docs/experiments/underwater-view-grounding.md, "The mend, and the
// case that holds it gone"). A pond filling a basin 8 m deep at -1.5 m, and an open sea at -3 m
// laid over dry ground off in a corner; the eye 0.7 m under the pond, looking down across its
// floor. The open sea's plane is drawn wherever a pixel's ray meets its level before the pixel's
// surface and the eye is above that level, so the pond's floor below -3 m was drawn as the sea, a
// surface with a shore of its own lower than the eye. With the host's answer that the eye is in
// the pond's water the frame is the frame with the sea's test taken out (R319's measurement bit),
// to the byte: no pixel is the sea's. Without the answer the two differ on the floor.
TEST_CASE("water eye: an eye in a closed body's water sees no open sea's plane") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_sea");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = R"({
  "format": "engine.scene.v1",
  "name": "w370-under",
  "terrain": {"size": 129, "extent": 64, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 14, "depth": 8}]},
  "water": [
    {"name": "pond", "level_m": -1.5, "shape": {"fill": {"seed": [0, 0, 0], "max_extent_m": 30}},
     "wind_follow": false, "wave_amplitude_m": 0.03, "wave_length_m": 1.5, "wet_m": 1.0,
     "foam_m": 0},
    {"name": "sea", "level_m": -3.0, "open": true,
     "shape": {"polygon": [[20, 0, 20], [28, 0, 20], [28, 0, 28], [20, 0, 28]]}}
  ]
})";
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{4.0, -2.2, 0.0};
  d.target = WorldPos{-6.0, -6.5, 0.0};
  Shot today[1], in_water[1], no_sea[1];
  shoot(device, tmp, d, 1, today);  // no answer from the host: the eye taken for dry
  d.eye_water.in_water = true;
  d.eye_water.level = -1.5;
  shoot(device, tmp, d, 1, in_water);
  d.eye_water = EyeWater{};
  d.diagnose = gfx::k_resolve_diagnose_open_sea;
  shoot(device, tmp, d, 1, no_sea);
  // From over the pond the pond's own surface is each floor pixel's surface, so the sea's test
  // never reached it: the same pair the same bytes, with the mend as without it.
  Shot above[1], above_no_sea[1];
  d.eye = WorldPos{4.0, 1.5, 0.0};
  d.target = WorldPos{-6.0, -5.0, 0.0};
  shoot(device, tmp, d, 1, above_no_sea);
  d.diagnose = 0;
  shoot(device, tmp, d, 1, above);
  device.destroy();
  CHECK(above[0].frame.color == above_no_sea[0].frame.color);
  const Changes sea = changes(no_sea[0].frame, today[0].frame, ~0u);
  const Changes mended = changes(no_sea[0].frame, in_water[0].frame, ~0u);
  MESSAGE("under the pond: the sea's plane drawn on " << sea.changed << " pixels without the eye's "
                                                      << "answer, " << mended.changed
                                                      << " with it");
  CHECK(today[0].frame.ids == no_sea[0].frame.ids);  // the plane is shading: no surface moves
  CHECK(sea.changed > 1000u);  // the floor below -3 m, drawn as the sea before the mend
  CHECK(in_water[0].frame.color == no_sea[0].frame.color);
}

// W370, the medium's switch. Off, naming the eye's body moves nothing: under the pool the frame is
// the frame whose host says the eye is dry. On, an eye over the pool, which the host answers dry,
// draws the frame the switch off draws, and an eye under it another picture.
TEST_CASE("water eye: the medium's switch moves the eye under the water and nothing else") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_switch");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene(R"({"mesh": 0, "translation": [0, 0, 0], "ground": true})", false);
  ShotDesc d;
  d.scene = scene.c_str();
  d.eye = WorldPos{0.0, -2.7, -5.0};
  d.target = WorldPos{0.0, -5.0, 0.0};
  Shot dry[1], named[1], through[1], over_off[1], over_on[1];
  shoot(device, tmp, d, 1, dry);
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  shoot(device, tmp, d, 1, named);
  d.underwater = true;
  shoot(device, tmp, d, 1, through);
  d.eye_water = EyeWater{};
  d.name_body = false;
  d.eye = WorldPos{0.0, 1.0, -8.0};
  shoot(device, tmp, d, 1, over_on);
  d.underwater = false;
  shoot(device, tmp, d, 1, over_off);
  device.destroy();
  CHECK(named[0].frame.color == dry[0].frame.color);
  CHECK(over_on[0].frame.color == over_off[0].frame.color);
  const Changes moved = changes(named[0].frame, through[0].frame, ~0u);
  MESSAGE("under the pool the medium moves " << moved.changed << " pixels of "
                                             << through[0].frame.width * through[0].frame.height);
  CHECK(through[0].frame.ids == named[0].frame.ids);  // shading: no surface moves
  CHECK(moved.changed > through[0].frame.width * through[0].frame.height / 2u);
}

namespace {

// **How near the reference a pixel of a level water's surface from below is**, derived and not
// tuned (W370). The target is a half: ten bits of mantissa, and a store may take either neighbour,
// so one value is within 2^-10 of what the shader wrote (`k_eye_half`) and a ratio of two within
// twice that. What the shader wrote differs from the reference at the pixel's own ray by
// (`k_eye_drawn`, the sum rounded up):
//   - the ray, whose floats are out by 5e-6 radian at most, over the window's slope: half a degree
//     inside the edge the share, 0.474, changes by 43 of itself a radian (cos of the air side by
//     7.15 a radian of the ray, the share by 2.89 of that), so 2.2e-4. Nearer the edge the slope
//     has no bound, which is why no pixel is compared there. Outside, the path's own slope
//     (sigma t tan, 5 a radian at 78 degrees) is far less;
//   - the surface's height: none where the pixel is empty and the level's own point is taken, as
//     in this pool, whose windless clusters the cone test drops; half a step of the mesh's 16-bit
//     grid, 0.46 mm over 60 m, were they drawn: 2.1e-4 in red at the window's edge;
//   - the exponentials and their differences: 2e-5.
// A pixel is compared at its centre, so its size is no term.
constexpr f64 k_eye_half = 1.0 / 1024.0;
constexpr f64 k_eye_drawn = 5e-4;
constexpr f64 k_eye_inside = 0.5 * brdf_ref::k_pi / 180.0;  // from the edge, inside
constexpr f64 k_eye_outside = 1e-5;                         // and outside: twice the ray's error

// How far the ray of pixel (x, y) rises a metre, its cosine to the vertical: the eye 45 degrees up
// along +x, `ShotDesc`'s 60 degrees from the frame's top to its bottom.
f64 eye_ray_rise(u32 width, u32 height, u32 x, u32 y) {
  const f64 half = std::tan(brdf_ref::k_pi / 6.0);
  const f64 nx = (static_cast<f64>(x) + 0.5) / static_cast<f64>(width) * 2.0 - 1.0;
  const f64 ny = 1.0 - (static_cast<f64>(y) + 0.5) / static_cast<f64>(height) * 2.0;
  const f64 aspect = static_cast<f64>(width) / static_cast<f64>(height);
  const water_ref::Dvec3 forward = brdf_ref::normalize({1.0, 1.0, 0.0});
  const water_ref::Dvec3 right = brdf_ref::normalize(brdf_ref::cross(forward, {0.0, 1.0, 0.0}));
  const water_ref::Dvec3 up = brdf_ref::cross(right, forward);
  return brdf_ref::normalize(forward + right * (nx * half * aspect) + up * (ny * half)).y;
}

}  // namespace

// W370, **Snell's window**. Under a level pool that absorbs and scatters nothing back, with no sky
// in the scene (its stand-in is one colour), a ray up to the surface is that colour times 1 - R,
// dimmed over its path: nothing past the critical angle, 48.75 degrees, where the water's own light
// is all there is and this water has none. Every pixel's light over the brightest one's, against
// the double-precision reference at the pixel's own ray: a ratio of two halves, so within
// 2 * 2^-10 + 5e-4 = 2.5e-3 (above) up to half a degree inside the edge, and nothing at all outside
// it, where every term is a product with the water's scattering, 0. On the three primary paths. No
// pixel is brighter than the sky it shows: the ratio is the reference's and the window's share is
// at most 1 - F0.
TEST_CASE("water eye: the sky is seen inside the critical angle and nothing past it") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_window");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene =
      pool_scene("", true, R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])");
  const f64 depth = 0.7;
  ShotDesc d;
  d.scene = scene.c_str();
  d.linear = true;
  d.eye = WorldPos{0.0, -2.0 - depth, 0.0};
  d.target = WorldPos{10.0, -2.0 - depth + 10.0, 0.0};  // 45 degrees up: 15 to 75 up the middle
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  d.underwater = true;
  d.set_raster = true;
  const RasterMode paths[3] = {RasterMode::Hardware, RasterMode::Vertex, RasterMode::RayTrace};
  Shot shots[3];
  for (u32 k = 0; k < 3; ++k) {
    d.raster = paths[k];
    shoot(device, tmp, d, 1, &shots[k]);
  }
  device.destroy();
  const f64 sigma[3] = {0.3, 0.1, 0.05};
  const f64 critical = std::asin(1.0 / water_ref::k_ior);
  constexpr f64 k_bound = 2.0 * k_eye_half + k_eye_drawn;
  for (u32 k = 0; k < 3; ++k) {
    CAPTURE(k);
    const CapturedFrame& f = shots[k].frame;
    REQUIRE(!f.light.empty());
    // Each pixel's angle off the vertical and the reference's share of the sky in each channel.
    struct Seen {
      f64 angle = 0.0;
      f64 share[3] = {0.0, 0.0, 0.0};
    };
    std::vector<Seen> seen(u64{f.width} * f.height);
    u32 best = 0;
    for (u32 y = 0; y < f.height; ++y) {
      for (u32 x = 0; x < f.width; ++x) {
        const f64 rise = eye_ray_rise(f.width, f.height, x, y);
        Seen& s = seen[u64{y} * f.width + x];
        s.angle = std::acos(rise);
        const f64 window = water_ref::eye_window(rise);
        for (u32 c = 0; c < 3; ++c)
          s.share[c] = window * std::exp(-sigma[c] * depth / rise);
        if (s.share[1] > seen[best].share[1]) best = y * f.width + x;
      }
    }
    f64 sky[3] = {0.0, 0.0, 0.0};  // what the brightest pixel says the sky is
    for (u32 c = 0; c < 3; ++c) {
      sky[c] = static_cast<f64>(f.light[u64{best} * 3 + c]) / seen[best].share[c];
      REQUIRE(sky[c] > 0.0);
    }
    u32 inside = 0, outside = 0, wrong = 0, lit = 0, worst_at = 0;
    f64 worst = 0.0;
    for (u32 p = 0; p < f.width * f.height; ++p) {
      const Seen& s = seen[p];
      if (s.angle < critical - k_eye_inside) {
        ++inside;
        bool off = false;
        for (u32 c = 0; c < 3; ++c) {
          const f64 got = static_cast<f64>(f.light[u64{p} * 3 + c]) / sky[c];
          const f64 miss = std::fabs(got / s.share[c] - 1.0);
          if (miss > worst) {
            worst = miss;
            worst_at = p;
          }
          off = off || !(miss <= k_bound);
        }
        wrong += off ? 1u : 0u;
      } else if (s.angle > critical + k_eye_outside) {
        ++outside;
        bool any = false;
        for (u32 c = 0; c < 3; ++c)
          any = any || f.light[u64{p} * 3 + c] > 0.0f;
        lit += any ? 1u : 0u;
      }
    }
    MESSAGE("path " << k << ": " << inside << " pixels inside the window, at most " << worst
                    << " off the reference (pixel " << worst_at % f.width << ", "
                    << worst_at / f.width << "), " << wrong << " past " << k_bound << "; "
                    << outside << " outside it, " << lit << " lit");
    CHECK(inside > 20000u);
    CHECK(outside > 20000u);
    CHECK(wrong == 0u);
    CHECK(lit == 0u);
  }
}

// W370, **the water's own light**, which outside the window is all an eye sees: the window's pool
// and its eye with water that scatters, every pixel's radiance (no ratio, no scale taken from the
// picture) against the reference's composition (`eye_ceiling`), sky by 1 - R, the glow along the
// mirrored ray by R, and the eye's path over both with what that path scatters in. Outside the
// window the sky has no part, so the pixel is the glow and the path's light alone: by the
// reference, a depth or a sign wrong in either, or either left out, moves red at 78 degrees by 3
// to 68 hundredths of itself, against a bound of one half and what the shader draws,
// 2^-10 + 5e-4 = 1.5e-3 (above). Then the low tier, which fogs to the body's `deep` in place of
// scattering, against its own (`eye_ceiling_low`). The light is the scene's stand-in: a sun of 1 at
// the default direction, and the ambient of a level surface under the one-colour sky, 0.35 of it.
TEST_CASE("water eye: outside the window the surface shows the water's own light") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_glow");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const std::string scene = pool_scene(
      "", true,
      R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0.03, 0.035, 0.045],
             "deep": [0.02, 0.1, 0.12], "depth_fade_m": 4)");
  const f64 depth = 0.7;
  ShotDesc d;
  d.scene = scene.c_str();
  d.linear = true;
  d.eye = WorldPos{0.0, -2.0 - depth, 0.0};
  d.target = WorldPos{10.0, -2.0 - depth + 10.0, 0.0};
  d.eye_water.in_water = true;
  d.eye_water.level = -2.0;
  d.name_body = true;
  d.underwater = true;
  d.set_raster = true;
  Shot shots[2];  // the volume tier's, the low tier's
  shoot(device, tmp, d, 1, &shots[0]);
  d.low = true;
  shoot(device, tmp, d, 1, &shots[1]);
  device.destroy();
  water_ref::Optics o;
  o.extinction = {0.33, 0.135, 0.095};
  o.scattering = {0.03, 0.035, 0.045};
  const water_ref::Dvec3 deep{0.02, 0.1, 0.12};
  const water_ref::Dvec3 sun_dir =
      brdf_ref::dvec3(sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg));
  const water_ref::Dvec3 sun{1.0, 1.0, 1.0};
  const water_ref::Dvec3 sky = brdf_ref::dvec3(k_sky);
  const water_ref::Dvec3 ambient = brdf_ref::sky_radiance(sky);
  const f64 critical = std::asin(1.0 / water_ref::k_ior);
  constexpr f64 k_bound = k_eye_half + k_eye_drawn;
  for (u32 tier = 0; tier < 2; ++tier) {
    CAPTURE(tier);
    const CapturedFrame& f = shots[tier].frame;
    REQUIRE(!f.light.empty());
    u32 inside = 0, outside = 0, wrong_in = 0, wrong_out = 0;
    f64 worst_in = 0.0, worst_out = 0.0;
    for (u32 y = 0; y < f.height; ++y) {
      for (u32 x = 0; x < f.width; ++x) {
        const f64 rise = eye_ray_rise(f.width, f.height, x, y);
        const f64 angle = std::acos(rise);
        const bool in = angle < critical - k_eye_inside;
        if (!in && !(angle > critical + k_eye_outside)) continue;
        const water_ref::Dvec3 v =
            tier == 0 ? water_ref::eye_ceiling(o, sun_dir, sun, ambient, sky, rise, depth)
                      : water_ref::eye_ceiling_low(deep, 4.0, sun_dir, sun, ambient, sky, rise,
                                                   depth);
        const f64 want[3] = {v.x, v.y, v.z};
        f64& worst = in ? worst_in : worst_out;
        bool off = false;
        for (u32 c = 0; c < 3; ++c) {
          const f64 got = static_cast<f64>(f.light[(u64{y} * f.width + x) * 3 + c]);
          const f64 miss = std::fabs(got / want[c] - 1.0);
          worst = miss > worst ? miss : worst;
          off = off || !(miss <= k_bound);  // a value that is no number is off too
        }
        (in ? inside : outside) += 1u;
        if (off) (in ? wrong_in : wrong_out) += 1u;
      }
    }
    MESSAGE(std::string(tier == 0 ? "the volume tier" : "the low tier")
            << ": " << outside << " pixels outside the window at most " << worst_out
            << " off the reference, " << wrong_out << " past " << k_bound << "; " << inside
            << " inside it at most " << worst_in << ", " << wrong_in << " past");
    CHECK(inside > 20000u);
    CHECK(outside > 20000u);
    CHECK(wrong_out == 0u);
    CHECK(wrong_in == 0u);
  }
}

// W370, **a thing in the water with the eye**: the log's top 3 m under the level, the eye 1 m under
// it straight above, so 2 m of water between them. As the refraction's case of the sun under the
// water (refract_scene_tests.cpp), with and without a plate over the water where the refracted beam to the log enters it: the
// difference is the sun's share, and its channels' ratios are Beer-Lambert's over the beam's path
// down, d / cos l, and the eye's to it, 2 m, and nothing of the air between.
//
// The tolerance is the halves', from the values themselves: a channel's sum over the block is
// within 2^-10 of itself in each picture, so its difference, lit less dark, within
// 2^-10 (lit + dark) / (lit - dark) of itself, and a ratio of two channels within the two's sum.
// Beside it 5e-5: the block's corner, 2.5 pixels off the axis each way, looks through 0.16 mm more
// water, 3.3e-5 in the ratio of two channels 0.2 a metre apart; and the exponentials' floats.
TEST_CASE("water eye: what stands in the water is dimmed over the light's path and the eye's") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_eye_path");
  Restore restore;
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  const f64 level = -2.0;
  const f64 top = level - 3.0;
  const Vec3 sun = sun_direction(k_default_sun_azimuth_deg, k_default_sun_elevation_deg);
  const water_ref::Dvec3 sun_dir{static_cast<f64>(sun.x), static_cast<f64>(sun.y),
                                 static_cast<f64>(sun.z)};
  f64 cos_l = 1.0;
  const water_ref::Dvec3 l = water_ref::sun_under(sun_dir, cos_l);
  const f64 run = 3.0 / cos_l;
  const f64 px = l.x * run + sun_dir.x * (8.0 / sun_dir.y);
  const f64 pz = l.z * run + sun_dir.z * (8.0 / sun_dir.y);
  char log_only[256];
  std::snprintf(log_only, sizeof(log_only), R"({"mesh": 0, "translation": [0, %.3f, 0]})",
                top - 0.3);
  char with_plate[512];
  std::snprintf(
      with_plate, sizeof(with_plate),
      R"({"mesh": 0, "translation": [0, %.3f, 0]}, {"mesh": 1, "translation": [%.3f, %.3f, %.3f]})",
      top - 0.3, px, level + 8.0, pz);
  const char* optics = R"(, "absorption": [0.3, 0.1, 0.05], "scattering": [0, 0, 0])";
  const std::string bright = pool_scene(log_only, true, optics);
  const std::string shaded = pool_scene(with_plate, true, optics);
  ShotDesc d;
  d.linear = true;
  d.log_color = "0.6, 0.6, 0.6";
  d.eye = WorldPos{0.0, level - 1.0, 0.0};
  d.target = WorldPos{0.0, level - 10.0, 0.001};
  d.eye_water.in_water = true;
  d.eye_water.level = level;
  d.name_body = true;
  d.underwater = true;
  Shot lit[1], dark[1];
  d.scene = bright.c_str();
  shoot(device, tmp, d, 1, lit);
  d.scene = shaded.c_str();
  shoot(device, tmp, d, 1, dark);
  device.destroy();
  REQUIRE(!lit[0].frame.light.empty());
  const u32 w = lit[0].frame.width, h = lit[0].frame.height;
  f64 with_sun[3] = {0.0, 0.0, 0.0}, without[3] = {0.0, 0.0, 0.0};
  for (u32 y = h / 2 - 2; y <= h / 2 + 2; ++y) {
    for (u32 x = w / 2 - 2; x <= w / 2 + 2; ++x) {
      const u32 p = y * w + x;
      REQUIRE(lit[0].frame.ids[p * k_id_words] == lit[0].log_instance);
      for (u32 c = 0; c < 3; ++c) {
        with_sun[c] += static_cast<f64>(lit[0].frame.light[p * 3 + c]);
        without[c] += static_cast<f64>(dark[0].frame.light[p * 3 + c]);
      }
    }
  }
  f64 diff[3] = {0.0, 0.0, 0.0}, half[3] = {0.0, 0.0, 0.0};
  for (u32 c = 0; c < 3; ++c) {
    diff[c] = with_sun[c] - without[c];
    REQUIRE(diff[c] > 0.0);
    half[c] = k_eye_half * (with_sun[c] + without[c]) / diff[c];
  }
  const f64 bound_rg = half[0] + half[1] + 5e-5, bound_bg = half[2] + half[1] + 5e-5;
  const f64 path = 3.0 / cos_l + 2.0;
  const f64 want_rg = std::exp(-(0.3 - 0.1) * path), want_bg = std::exp(-(0.05 - 0.1) * path);
  const f64 got_rg = diff[0] / diff[1], got_bg = diff[2] / diff[1];
  MESSAGE("the sun's share at the log's top from 2 m over it: red/green "
          << got_rg << " (reference " << want_rg << ", within " << bound_rg << " of it), blue/green "
          << got_bg << " (reference " << want_bg << ", within " << bound_bg << ")");
  CHECK(std::fabs(got_rg / want_rg - 1.0) <= bound_rg);
  CHECK(std::fabs(got_bg / want_bg - 1.0) <= bound_bg);
}

#endif  // ENGINE_WATER_TESTS_DUNES
