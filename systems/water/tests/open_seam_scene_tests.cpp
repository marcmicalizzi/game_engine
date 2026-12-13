// An open body meets its own outline and its depth map's square without a line (roadmap W190,
// 2026-12-13; docs/subsystems/water.md, "To the horizon"). Seen from far up, the plane past an open
// body's outline was a straight-edged region of lighter or darker water at two places: the edge of
// the depth map's square, where the plane's depth went from the map's ground under the plane's
// point to the ground the ray meets past it (on a slope seen at a slant, metres apart), and the
// mesh's own edge, where a lifted body's shading had faded flat with its displacement while the
// plane's waves are whole, and its bed was wet where the plane's was dry.
//
// The reference's half is checked with no device: `water_reference.h`'s `open_depth` is the map at
// the square's edge on both sides and the far ground half a side out, and `open_join` is the plane
// at the outline and the surface where the lift is whole. On a GPU, an open rectangle in a basin of
// the renderer's ground is seen from 40 m up along +z; every pixel of the frame's middle column
// meets the level at a body-local z the case computes from the camera alone (the column's rays have
// no part along x), so the rows either side of each edge are known, and the colour of each row is
// the mean over 96 columns, where the z is the same. Each edge's one-row step is held to what the
// shading's own slope either side of it allows (`step_bound`).
#include <core/math/math.h>
#include <core/math/world.h>
#include <domain/gfx/device.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>
#include <water_reference.h>  // domain/gfx/tests

using namespace engine;
using namespace engine::renderer;

namespace {

// A depth map as gfx::set_water_depth_map frames it: `n` texels a side over a square of `side_m`
// centred on the body, the ground sloping so the depth is 2 + 0.1 x.
struct ReferenceMap {
  std::vector<u16> texels;
  water_ref::DepthMap map;
};

ReferenceMap reference_map(u32 n, f64 side_m) {
  ReferenceMap r;
  const f64 texel = side_m / static_cast<f64>(n - 1);
  const f64 origin = -0.5 * side_m;
  const f64 deepest = 2.0 + 0.1 * (0.5 * side_m);
  r.texels.resize(static_cast<usize>(n) * n);
  for (u32 j = 0; j < n; ++j)
    for (u32 i = 0; i < n; ++i) {
      const f64 x = origin + static_cast<f64>(i) * texel;
      const f64 d = 2.0 + 0.1 * x;
      r.texels[static_cast<usize>(j) * n + i] =
          static_cast<u16>(std::clamp(std::floor(d / deepest * 65535.0 + 0.5), 0.0, 65535.0));
    }
  r.map.texels = r.texels.data();
  r.map.size = n;
  r.map.u0 = (0.5 - origin / texel) / static_cast<f64>(n);
  r.map.v0 = r.map.u0;
  r.map.uv_per_m = 1.0 / (texel * static_cast<f64>(n));
  r.map.half_texel = 0.5 / static_cast<f64>(n);
  r.map.depth_max = deepest;
  return r;
}

}  // namespace

TEST_CASE("water open seam: the reference's plane depth is the map at its square's edge") {
  const ReferenceMap r = reference_map(64, 10.0);
  // The square's +x edge in body-local metres: the map's UV reaches 1 there.
  const f64 edge_x = (1.0 - r.map.u0) / r.map.uv_per_m;
  const f64 half_side = 0.5 / r.map.uv_per_m;
  for (const bool has_hit : {true, false}) {
    // A ground the ray meets 3 m deeper than the map's border, or none.
    const f64 border = water_ref::depth_sample(r.map, edge_x, 0.0);
    const f64 hit = border + 3.0;
    bool in_map = false;
    const f64 inside = water_ref::open_depth(r.map, edge_x - 1e-6, 0.0, has_hit, hit, &in_map);
    CHECK(in_map);
    const f64 outside = water_ref::open_depth(r.map, edge_x + 1e-6, 0.0, has_hit, hit, &in_map);
    CHECK_FALSE(in_map);
    // One source either side: the map's clamped border, to the share a micrometre past it hands on.
    CHECK(std::fabs(outside - inside) < 1e-6);
    // Half a side out it is the far ground's whole.
    const f64 far = has_hit ? hit : water_ref::k_open_deep;
    const f64 there = water_ref::open_depth(r.map, edge_x + half_side, 0.0, has_hit, hit);
    CHECK(std::fabs(there - far) <= 1e-9 * far);
    // And between, it goes from one to the other without turning back.
    f64 last = inside;
    for (u32 k = 1; k <= 64; ++k) {
      const f64 x = edge_x + half_side * static_cast<f64>(k) / 64.0;
      const f64 d = water_ref::open_depth(r.map, x, 0.0, has_hit, hit);
      CHECK(d >= last - 1e-12);
      last = d;
    }
  }
}

