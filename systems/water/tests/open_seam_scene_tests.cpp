// An open body meets its own outline and its depth map's square without a line (roadmap W190,
// 2026-12-13; docs/subsystems/water.md, "To the horizon"). Seen from far up, the plane past an open
// body's outline drew a line at two places: the edge of the depth map's square, where the plane's
// depth stepped from the map's ground under the plane's point to the ground the ray meets past it,
// and the mesh's own edge, where a lifted body's shading had faded flat with its displacement while
// the plane's waves are whole.
//
// The two cases with no device hold the CPU mirror only (`water_reference.h`'s `open_depth` and
// `open_join`); the case on a device holds the shader. `open_depth` is checked against a map whose
// border crosses a coast: past the square it is the ray's ground and nothing of the border, within
// the outermost texel centres the map, and between them a ramp from one to the other. `open_join`
// is the plane at the outline and the surface where the lift is whole. On a GPU, an open rectangle
// in a basin of the renderer's ground is seen from 40 m up along +z; every pixel of the frame's
// middle column meets the level at a body-local z the case computes from the camera alone (the
// column's rays have no part along x), so the rows either side of the outline are known, and the
// colour of each row is the mean over 96 columns, where the z is the same. The one-row step across
// the outline is held to what the shading's own slope either side of it allows (`step_at`).
//
// **Nothing on a device holds the open plane's depth.** Inside the square and past it the shader's
// `water_open_depth` gives the base's bits, held only as the existing open-body pictures held them;
// the band between (the map's outer half texel) is held in the mirror alone, since at any view a
// frame of this size takes of a map this fine it is under a row. Roadmap W362, which widens that
// band to a margin past the mesh's rim, brings the device case for the depth inside the square, in
// the band and past it.
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <domain/gfx/water_whitecaps.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>
#include <test_device.h>  // systems/renderer/tests
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests
#include <wet_reference.h>    // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

namespace {

// A depth map as gfx::set_water_depth_map frames it: `n` texels a side over a square of `side_m`
// centred on the body, the ground rising along z so the depth is 1 + 0.4 z, held at 0 on the dry
// side: a coast crosses every edge of the square that runs along z, at z = -2.5 m.
struct ReferenceMap {
  std::vector<u16> texels;
  water_ref::DepthMap map;
  f64 origin = 0.0;
  f64 texel = 0.0;
};

ReferenceMap coast_map(u32 n, f64 side_m) {
  ReferenceMap r;
  r.texel = side_m / static_cast<f64>(n - 1);
  r.origin = -0.5 * side_m;
  const f64 deepest = 1.0 + 0.4 * (0.5 * side_m);
  r.texels.resize(static_cast<usize>(n) * n);
  for (u32 j = 0; j < n; ++j)
    for (u32 i = 0; i < n; ++i) {
      const f64 z = r.origin + static_cast<f64>(j) * r.texel;
      const f64 d = std::max(1.0 + 0.4 * z, 0.0);
      r.texels[static_cast<usize>(j) * n + i] =
          static_cast<u16>(std::clamp(std::floor(d / deepest * 65535.0 + 0.5), 0.0, 65535.0));
    }
  r.map.texels = r.texels.data();
  r.map.size = n;
  r.map.u0 = (0.5 - r.origin / r.texel) / static_cast<f64>(n);
  r.map.v0 = r.map.u0;
  r.map.uv_per_m = 1.0 / (r.texel * static_cast<f64>(n));
  r.map.half_texel = 0.5 / static_cast<f64>(n);
  r.map.depth_max = deepest;
  return r;
}

}  // namespace

TEST_CASE(
    "water open seam: the reference's plane takes nothing of its map's border past the square") {
  const ReferenceMap r = coast_map(64, 10.0);
  // The +x side: the outermost texel centres at x = 5 m, the square's edge (UV 1) half a texel on.
  const f64 centres_x = r.origin + 63.0 * r.texel;
  const f64 edge_x = (1.0 - r.map.u0) / r.map.uv_per_m;
  REQUIRE(edge_x - centres_x == doctest::Approx(0.5 * r.texel).epsilon(1e-9));
  // Grounds the ray might meet: the bank's (0), a bottom deeper than any border, and none at all.
  for (const f64 ground : {0.0, 4.0, water_ref::k_open_deep}) {
    for (u32 k = 0; k <= 40; ++k) {
      const f64 z = -5.0 + 0.25 * static_cast<f64>(k);  // along the edge, across the coast
      const f64 border = water_ref::depth_sample(r.map, centres_x, z);
      bool in_map = true;
      // Past the square: the ground, bit for bit, at every distance; the border's value, which runs
      // from 0 on the dry side to 3 m, appears nowhere.
      for (const f64 out : {1e-6, 0.01, 0.5, 50.0}) {
        CHECK(water_ref::open_depth(r.map, edge_x + out, z, ground, &in_map) == ground);
        CHECK_FALSE(in_map);
      }
      // Within the outermost texel centres: the map, bit for bit. At the two end samples (z = -5
      // and 5 m) v sits on the outermost centre itself, and the rounding of `v0 + z uv_per_m` may
      // land a hair past it, a share of about 1e-29 taken through the log: there the map is held
      // to 1e-12 of the log's argument (the depth plus the calm depth) instead.
      const f64 inner = water_ref::open_depth(r.map, centres_x - 1e-6, z, ground, &in_map);
      const f64 sample = water_ref::depth_sample(r.map, centres_x - 1e-6, z);
      if (k == 0 || k == 40)
        CHECK(std::fabs(inner - sample) <= 1e-12 * (sample + water_ref::k_calm_depth));
      else
        CHECK(inner == sample);
      CHECK(in_map);
      // Between: from the map's border to the ground without turning back.
      const f64 lo = std::min(border, ground), hi = std::max(border, ground);
      f64 last = border;
      for (u32 s = 1; s < 16; ++s) {
        const f64 x = centres_x + (edge_x - centres_x) * static_cast<f64>(s) / 16.0;
        const f64 d = water_ref::open_depth(r.map, x, z, ground, &in_map);
        CHECK(in_map);
        CHECK(d >= lo - 1e-9 * (1.0 + hi));
        CHECK(d <= hi + 1e-9 * (1.0 + hi));
        const bool onward =
            ground >= border ? d >= last - 1e-9 * (1.0 + hi) : d <= last + 1e-9 * (1.0 + hi);
        CHECK(onward);
        last = d;
      }
    }
  }
}

TEST_CASE("water open seam: the reference's join is the plane at the outline, the surface inside") {
  const brdf_ref::Dvec3 plane = brdf_ref::normalize(brdf_ref::Dvec3{0.2, 1.0, -0.1});
  const brdf_ref::Dvec3 surface = brdf_ref::normalize(brdf_ref::Dvec3{-0.05, 1.0, 0.15});
  f64 dropped = -1.0;
  const brdf_ref::Dvec3 at_outline =
      water_ref::open_join(plane, 0.04, surface, 0.01, 0.0, &dropped);
  CHECK(brdf_ref::dot(at_outline, plane) == doctest::Approx(1.0).epsilon(1e-12));
  CHECK(dropped == doctest::Approx(0.04));
  const brdf_ref::Dvec3 whole = water_ref::open_join(plane, 0.04, surface, 0.01, 1.0, &dropped);
  CHECK(brdf_ref::dot(whole, surface) == doctest::Approx(1.0).epsilon(1e-12));
  CHECK(dropped == doctest::Approx(0.01));
  // The weight is the lift's own: an open body's outline fade, 0 at an outline in deep water (no
  // field: deep everywhere) and 1 once `fade_m` in; a closed body's 1 everywhere.
  gfx::WaterSurface s{};
  s.flags = gfx::k_water_surface_open;
  s.fade_m = 4.0f;
  const water_ref::Field f{};
  CHECK(water_ref::outline_fade(s, nullptr, f, 0.0) == doctest::Approx(0.0));
  CHECK(water_ref::outline_fade(s, nullptr, f, 4.0) == doctest::Approx(1.0));
  s.flags = 0u;
  CHECK(water_ref::outline_fade(s, nullptr, f, 0.0) == doctest::Approx(1.0));
}

#if ENGINE_WATER_TESTS_DUNES