TEST_CASE("water open seam: the reference's join is the plane at the outline, the surface inside") {
  const brdf_ref::Dvec3 plane = brdf_ref::normalize(brdf_ref::Dvec3{0.2, 1.0, -0.1});
  const brdf_ref::Dvec3 surface = brdf_ref::normalize(brdf_ref::Dvec3{-0.05, 1.0, 0.15});
  f64 dropped = -1.0;
  const brdf_ref::Dvec3 at_outline = water_ref::open_join(plane, 0.04, surface, 0.01, 0.0, &dropped);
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

// A basin of the renderer's ground (8 m deep, 60 m in radius, in a plain at 0) holding an open sea
// at -1 m whose outline is a rectangle 24 m along x and 8 m along z: its depth map's square is 24 m
// a side, so along z it reaches 8 m past the outline, and the plane is drawn on both sides of the
// square's edge over the basin's slope. `extra` closes the body's fields.
std::string seam_scene(const char* extra) {
  return std::string(R"({
  "format": "engine.scene.v1",
  "name": "open-seam-test",
  "terrain": {"size": 129, "extent": 128, "seed": 2, "dune_height": 0,
              "basins": [{"center": [0, 0], "radius": 60, "depth": 8}]},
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
  if (!probe.create(gfx::DeviceOptions{}, &why)) {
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
  WorldPos origin{};  // the body's instance: its centroid at the level
  // The depth map's frame (SceneWaterDepth's): texels a side, texel (0, 0)'s body-local z, spacing.
  u32 map_size = 0;
  f64 map_origin_z = 0.0;
  f64 map_texel_m = 0.0;
};

void shoot(const gfx::Device& device, const test::TempDir& tmp, const std::string& text,
           WaterQuality quality, SeamShot& out) {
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
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  REQUIRE(check_availability(resolved, device.features()) == RenderAvailability::Ok);
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  REQUIRE(scene.water_open_instance() != gfx::k_no_water_open);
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
  frame.world_time_s = 3.0;
  CaptureChannels channels;
  channels.ids = true;
  for (u32 i = 0; i < data.instances.size(); ++i) {
    const u32 mesh = data.instances[i].mesh;
    if (mesh < data.mesh_info.size() && data.mesh_info[mesh].water.has_value()) {
      out.water_instance = i;
      out.origin = data.instances[i].origin;
      const SceneWaterDepth& map = data.mesh_info[mesh].water->depth;
      out.map_size = map.size;
      out.map_origin_z = static_cast<f64>(map.origin.y);
      out.map_texel_m = static_cast<f64>(map.texel_m);
    }
  }
  REQUIRE(out.water_instance != ~0u);
  REQUIRE(out.map_size >= 2u);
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
        c[ch] += static_cast<f64>(f.color[(static_cast<usize>(row) * f.width + x) * 4 + ch]);
    for (f64& v : c)
      v /= static_cast<f64>(k_columns);
    p.color.push_back(c);
    const usize mid = static_cast<usize>(row) * f.width + f.width / 2;
    p.mesh.push_back(f.ids[mid * k_id_words] == shot.water_instance);
  }
  return p;
}

// **The step across an edge, and its bound** (W190). Rows k and k + 1 straddle the edge at `at`.
// The shading is smooth on either side of it (C1 there), and continuous across it once the two
// sides are one surface, so the true change over row k to k + 1 is its slope across that row's
// footprint, which lies between the slopes either side: at most the larger of the neighbouring
// rows' changes, each scaled by the ratio of the straddling row's footprint along z to theirs
// (perspective makes adjacent rows' footprints differ by a few percent). Each mean of 8-bit codes
// is within half a code of its true value, so a measured change is within one code of the true
// one: the bound is max((left + 1) r_l, (right + 1) r_r) + 1 codes, channel by channel. A line —
// a jump of value — exceeds it by the jump.
struct Step {
  bool found = false;
  usize k = 0;
  std::array<f64, 3> edge{};
  std::array<f64, 3> bound{};
};

Step step_at(const Profile& p, f64 at) {
  Step s;
  for (usize k = 1; k + 2 < p.z.size(); ++k) {
    if (!(p.z[k] < at && at <= p.z[k + 1])) continue;
    s.found = true;
    s.k = k;
    const f64 dz_e = p.z[k + 1] - p.z[k];
    const f64 r_l = dz_e / (p.z[k] - p.z[k - 1]);
    const f64 r_r = dz_e / (p.z[k + 2] - p.z[k + 1]);
    for (u32 ch = 0; ch < 3; ++ch) {
      const f64 left = std::fabs(p.color[k][ch] - p.color[k - 1][ch]);
      const f64 right = std::fabs(p.color[k + 2][ch] - p.color[k + 1][ch]);
      s.edge[ch] = std::fabs(p.color[k + 1][ch] - p.color[k][ch]);
      s.bound[ch] = std::max((left + 1.0) * r_l, (right + 1.0) * r_r) + 1.0;
    }
    break;
  }
  return s;
}

void report(const char* what, const Step& s, const test::TempDir& tmp, const SeamShot& shot) {
  MESSAGE(what << ": step " << s.edge[0] << ", " << s.edge[1] << ", " << s.edge[2] << " against "
               << s.bound[0] << ", " << s.bound[1] << ", " << s.bound[2] << " (row " << s.k
               << " from the bottom)");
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

// The square's edge, at the low tier, where the shade is the depth's alone (the body colour faded
// over `depth_fade_m` and the slant's absorption; a still body, so no wave moves it). Until W190 the
// plane past the square took the ground its ray meets: from 40 m up at this slant the ray runs on
// about 0.9 m along z for every metre under the level, up the basin's side, so that ground stands
// higher than the map's ground under the plane's point by the slope times that run.
TEST_CASE("water open seam: the plane's shade is one surface across its depth map's square") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_seam_square");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  SeamShot shot;
  shoot(device, tmp, seam_scene(R"(, "wave_amplitude_m": 0)"), WaterQuality::Low, shot);
  // The square's far edge along z, body-local: half a texel past the last texel's centre, where
  // the map's UV reaches 1 (gfx::set_water_depth_map).
  const f64 edge =
      shot.map_origin_z + (static_cast<f64>(shot.map_size) - 0.5) * shot.map_texel_m;
  const Profile p = profile(shot);
  const Step s = step_at(p, edge);
  REQUIRE(s.found);
  // Both rows either side are the plane's, not the mesh's (the outline is 8 m nearer).
  for (usize k = s.k - 1; k <= s.k + 2; ++k)
    CHECK_FALSE(p.mesh[k]);
  report("square", s, tmp, shot);
  for (u32 ch = 0; ch < 3; ++ch)
    CHECK(s.edge[ch] <= s.bound[ch]);
  device.destroy();
}

// The mesh's edge, at the high tier, under a 5 m/s wind over a kilometre: the mesh is lifted, its
// displacement fading to the flat plane over `fade_m` in from the outline, which stands in 7 m of
// water (deep for these waves). Until W190 its normal faded flat with the lift while the plane's
// waves stayed whole, and its bed was wet where the plane's was dry (W161's factor on the mesh
// alone), so the outline drew as a line.
TEST_CASE("water open seam: a lifted open body's mesh meets its plane as one surface") {
  if (!gpu_here()) return;
  const test::TempDir tmp("water_open_seam_mesh");
  gfx::Device device;
  std::string error;
  REQUIRE_MESSAGE(device.create(gfx::DeviceOptions{}, &error), error);
  SeamShot shot;
  shoot(device, tmp, seam_scene(R"(, "wind_m_s": 5, "fetch_km": 1)"), WaterQuality::High, shot);
  const Profile p = profile(shot);
  const Step s = step_at(p, 4.0);  // the outline's far side, body-local z = 4 m
  REQUIRE(s.found);
  // The mesh this side of the outline and the plane past it: the outline stands at the level
  // there (the lift has faded to nothing in deep water), so the rows' z place it.
  CHECK(p.mesh[s.k - 1]);
  CHECK(p.mesh[s.k]);
  CHECK_FALSE(p.mesh[s.k + 1]);
  CHECK_FALSE(p.mesh[s.k + 2]);
  report("outline", s, tmp, shot);
  for (u32 ch = 0; ch < 3; ++ch)
    CHECK(s.edge[ch] <= s.bound[ch]);
  device.destroy();
}

#endif  // ENGINE_WATER_TESTS_DUNES