namespace {

// A basin of the renderer's ground (40 m deep, 60 m in radius, in a plain at 0) holding an open sea
// at -1 m whose outline is a rectangle 24 m along x and 8 m along z, so the plane is drawn past the
// outline's far side over the basin's floor, near 39 m down. `extra` closes the body's fields.
std::string seam_scene(const char* extra) {
  return std::string(R"({
  "format": "engine.scene.v1",
  "name": "open-seam-test",
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 60, "depth": 40}]},
  "water": [{"name": "sea", "level_m": -1, "open": true, "shore_m": 0, "depth_fade_m": 12,
             "shape": {"polygon": [[-12, 0, -4], [12, 0, -4], [12, 0, 4], [-12, 0, 4]]},
             "wind_follow": false, "direction_deg": 90)") +
         extra + "}]\n}\n";
}

constexpr f64 k_level = -1.0;
constexpr f32 k_fov_y = 60.0f * 3.14159265f / 180.0f;
const WorldPos k_eye{0.0, 40.0, -26.0};
const WorldPos k_target{0.0, -1.0, 12.0};
constexpr u32 k_columns = 96;  // the columns each row's colour is the mean of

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

struct SeamShot {
  CapturedFrame frame;
  u32 water_instance = ~0u;
  WorldPos origin{};    // the body's instance: its centroid at the level
  bool lifted = false;  // the scene's water_lifted(): a body's mesh is displaced on the GPU
};

void shoot(const gfx::Device& device, const test::TempDir& tmp, const std::string& text,
           WaterQuality quality, SeamShot& out, f64 world_time_s = 3.0) {
  const std::string path = tmp.file("seam.json");
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
  }
  SceneDesc desc;
  std::string error;
  REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
  desc.ddc = tmp.file("ddc");
  SceneData data;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.water_quality = quality;
  settings.dither = false;  // each code its value rounded: the step's bound below
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.water_open_instance() != gfx::k_no_water_open);
  out.lifted = scene.water_lifted();
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = 480;
  rd.height = 320;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  FrameDesc frame;
  frame.camera.position = k_eye;
  frame.camera.target = k_target;
  frame.camera.fov_y = k_fov_y;
  frame.sky_time_s = 0.0;
  frame.world_time_s = world_time_s;
  CaptureChannels channels;
  channels.ids = true;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) {
      out.water_instance = i;
      // The instance's place: its cell and the translation column, the cell's local.
      const gfx::InstanceDesc& inst = data.instances[i];
      out.origin =
          to_world(WorldCell{inst.cell, Vec3{inst.rows[0].w, inst.rows[1].w, inst.rows[2].w}});
    }
  }
  REQUIRE(out.water_instance != ~0u);
  CapturedFrame warm;
  REQUIRE_MESSAGE(renderer.capture(frame, channels, warm, &error), error);
  REQUIRE_MESSAGE(renderer.capture(frame, channels, out.frame, &error), error);
}

// The rows of the middle column that look down at the level, nearest first, each with the
// body-local z its ray meets the level at, its colour as the mean over `k_columns` columns, and
// whether the middle column's pixel there is the body's mesh. A ray's z at the level does not
// depend on the column (the columns differ by the camera's right, which is horizontal).
struct Profile {
  std::vector<f64> z;
  std::vector<std::array<f64, 3>> color;
  std::vector<bool> mesh;
};

Profile profile(const SeamShot& shot) {
  const CapturedFrame& f = shot.frame;
  const f64 fx = k_target.x - k_eye.x, fy = k_target.y - k_eye.y, fz = k_target.z - k_eye.z;
  const f64 fl = std::sqrt(fx * fx + fy * fy + fz * fz);
  const f64 dx = fx / fl, dy = fy / fl, dz = fz / fl;
  // The camera's up: the world's, less its part along the view, unit.
  // Its x part is never read: the column's rays meet the level at a z that does not depend on it.
  const f64 ux = -dy * dx;
  const f64 ul = std::sqrt(ux * ux + (1.0 - dy * dy) * (1.0 - dy * dy) + dy * dz * dy * dz);
  const f64 uy = (1.0 - dy * dy) / ul;
  const f64 uz = -dy * dz / ul;
  const f64 rise = std::tan(0.5 * static_cast<f64>(k_fov_y));
  Profile p;
  const u32 x0 = f.width / 2 - k_columns / 2;
  for (u32 row = f.height; row-- > 0;) {
    const f64 ndc_y = 1.0 - (static_cast<f64>(row) + 0.5) / static_cast<f64>(f.height) * 2.0;
    const f64 ry = dy + ndc_y * rise * uy;
    const f64 rz = dz + ndc_y * rise * uz;
    if (!(ry < -1e-6)) break;  // this row and every one above it look at or over the horizon
    const f64 t = (k_level - k_eye.y) / ry;
    p.z.push_back(k_eye.z + t * rz - shot.origin.z);
    std::array<f64, 3> c{0.0, 0.0, 0.0};
    for (u32 x = x0; x < x0 + k_columns; ++x)
      for (u32 ch = 0; ch < 3; ++ch)
        c[ch] += static_cast<f64>(f.color[(row * f.width + x) * 4 + ch]);
    for (f64& v : c)
      v /= static_cast<f64>(k_columns);
    p.color.push_back(c);
    const u32 mid = row * f.width + f.width / 2;
    p.mesh.push_back(f.ids[mid * k_id_words] == shot.water_instance);
  }
  return p;
}

// **The step across an edge, and its bound** (W190). Rows k and k + 1 straddle the edge at `at`.
// The shading is smooth on either side of it (C1 there), and continuous across it once the two
// sides are one surface, so the true change over row k to k + 1 is its slope across that row's
// footprint, which lies between the slopes either side: at most the larger of the neighbouring
// rows' changes, each scaled by the ratio of the straddling row's footprint along z to theirs
// (perspective makes adjacent rows' footprints differ by a few percent).
//
// What a row's mean measures: the case draws with the output's dither off
// (`RenderSettings::dither`), so each pixel's stored code is its value rounded to the nearest code
// (display.slang's `display_stored`), within 0.5 of it, and so is the mean of any number of them.
// Two rows' means then differ by within 1 code of the true change, which enters three times: the
// true neighbouring changes are at most `left + 1` and `right + 1`, and the measured step at most
// the true one plus 1. The bound is max((left + 1) r_l, (right + 1) r_r) + 1 codes, channel by
// channel. A line — a jump of value — exceeds it by the jump. (With the dither on, its triangular
// code of noise made each pixel's worst case 1.5 codes and the bound's floor 6, and the line this
// case is for, about 5 codes across the outline with the join taken out, stayed under it.)
struct Step {
  bool found = false;
  usize k = 0;
  std::array<f64, 3> edge{};
  std::array<f64, 3> bound{};
};

constexpr f64 k_mean_codes = 0.5;  // a row's mean against its value: rounding, the dither off

Step step_at(const Profile& p, f64 at) {
  Step s;
  for (usize k = 1; k + 2 < p.z.size(); ++k) {
    if (!(p.z[k] < at && at <= p.z[k + 1])) continue;
    s.found = true;
    s.k = k;
    const f64 dz_e = p.z[k + 1] - p.z[k];
    const f64 r_l = dz_e / (p.z[k] - p.z[k - 1]);
    const f64 r_r = dz_e / (p.z[k + 2] - p.z[k + 1]);
    const f64 pair = 2.0 * k_mean_codes;  // two rows' means: 1 code
    for (u32 ch = 0; ch < 3; ++ch) {
      const f64 left = std::fabs(p.color[k][ch] - p.color[k - 1][ch]);
      const f64 right = std::fabs(p.color[k + 2][ch] - p.color[k + 1][ch]);
      s.edge[ch] = std::fabs(p.color[k + 1][ch] - p.color[k][ch]);
      s.bound[ch] = std::max((left + pair) * r_l, (right + pair) * r_r) + pair;
    }
    break;
  }
  return s;
}

void report(const char* what, const Step& s, const test::TempDir& tmp, const SeamShot& shot) {
  MESSAGE(std::string(what) << ": step " << s.edge[0] << ", " << s.edge[1] << ", " << s.edge[2]
                            << " against " << s.bound[0] << ", " << s.bound[1] << ", " << s.bound[2]
                            << " (row " << s.k << " from the bottom)");
  bool over = false;
  for (u32 ch = 0; ch < 3; ++ch)
    over = over || s.edge[ch] > s.bound[ch];
  if (over) {
    tmp.keep();
    CaptureFiles files;
    std::string why;
    (void)write_capture(tmp.path(), what, shot.frame, files, why);
  }
}

}  // namespace

// The mesh's edge, at both tiers, under a 5 m/s wind over a kilometre: the mesh is lifted, its
// displacement fading to the flat plane over `fade_m` in from the outline, which stands in deep
// water. The fade is `clamp(0.5 l0, 2, 30)` m (water_surf.cpp's `water_surface_of`), l0 the
// peak's deep-water wavelength: about 1.7 m at this wind and fetch, so 2 m, which at this view
// (about 0.2 m of z a row at the outline, 51 m off at 54 degrees down) is about ten rows. Until
// W190 its normal faded flat with the lift while the plane's waves stayed whole, so the outline
// drew as a line.
//
// **The bed is kept out of the measure.** At the high tier the bed under the mesh and under the
// plane is one wet bed since W164 (`water_pixel_volume`'s `under_water`; the case after this one
// holds it), but this case is the join's, so its water is made too deep and too dark for the bed
// to show: the floor is at least 30 m under the level at the
// outline (the basin is 40 m deep and the outline 4 m from its centre, a fifteenth of its radius),
// and `absorption` is at least 0.4 per metre in every channel, so light that reaches the bed and
// comes back has crossed at least 60 m of water and kept at most exp(-0.4 * 60) = 3.8e-11 of
// itself. Even a bed lit at 1,000 times the display's white (in linear, the exposure counted)
// then adds at most 3.8e-8 to a pixel's linear value, and the encode x^(1/2.2) is subadditive, so
// the code moves by at most 255 * (3.8e-8)^(1/2.2) = 0.11 of a code, wet or dry: under half a
// code, a share of the bound's 1-code floor no larger than that. The low tier takes no bed factor.
TEST_CASE("water open seam: a lifted open body's mesh meets its plane as one surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_seam_mesh");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(renderer_test::device_options(), &error), error);
  for (const WaterQuality quality : {WaterQuality::Low, WaterQuality::High}) {
    const bool high = quality == WaterQuality::High;
    INFO("tier: " << std::string(high ? "high" : "low"));
    SeamShot shot;
    shoot(device, tmp,
          seam_scene(R"(, "wind_m_s": 5, "fetch_km": 1, "absorption": [0.6, 0.4, 0.4])"), quality,
          shot);
    REQUIRE(shot.lifted);  // else the join is never reached and the case holds nothing
    const Profile p = profile(shot);
    const Step s = step_at(p, 4.0);  // the outline's far side, body-local z = 4 m
    REQUIRE(s.found);
    // The mesh this side of the outline and the plane past it: the outline stands at the level
    // there (the lift has faded to nothing in deep water), so the rows' z place it.
    CHECK(p.mesh[s.k - 1]);
    CHECK(p.mesh[s.k]);
    CHECK_FALSE(p.mesh[s.k + 1]);
    CHECK_FALSE(p.mesh[s.k + 2]);
    report(high ? "outline-high" : "outline-low", s, tmp, shot);
    for (u32 ch = 0; ch < 3; ++ch)
      CHECK(s.edge[ch] <= s.bound[ch]);
  }
  device.destroy();
}

namespace {

// `seam_scene`'s body and wind in a basin `basin_m` deep, its water clear: about pure water's
// absorption near 650, 550 and 450 nm (Pope and Fry 1997: 0.34, 0.06 and 0.01 per metre), rounded
// up, so the bed shows through metres of it in green and blue.
std::string bed_scene(u32 basin_m) {
  return std::string(R"({
  "format": "engine.scene.v1",
  "name": "open-seam-bed-test",
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 60, "depth": )") +
         std::to_string(basin_m) + R"(}]},
  "water": [{"name": "sea", "level_m": -1, "open": true, "shore_m": 0, "depth_fade_m": 12,
             "shape": {"polygon": [[-12, 0, -4], [12, 0, -4], [12, 0, 4], [-12, 0, 4]]},
             "wind_follow": false, "direction_deg": 90, "wind_m_s": 5, "fetch_km": 1,
             "absorption": [0.35, 0.06, 0.02]}]
}
)";
}

constexpr u32 k_bed_basin_m = 6;    // about 4.9 m of water at the outline: deep for these waves
constexpr u32 k_deep_basin_m = 40;  // seam_scene's: about 38 m, where the bed is all but gone

}  // namespace

// **The bed is one bed across a lifted open body's outline** (W164, 2026-12-14; water.md, "One
// count of the top"). The mesh's pixels and the plane's both shade through `water_pixel_volume`,
// whose bed under water takes saturation 1 and the film whole (`under_water`), and whose top is
// whole on both sides here: the body's `shore_m` is 0, so `top` is 1 under the mesh and under the
// plane alike. Until W164 only the mesh's caller wetted its bed (`bottom_s` in `water_pixel`) and
// the plane's stayed dry, a step at the outline wherever the bed shows. The water here is clear and
// about 4.9 m deep at the outline, deep water for the 1.7 m waves (so the lift and the join are as
// the case above has them), and the step across it is held to the same bound (`step_at`), the
// output's dither off.
//
// **What the revert moves, derived from the frame.** The revert is the form before W164:
// `water_pixel_volume`'s `wet_s` its caller's `bared_s` alone, with the mesh's call in
// `water_pixel` passing saturation 1 wherever it has depth, so the mesh's bed is wet and the
// plane's dry. It multiplies the plane's bed, channel by channel, by a / D(a) for a ground of
// albedo a — Lekner and Dorf's wet albedo at a whole film is D(a) = a (1 - r_e)(1 - r_i) /
// (1 - r_i a), `wet_reference::albedo(a, 1, 0.5, 1)` — and leaves the water over it as it is, so it
// adds k = a / D(a) - 1 of the bed's own share of the plane's light. The bed under the plane's row
// (its points within 9 m of the middle in x and 4 to 7 m along z, all within 11 m of the basin's
// centre) is the basin's floor, `terrain_surface` there: 0.36, 0.40, 0.22 linear. The case takes
// the brightest of nine points over that patch, channel by channel, and lifts it by one whole code
// of the 8-bit sRGB the terrain's colour is baked to (`bake_terrain_maps`): its half-code rounding
// and half a code more for a block compressor's endpoint over a patch of one colour. k falls as a
// rises, so that is the smallest k the drawn bed can have: 0.68, 0.65 and 0.82 (0.69, 0.65 and
// 0.82 at the floor's own values). The bed's share is at least the plane's light here less the
// same plane's over the 38 m basin (`k_deep_basin_m`): the deep shot has the same water over the
// first 4.9 m and adds only light of its own past it (more water's in-scatter, a dimmer bed), so
// the difference is no more than the bed's share. The move is then at least
// code(L + k (L - L_deep)) - code(L) in a channel, L the plane row's light, with the encode's 2.2
// power (display.slang's `display_encode`; with no sky the tone is the identity below its knee),
// and the case requires it to reach twice the step's bound in at least one channel: a frame in
// which the bed did not show enough to catch the revert fails here instead of holding nothing.
//
// **Which channel carries it, worked with the reference's terms.** The row is seen about 36
// degrees from the vertical, 26 under the surface (sin 36 / 1.333); the stand-in sun is 53 degrees
// up at 1 and its sky (0.55, 0.70, 0.90); the bed under the tier is lit by the sun and the ambient
// alone (no lamp reaches it, water.md). The bed, 4.95 m down (the bowl's depth (1 - r^2)^2 at
// r = 4 / 60 is 5.947 m under the plain, the level 1 m under it), is the floor's wet albedo times
// Lekner and Dorf's single count, 1.146: 0.244, 0.278, 0.138 (the ground's material factor is 1,
// white, over the baked map, so the map's colour is the albedo); lit by the sun at the bed's
// cosine, about 0.89, through 0.98 of the top, and the sky at 0.934, it sends up about 0.19, 0.25
// and 0.15 before the water. Down and back is about 11 m, which at the absorption here (and
// scattering of order 0.05 a metre) keeps about 0.012, 0.30 and 0.46, so the bed's share is about
// 0.002, 0.075 and 0.069 linear; the surface's Fresnel of the sky (0.025 at 36 degrees) and the
// in-scatter add about 0.04 more in each. Green: L near 0.115, code 95, and the revert's 0.65 x
// 0.075 makes it 112, about 17 codes; blue near 0.109, code 93, and 0.82 x 0.069 makes it 113,
// about 19 codes; red under a code. Twice a bound of 2.5 to 3 codes is 5 to 6, so the revert's
// own move is about three times it in green and blue. The case's prediction sits under that:
// L - L_deep is the bed's share less the in-scatter the 38 m column adds past 4.9 m (the most in
// blue, whose extinction is the least), so expect it to clear twice the bound by about two to one
// in green and by less in blue; red carries nothing.
TEST_CASE("water open seam: a lifted open body's mesh and its plane stand on one wet bed") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_seam_bed");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(renderer_test::device_options(), &error), error);
  // The bed under the plane's row, channel by channel, from the scene as it loads (the shots below
  // load it the same way): the brightest of nine points over the row's patch of the basin's floor,
  // one whole code of the bake's 8-bit sRGB above it.
  const auto one_code_up = [](f64 a) {
    const f64 s = a <= 0.0031308 ? 12.92 * a : 1.055 * std::pow(a, 1.0 / 2.4) - 0.055;
    const f64 up = std::min(s + 1.0 / 255.0, 1.0);
    return up <= 0.04045 ? up / 12.92 : std::pow((up + 0.055) / 1.055, 2.4);
  };
  std::array<f64, 3> k_rev{};
  {
    const std::string path = tmp.file("bed.json");
    {
      std::ofstream file(path, std::ios::binary);
      file << bed_scene(k_bed_basin_m);
    }
    SceneDesc desc;
    REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
    desc.ddc = tmp.file("ddc");
    SceneData data;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    const TerrainSampler field(data.terrain);
    std::array<f64, 3> bed{0.0, 0.0, 0.0};
    for (const f32 x : {-9.0f, 0.0f, 9.0f}) {
      for (const f32 z : {4.0f, 5.5f, 7.0f}) {
        const TerrainSurface ground = terrain_surface(field, x, z);
        bed[0] = std::max(bed[0], static_cast<f64>(ground.albedo.x));
        bed[1] = std::max(bed[1], static_cast<f64>(ground.albedo.y));
        bed[2] = std::max(bed[2], static_cast<f64>(ground.albedo.z));
      }
    }
    namespace wet = gfx::wet_reference;
    for (u32 ch = 0; ch < 3; ++ch) {
      const f64 a = one_code_up(bed[ch]);
      k_rev[ch] = a / wet::albedo(a, 1.0, 0.5, 1.0) - 1.0;
    }
  }
  SeamShot clear;
  shoot(device, tmp, bed_scene(k_bed_basin_m), WaterQuality::High, clear);
  REQUIRE(clear.lifted);
  SeamShot deep;
  shoot(device, tmp, bed_scene(k_deep_basin_m), WaterQuality::High, deep);
  const Profile p = profile(clear);
  const Profile q = profile(deep);
  REQUIRE(q.z.size() == p.z.size());  // one camera, one level, one outline: the same rows
  const Step s = step_at(p, 4.0);
  REQUIRE(s.found);
  report("bed-high", s, tmp, clear);
  const usize plane = s.k + 1;  // the first row past the outline
  const auto lin = [](f64 code) { return std::pow(code / 255.0, 2.2); };
  const auto code_of = [](f64 v) { return 255.0 * std::pow(std::max(v, 0.0), 1.0 / 2.2); };
  bool catches = false;
  for (u32 ch = 0; ch < 3; ++ch) {
    CHECK(s.edge[ch] <= s.bound[ch]);
    const f64 light = lin(p.color[plane][ch]);
    const f64 bed_share = light - lin(q.color[plane][ch]);
    const f64 moved = code_of(light + k_rev[ch] * bed_share) - p.color[plane][ch];
    MESSAGE("channel " << ch << ": a revert moves the plane's row by at least " << moved
                       << " codes against twice the bound, " << 2.0 * s.bound[ch] << " (k "
                       << k_rev[ch] << ", the bed's share " << bed_share << " linear)");
    const bool caught = moved >= 2.0 * s.bound[ch];
    catches = catches || caught;
  }
  CHECK(catches);
  device.destroy();
}

namespace {

// `renderer.water.whitecaps` as a case asks for it, off again (its default) at the end.
struct Whitecaps {
  ~Whitecaps() { (void)tunables::apply_overrides("renderer.water.whitecaps=false"); }
  void set(bool on) {
    REQUIRE(tunables::apply_overrides(on ? "renderer.water.whitecaps=true"
                                         : "renderer.water.whitecaps=false"));
  }
};

}  // namespace

// **A sea's white crosses the outline** (W133; water.md, "Whitecaps and wind streaks"): the mesh's
// pixels and the plane's past it read one record and one function, at the same body-local point,
// clock and footprint, so whitecaps show no line where the one ends and the other begins.
// The step across the outline is held to the bound the case above holds the water to (`step_at`),
// the output's dither off and the water too dark for the bed to show.
//
// Two fetches for the two forms. Over 60 km, at 15 m/s, the caps are metres across and every row here
// (about 0.2 m of z) draws them near; there may be none at the outline at a given second, so the
// second is chosen by the double mirror, which has the picture's own table: of 128 through the
// clock's period the one with the most white in the mean over the rows' width at the outline. Over
// 50 m the caps are under 0.3 m and the same rows take the far tone, which is white at every second:
// at 20 m/s, whose mean white is 1.9 % and about five codes over water this dark. In both the
// row either side of the outline is lighter with the switch on than off by two codes at least in
// green, or the case holds nothing and fails.
TEST_CASE("water open seam: whitecaps cross a lifted open body's outline without a line") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_seam_whitecaps");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(renderer_test::device_options(), &error), error);
  Whitecaps whitecaps;
  for (const bool near_form : {true, false}) {
    INFO("form: " << std::string(near_form ? "near" : "far"));
    const std::string text =
        near_form
            ? seam_scene(R"(, "wind_m_s": 15, "fetch_km": 60, "absorption": [0.6, 0.4, 0.4])")
            : seam_scene(R"(, "wind_m_s": 20, "fetch_km": 0.05, "absorption": [0.6, 0.4, 0.4])");
    f64 at_s = 3.0;
    if (near_form) {
      const std::string path = tmp.file("table.json");
      {
        std::ofstream file(path, std::ios::binary);
        file << text;
      }
      SceneDesc desc;
      REQUIRE_MESSAGE(read_scene_file(path, desc, error), error);
      gfx::WaterWave waves[gfx::k_water_waves];
      gfx::WaterWhitecaps caps;
      for (const SceneMeshInfo& info : desc.mesh_info) {
        if (!info.water.has_value()) continue;
        REQUIRE(info.water->waves.size() == gfx::k_water_waves);
        for (u32 w = 0; w < gfx::k_water_waves; ++w)
          waves[w] = info.water->waves[w];
        caps = gfx::water_whitecaps_of(waves, 15.0, info.water->shading.direction,
                                       static_cast<f64>(info.water->fetch_m));
      }
      REQUIRE(caps.cover > 0.0f);
      f64 most = -1.0;
      for (u32 s = 0; s < 128; ++s) {
        const f64 t = 8.0 * static_cast<f64>(s);
        f64 white = 0.0;
        for (u32 i = 0; i <= 36; ++i)
          white += water_ref::whitecaps(caps, waves, -9.0 + 0.5 * static_cast<f64>(i), 4.0, t, 0.25,
                                        37.0);
        if (white > most) {
          most = white;
          at_s = t;
        }
      }
      MESSAGE("the mirror's white at the outline: " << most / 37.0 << " at " << at_s << " s");
    }
    whitecaps.set(true);
    SeamShot on;
    shoot(device, tmp, text, WaterQuality::High, on, at_s);
    whitecaps.set(false);
    SeamShot off;
    shoot(device, tmp, text, WaterQuality::High, off, at_s);
    const Profile p = profile(on);
    const Profile q = profile(off);
    REQUIRE(q.z.size() == p.z.size());
    const Step s = step_at(p, 4.0);
    REQUIRE(s.found);
    CHECK(p.mesh[s.k]);
    CHECK_FALSE(p.mesh[s.k + 1]);
    report(near_form ? "whitecaps-near" : "whitecaps-far", s, tmp, on);
    for (u32 ch = 0; ch < 3; ++ch)
      CHECK(s.edge[ch] <= s.bound[ch]);
    const f64 mesh_white = p.color[s.k][1] - q.color[s.k][1];
    const f64 plane_white = p.color[s.k + 1][1] - q.color[s.k + 1][1];
    MESSAGE("green, on less off: the mesh's row " << mesh_white << " codes, the plane's "
                                                  << plane_white);
    CHECK(mesh_white >= 2.0);
    CHECK(plane_white >= 2.0);
  }
  device.destroy();
}

#endif  // ENGINE_WATER_TESTS_DUNES
