// The steps between the sward's levels (roadmap G236; docs/experiments/grass-sward.md, "The steps
// between the sward's levels (G236)"). The owner, 2026-11-28: grass needs "good LOD levels ... that
// aren't jarring". These cases make the step a number: a strip of patches seen from a walker's eye
// (1.7 m, grazing) and from 10 m up, on flat ground and on a 15-degree slope, at noon and at a low
// sun with and against the light, drawn one frame before and one frame after it changes level
// with everything else held (the same eye, the same gust phase, no accumulation), and compared as
// coverage, mean colour (CIE 1976 ΔE*ab), the top edge's height and the pixels that change by more
// than 10 ΔE*ab (sward_steps.h). The hand-offs are counted from the code:
//
//   H1  the near rung to the coarse rung inside the near form's cluster DAG, by projected error
//       (the distance the CPU cut finds, printed below);
//   H2  the near form to the card form across the band of distance (`renderer.flora.sward_near_m`,
//       the band's centre: both forms whole, the step the band spreads over its width). Here it is
//       the near form's own DAG forced to its card rung (`lod_px` 1000), the rung the card form is
//       cut from, not the band's two instances: the fixture has no hand-off pair;
//   H3  the card form to nothing at the next ring's outer edge (160 m here, where the world's
//       second ring ends at its least).
//
// The load-in's ramp (a tile's blades fading in over 30 frames) and the far field coming to rest
// (`renderer.flora.field_rest_m`) are motion over frames, not a level of the picture; the walk's
// rates are counted on the CPU (`crossings_per_second`). The case's checks are counts: H1 is no
// nearer than the coarse rung's geometric error allows (a check of the CPU cut, so it holds with
// no device too), each side of each pair drew the level it was asked for, a strip handed to
// nothing drew nothing, and at least one configuration was measured; the table is the measure.
// `ENGINE_SWARD_STEPS_HEIGHT` (2160 for the owner's 3840 x 2160) sets the frame's height, 1080 by
// default so the suites' run stays small.

#include "shadow_fixture.h"
#include "sward_steps.h"

#include <doctest/doctest.h>

#if ENGINE_RENDERER_TESTS_FLORA
#include <domain/geometry/cluster_lod.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>

#include <test_temp_dir.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>
#endif

using namespace engine;
using namespace engine::renderer;

TEST_CASE("sward steps: the tool's colour, step and walk arithmetic") {
  using namespace sward_steps;
  const u8 white[3] = {255, 255, 255}, black[3] = {0, 0, 0}, grey[3] = {119, 119, 119};
  CHECK(lab_of_srgb8(white).l == doctest::Approx(100.0).epsilon(1e-4));
  CHECK(std::abs(lab_of_srgb8(white).a) < 1e-3);
  CHECK(std::abs(lab_of_srgb8(white).b) < 1e-3);
  CHECK(lab_of_srgb8(black).l == doctest::Approx(0.0));
  CHECK(lab_of_srgb8(grey).l == doctest::Approx(50.0).epsilon(0.01));  // sRGB 119 is L* 50
  CHECK(delta_e76(lab_of_srgb8(grey), lab_of_srgb8(grey)) == 0.0);
  // A 4 x 4 frame: the strip (instance 1) is a column two pixels tall in `a` and three in `b`,
  // white on black, so b covers 1.5 times a, its top is a pixel higher and the one pixel it adds
  // changes by L* 100.
  CapturedFrame a, b;
  for (u32 i = 0; i < 16 * k_id_words; ++i) {
    a.ids.push_back(0u);
    b.ids.push_back(0u);
  }
  for (u32 i = 0; i < 64; ++i) {
    a.color.push_back(0);
    b.color.push_back(0);
  }
  auto paint = [](CapturedFrame& f, u32 x, u32 y) {
    const u32 px = y * 4 + x;
    f.ids[px * k_id_words] = 1;
    for (u32 c = 0; c < 3; ++c)
      f.color[px * 4 + c] = 255;
  };
  paint(a, 1, 2);
  paint(a, 1, 3);
  paint(b, 1, 1);
  paint(b, 1, 2);
  paint(b, 1, 3);
  const Step s = measure_step(a, b, 4, 4, 1, 2, 10.0);
  CHECK(s.pixels_a == 2);
  CHECK(s.pixels_b == 3);
  CHECK(s.window == 3);
  CHECK(s.coverage_ratio == doctest::Approx(1.5));
  CHECK(s.de_covered == doctest::Approx(0.0).epsilon(1e-6));  // white either side
  CHECK(s.silhouette_px == doctest::Approx(1.0));
  CHECK(s.changed_share == doctest::Approx(1.0 / 3.0));
  // The walk's count against the flux it estimates, speed * 2 d sin(half_fov) / cell², within 5 %.
  const f64 half = 0.7470;  // 42.8 degrees: a 16:9 frame's half width at a 55-degree height
  for (const f64 d : {12.0, 25.0, 60.0}) {
    for (const f64 v : {1.4, 4.5}) {
      const f64 counted = crossings_per_second(d, v, half, 1.0, 60.0, 10.0);
      const f64 flux = v * 2.0 * d * std::sin(half);
      CAPTURE(d);
      CAPTURE(v);
      CHECK(counted == doctest::Approx(flux).epsilon(0.05));
    }
  }
}

#if ENGINE_RENDERER_TESTS_FLORA

namespace {

using namespace engine::renderer::shadow_fixture;

// The patch: the default full-density sward (`solve_sward`'s defaults, the reference patch of
// grass-sward.md's coverage table), perennial ryegrass, a 1 m cell, its card at the cook's fit.
constexpr const char* k_patch =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","seed":8801}})";
// G248 (grass-sward.md, "The card's coverage tile by tile (G248)"): the patch's card atlas is held
// tile by tile by default since G266; `ENGINE_SWARD_STEPS_CARD_TILE=0` names it off, the atlas G236
// measured.
constexpr const char* k_patch_whole_atlas =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","seed":8801,)"
    R"("card_tile_coverage":false}})";

std::string slashes(const std::filesystem::path& p) {
  std::string s = p.string();
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}

std::string base64(const std::vector<u8>& bytes) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < bytes.size(); i += 3) {
    const u32 b0 = bytes[i];
    const u32 b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0u;
    const u32 b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0u;
    const u32 triple = (b0 << 16) | (b1 << 8) | b2;
    out += table[(triple >> 18) & 63u];
    out += table[(triple >> 12) & 63u];
    out += i + 1 < bytes.size() ? table[(triple >> 6) & 63u] : '=';
    out += i + 2 < bytes.size() ? table[triple & 63u] : '=';
  }
  return out;
}

// The ground: one 800 m square at y = 0 facing up, a soil-and-litter brown at roughness 0.9 (the
// floor G141 composes under a sward is darker and browner than the canopy; this is a stand-in for
// it, said as one).
bool write_ground(const std::string& path) {
  const f32 h = 400.0f;
  const f32 positions[12] = {-h, 0, -h, -h, 0, h, h, 0, h, h, 0, -h};
  const f32 normals[12] = {0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0};
  const f32 uvs[8] = {0, 0, 0, 1, 1, 1, 1, 0};
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};  // counter-clockwise seen from above
  std::vector<u8> buffer;
  auto put = [&](const void* p, std::size_t n) {
    const auto* bytes = static_cast<const u8*>(p);
    buffer.insert(buffer.end(), bytes, bytes + n);
  };
  put(positions, sizeof positions);  // 48
  put(normals, sizeof normals);      // 48
  put(uvs, sizeof uvs);              // 32
  put(indices, sizeof indices);      // 12
  const std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":"
      "[0.11,0.085,0.05,1],\"metallicFactor\":0,\"roughnessFactor\":0.9}}],"
      "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,"
      "\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\","
      "\"min\":[-400,0,-400],\"max\":[400,0,400]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},"
      "{\"bufferView\":3,\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
      "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":32},"
      "{\"buffer\":0,\"byteOffset\":128,\"byteLength\":12}],"
      "\"buffers\":[{\"byteLength\":140,\"uri\":\"data:application/octet-stream;base64," +
      base64(buffer) + "\"}]}";
  std::ofstream f(path, std::ios::binary);
  f << json;
  return f.good();
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

constexpr f64 k_pi_d = 3.14159265358979323846;
constexpr f32 k_fov_y = 0.9599310886f;  // the renderer's 55 degrees

bool card_tile_held() {
  long on = 1;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_SWARD_STEPS_CARD_TILE") == 0 && v != nullptr)
    on = std::strtol(v, nullptr, 10);
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_SWARD_STEPS_CARD_TILE");
  if (v != nullptr) on = std::strtol(v, nullptr, 10);
#endif
  return on != 0;
}

u32 frame_height() {
  long h = 0;
#if defined(_WIN32)
  char* v = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&v, &size, "ENGINE_SWARD_STEPS_HEIGHT") == 0 && v != nullptr)
    h = std::strtol(v, nullptr, 10);
  std::free(v);
#else
  const char* v = std::getenv("ENGINE_SWARD_STEPS_HEIGHT");
  if (v != nullptr) h = std::strtol(v, nullptr, 10);
#endif
  return h >= 270 && h <= 4320 ? static_cast<u32>(h) : 1080u;
}

// A strip of `nx` x `nz` one-metre patches centred `d` metres out along `azimuth` radians from the
// walking direction (-z), each turned by the golden angle from the last, the whole tipped by
// `slope` radians about x so the ground rises ahead.
struct Strip {
  u32 first = 0, end = 0;  // its instances
  f64 d = 0.0;
};

void add_strip(Vector<SceneInstance>& out, Strip& s, f64 d, f64 azimuth, u32 nx, u32 nz,
               Quat slope) {
  s.first = out.size();
  s.d = d;
  const f64 cx = d * std::sin(azimuth), cz = -d * std::cos(azimuth);
  for (u32 j = 0; j < nz; ++j) {
    for (u32 i = 0; i < nx; ++i) {
      SceneInstance p;
      p.mesh = 1;
      const Vec3 local{static_cast<f32>(cx + (i + 0.5) - nx * 0.5), 0.0f,
                       static_cast<f32>(cz + (j + 0.5) - nz * 0.5)};
      p.transform.position = rotate(slope, local);
      const u32 k = out.size();
      const Quat yaw = quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f},
                                            static_cast<f32>(std::fmod(k * 2.39996, 2.0 * k_pi_d)));
      p.transform.rotation = slope * yaw;
      out.push_back(p);
    }
  }
  s.end = out.size();
}

struct Config {
  const char* name;
  bool traced;     // the owner's raster rt and shadows rt; else hardware and the cascaded maps
  f32 eye_m;       // the eye's height
  f32 slope_deg;   // the ground's rise ahead
  f32 sun_az_deg;  // 90: behind the viewer (with the light); 270: ahead (against it)
  f32 sun_el_deg;
};

}  // namespace

TEST_CASE("sward steps: each hand-off's step, the patch drawn either side of its level change") {
  // The CPU cook, the CPU cut and the walk come first and need no device, so the card (and the
  // machine's GPU lock, which the device takes) is held only for the frames.
  const test::TempDir tmp("renderer_sward_steps");
  REQUIRE(tmp.ok());
  const std::string ground = slashes(tmp.file("ground.gltf"));
  const std::string patch = slashes(tmp.file("patch.flora.json"));
  REQUIRE(write_ground(ground));
  const bool card_tile = card_tile_held();
  MESSAGE("the card atlas held " << std::string(card_tile ? "tile by tile (G248)" : "as a whole"));
  REQUIRE(write_text(patch, card_tile ? k_patch : k_patch_whole_atlas));
  const u32 height = frame_height();
  const u32 width = height * 16 / 9;
  const f32 proj = static_cast<f32>(height) * 0.5f / std::tan(k_fov_y * 0.5f);

  // ---- H1's distance, from the CPU cut of the patch's own DAG ----------------------------------
  // The cut of one patch at the frame's projection, threshold 1 px and the foliage threshold's
  // default, no fade, seen from a 1.7 m eye `d` metres away: the triangles of each DAG level it
  // draws, and the distances where that changes.
  f64 h1 = 0.0;
  f32 coarse_error = 0.0f;  // the coarse rung's geometric error: its clusters' own, the smallest
  {
    SceneDesc desc;
    desc.meshes.push_back(ground);
    desc.meshes.push_back(patch);
    desc.ddc = tmp.file("ddc");
    desc.cache = true;
    SceneInstance one;
    one.mesh = 1;
    desc.instances.push_back(one);
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    REQUIRE(data.parts.size() == 2);
    const geometry::ClusterMeshPart& part = data.parts[1];
    const Vector<u32>& coverage = data.sources[1].lod_coverage;
    u32 levels = 0;
    for (u32 c = 0; c < part.cluster_count; ++c)
      levels = std::max(levels, data.lod.lod[part.first_cluster + c].level + 1);
    MESSAGE("the patch: " << part.cluster_count << " clusters over " << levels
                          << " DAG levels, coverage errors "
                          << std::string(coverage.empty() ? "none" : "yes"));
    // What each level carries: its clusters, triangles, own and parent errors (mesh metres) and
    // coverage errors (the halves of `pack_lod_coverage`, own low), the smallest and largest.
    for (u32 l = 0; l < levels; ++l) {
      u32 clusters = 0, tris = 0;
      f32 own_lo = 3e38f, own_hi = 0.0f, par_lo = 3e38f, par_hi = 0.0f;
      f32 cov_lo = 3e38f, cov_hi = 0.0f, pcov_lo = 3e38f, pcov_hi = 0.0f;
      for (u32 c = 0; c < part.cluster_count; ++c) {
        const u32 g = part.first_cluster + c;
        const geometry::ClusterLodDesc& lod = data.lod.lod[g];
        if (lod.level != l) continue;
        ++clusters;
        tris += data.lod.mesh.clusters[g].triangle_count;
        own_lo = std::min(own_lo, lod.own_error);
        own_hi = std::max(own_hi, lod.own_error);
        par_lo = std::min(par_lo, lod.parent_error);
        par_hi = std::max(par_hi, lod.parent_error);
        if (!coverage.empty()) {
          const f32 own_c = geometry::f16_to_f32(static_cast<u16>(coverage[c] & 0xffffu));
          const f32 par_c = geometry::f16_to_f32(static_cast<u16>(coverage[c] >> 16));
          cov_lo = std::min(cov_lo, own_c);
          cov_hi = std::max(cov_hi, own_c);
          pcov_lo = std::min(pcov_lo, par_c);
          pcov_hi = std::max(pcov_hi, par_c);
        }
      }
      if (l == 1 && clusters > 0) coarse_error = own_lo;
      MESSAGE("level " << l << ": " << clusters << " clusters, " << tris << " triangles, own error "
                       << own_lo << ".." << own_hi << " m, parent " << par_lo << ".." << par_hi
                       << " m, coverage own " << cov_lo << ".." << cov_hi << " parent " << pcov_lo
                       << ".." << pcov_hi);
    }
    std::string last;
    for (f64 d = 1.0; d <= 400.0; d += 0.25) {
      geometry::LodView view;
      view.camera = Vec3{0.0f, 1.7f, static_cast<f32>(d)};
      view.proj_scale = proj;
      view.threshold_px = 1.0f;
      view.foliage_px = geometry::k_default_foliage_px;
      u32 by_level[8] = {};
      for (u32 c = 0; c < part.cluster_count; ++c) {
        const u32 g = part.first_cluster + c;
        const geometry::ClusterLodDesc& lod = data.lod.lod[g];
        const u32 cover = coverage.empty() ? geometry::k_lod_no_coverage : coverage[c];
        if (geometry::lod_selects(lod, view, cover))
          by_level[std::min(lod.level, 7u)] += data.lod.mesh.clusters[g].triangle_count;
      }
      std::string cut;
      for (u32 l = 0; l < std::min(levels, 8u); ++l)
        cut += (l ? "/" : "") + std::to_string(by_level[l]);
      if (cut != last) {
        MESSAGE("cut at " << d << " m (" << height << " rows): triangles by level " << cut);
        if (!last.empty() && h1 == 0.0) h1 = d;
        last = cut;
      }
    }
    // What the cut costs a walker: 1 m patches on a lattice ahead of a 1.7 m eye, inside the
    // frame's horizontal half-angle and out to the band's end (29 m, where the near form ends),
    // and the triangles the near form's cut draws for them.
    const f64 half_w = std::atan(std::tan(static_cast<f64>(k_fov_y) * 0.5) * 16.0 / 9.0);
    u64 meadow_tris = 0, meadow_clusters = 0;
    u32 meadow_patches = 0;
    for (i32 j = 0; j < 30; ++j) {
      for (i32 i = -30; i < 30; ++i) {
        const f64 x = i + 0.5, z = -(j + 0.5);
        const f64 d = std::sqrt(x * x + z * z);
        if (d > 29.0 || std::abs(std::atan2(x, -z)) > half_w) continue;
        ++meadow_patches;
        geometry::LodView view;
        view.camera = Vec3{static_cast<f32>(-x), 1.7f, static_cast<f32>(-z)};
        view.proj_scale = proj;
        view.threshold_px = 1.0f;
        view.foliage_px = geometry::k_default_foliage_px;
        for (u32 c = 0; c < part.cluster_count; ++c) {
          const u32 g = part.first_cluster + c;
          const u32 cover = coverage.empty() ? geometry::k_lod_no_coverage : coverage[c];
          if (geometry::lod_selects(data.lod.lod[g], view, cover)) {
            meadow_tris += data.lod.mesh.clusters[g].triangle_count;
            ++meadow_clusters;
          }
        }
      }
    }
    // The clusters as well as the triangles: under `--raster rt` each drawn cluster of a sward is a
    // cluster acceleration structure built from its pool block every frame.
    MESSAGE("the walker's meadow to 29 m ("
            << height << " rows): " << meadow_patches << " patches in the frame, " << meadow_tris
            << " triangles and " << meadow_clusters << " clusters in the near form's cut");
  }
  REQUIRE(h1 > 0.0);
  REQUIRE(coarse_error > 0.0f);
  // H1 is where the coarse rung's geometric error is a pixel off (less the patch's sphere, and the
  // 0.25 m step of the walk above): the blades are not handed to it nearer. Before G236 the
  // coverage word handed them over five times nearer (2.75 m at 1080 rows, against 12.25 m).
  CHECK(h1 >= 0.97 * static_cast<f64>(coarse_error) * static_cast<f64>(proj));

  // ---- the walk's rates (CPU) -----------------------------------------------------------------
  const f64 half_h = std::atan(std::tan(static_cast<f64>(k_fov_y) * 0.5) * 16.0 / 9.0);
  const f64 band_mid = 25.0, band_w = 8.0, ring_end = 160.0;
  for (const f64 v : {1.4, 4.5}) {
    MESSAGE("walk at " << v
                       << " m/s, 1 m patches, 60 fps: patches a second changing level in the "
                          "frame: H1 ("
                       << h1 << " m) "
                       << sward_steps::crossings_per_second(h1, v, half_h, 1.0, 60.0, 4.0)
                       << ", H2 entering the band (21 m) "
                       << sward_steps::crossings_per_second(21.0, v, half_h, 1.0, 60.0, 4.0)
                       << ", H3 (" << ring_end << " m) "
                       << sward_steps::crossings_per_second(ring_end, v, half_h, 1.0, 60.0, 4.0)
                       << "; inside the band a patch's share moves " << 100.0 * v / (60.0 * band_w)
                       << " % a frame");
  }

  // ---- the fixture -----------------------------------------------------------------------------
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Config configs[] = {
      {"traced walker flat noon", true, 1.7f, 0.0f, 90.0f, 60.0f},
      {"traced walker flat low-with", true, 1.7f, 0.0f, 90.0f, 10.0f},
      {"traced walker flat low-against", true, 1.7f, 0.0f, 270.0f, 10.0f},
      {"traced walker slope noon", true, 1.7f, 15.0f, 90.0f, 60.0f},
      {"traced 10m flat noon", true, 10.0f, 0.0f, 90.0f, 60.0f},
      {"traced 10m flat low-against", true, 10.0f, 0.0f, 270.0f, 10.0f},
      {"maps walker flat noon", false, 1.7f, 0.0f, 90.0f, 60.0f},
      {"maps walker flat low-against", false, 1.7f, 0.0f, 270.0f, 10.0f},
      {"maps 10m flat noon", false, 10.0f, 0.0f, 90.0f, 60.0f},
  };
  u32 measured = 0;
  for (const Config& cfg : configs) {
    CAPTURE(cfg.name);
    const Quat slope = quat_from_axis_angle(
        Vec3{1, 0, 0}, static_cast<f32>(static_cast<f64>(cfg.slope_deg) * k_pi_d / 180.0));
    SceneDesc desc;
    desc.meshes.push_back(ground);
    desc.meshes.push_back(patch);
    desc.ddc = tmp.file("ddc");
    desc.cache = true;
    SceneInstance floor;
    floor.mesh = 0;
    floor.transform.rotation = slope;
    desc.instances.push_back(floor);
    Strip a, b, c;
    add_strip(desc.instances, a, h1, -0.45, 4, 4, slope);
    add_strip(desc.instances, b, band_mid, 0.0, 4, 4, slope);
    add_strip(desc.instances, c, ring_end, 0.30, 16, 24, slope);
    SceneData data;
    std::string error;
    REQUIRE_MESSAGE(load_scene(desc, data, error), error);
    RenderSettings settings;
    settings.raster = cfg.traced ? RasterMode::RayTrace : RasterMode::Hardware;
    settings.shadows = cfg.traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
    settings.lights = false;
    settings.lod_fade =
        0.0f;  // the levels themselves: the fade spreads the step, it does not size it
    settings.sun_azimuth_deg = cfg.sun_az_deg;
    settings.sun_elevation_deg = cfg.sun_el_deg;
    ResolvedSettings resolved;
    resolve_settings(settings, gpu.device.features(), &data, resolved);
    if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
      MESSAGE(std::string(cfg.name) << ": not on this device");
      continue;
    }
    if (!resolved.flora_motion) {
      MESSAGE(std::string(cfg.name) << ": the field is not posed here");
      continue;
    }
    GpuScene scene;
    REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
    SceneRenderer renderer;
    SceneRenderer::Desc rd;
    rd.width = width;
    rd.height = height;
    REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
    if (measured == 0) {
      MESSAGE("textures: " << scene.textures_built() << " built, " << scene.textures_decoded()
                           << " decoded");
    }
    FrameDesc frame;
    frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, cfg.eye_m, 0.0f});
    const Vec3 look{0.0f, 0.0f, cfg.eye_m > 5.0f ? -45.0f : -30.0f};
    const Vec3 target = rotate(slope, look);
    frame.camera.target = absolute(WorldPos::origin(), target);
    CaptureChannels channels;
    channels.color = true;
    channels.ids = true;
    // Each frame twice: the second is the one measured, with the first's Hi-Z behind it.
    auto shot = [&](f32 lod_px, CapturedFrame& out) {
      frame.lod_px = lod_px;
      REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
      REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
    };
    // The DAG levels a strip's pixels came from on one side.
    auto levels_of = [&](const CapturedFrame& f, const Strip& s, u32 out[3]) {
      out[0] = out[1] = out[2] = 0;
      for (u32 px = 0; px < width * height; ++px) {
        const u32 inst = f.ids[px * k_id_words];
        if (inst < s.first || inst >= s.end) continue;
        const u32 cl = f.ids[px * k_id_words + 1];
        const u32 level = cl < data.lod.lod.size() ? data.lod.lod[cl].level : 0u;
        ++out[std::min(level, 2u)];
      }
    };
    CapturedFrame fine, coarse, whole, cards, none;
    // H1's two sides: half and one and a half times the threshold, so the strip is the near rung
    // alone before and the coarse rung alone after. The card rung's switch is about 2.5 times
    // H1's distance, so twice the threshold reached it on the strip's far side from 10 m up at
    // 1080 rows; one and a half keeps every strip of every configuration short of it.
    shot(0.5f, fine);
    shot(1.5f, coarse);
    shot(1.0f, whole);
    shot(1000.0f, cards);
    Vector<u32> moved;
    Vector<SceneInstance> away;
    for (u32 i = c.first; i < c.end; ++i) {
      moved.push_back(i);
      SceneInstance p = desc.instances[i];
      p.transform.position.z += 5000.0f;  // behind the eye, out of every view
      away.push_back(p);
    }
    REQUIRE_MESSAGE(
        renderer.move_instances(std::span<const u32>(moved.data(), moved.size()),
                                std::span<const SceneInstance>(away.data(), away.size()), &error),
        error);
    shot(1000.0f, none);
    struct Pair {
      const char* hand_off;
      const CapturedFrame* before;
      const CapturedFrame* after;
      const Strip* strip;
    };
    const Pair pairs[] = {{"H1 near->coarse", &fine, &coarse, &a},
                          {"H2 near form->card form", &whole, &cards, &b},
                          {"H3 card form->nothing", &cards, &none, &c}};
    for (const Pair& p : pairs) {
      const sward_steps::Step s = sward_steps::measure_step(*p.before, *p.after, width, height,
                                                            p.strip->first, p.strip->end, 10.0);
      u32 lb[3], la[3];
      levels_of(*p.before, *p.strip, lb);
      levels_of(*p.after, *p.strip, la);
      if (s.pixels_a == 0 && s.pixels_b == 0 && cfg.eye_m > 5.0f && p.strip == &a) {
        // From 10 m up the eye is never as close as H1's distance: the near rung is not seen.
        MESSAGE("STEP | " << std::string(cfg.name) << " | " << std::string(p.hand_off)
                          << " | not in view: the eye is farther than " << p.strip->d << " m");
        continue;
      }
      const f64 cm_per_px = 100.0 * p.strip->d / static_cast<f64>(proj);
      MESSAGE("STEP | " << std::string(cfg.name) << " | " << std::string(p.hand_off) << " | "
                        << p.strip->d << " m | px " << s.pixels_a << " -> " << s.pixels_b << " (x"
                        << s.coverage_ratio << ") | dE covered " << s.de_covered << " (L* "
                        << s.l_covered_a << " -> " << s.l_covered_b << ") | dE window "
                        << s.de_window << " | top edge " << s.silhouette_px << " px ("
                        << s.silhouette_px * cm_per_px << " cm) | changed >10 dE "
                        << 100.0 * s.changed_share << " % | levels before " << lb[0] << "/" << lb[1]
                        << "/" << lb[2] << " after " << la[0] << "/" << la[1] << "/" << la[2]);
      CHECK(s.pixels_a > 0);
      if (p.strip == &c) {
        CHECK(s.pixels_b == 0);  // handed to nothing, it draws nothing
      } else {
        CHECK(s.pixels_b > 0);
      }
      if (p.strip == &a) {
        CHECK(lb[1] + lb[2] == 0);  // before: the near rung alone
        CHECK(la[0] == 0);          // after: none of it
        CHECK(la[2] == 0);          // and none of the cards: the coarse rung alone
      }
      if (p.strip == &b) CHECK(la[0] + la[1] == 0);  // the card form: the card rung alone
    }
    ++measured;
    renderer.destroy();
    scene.destroy();
  }
  MESSAGE(measured << " configurations measured at " << width << " x " << height);
  // Every configuration may skip on its own (no ray queries, no posed field), but a device that
  // runs the case measures at least one: the cascaded maps' run on every tier.
  CHECK(measured > 0);
}

// The card's law (G305; docs/experiments/grass-sward.md, "The card's law (G305)"): H2 above drawn
// with `renderer.sward.card_law` off and on, on the ray path and on the rasterizer with the maps,
// at G236's three suns. Three strips stand 25 m out: G236's, each patch turned by the golden angle
// from the last, and to either side of it one of patches square to the walk and one of patches
// turned 45 degrees. Those two stand 13.75 degrees off the walk (0.24 rad), so with the sun behind
// the eye their uprights' share of it is 1.14 to one with the law off, cos g / (cos g + sin g) over
// the square root of a half, and not the 1.41 of two patches straight ahead. What is held: the
// near form's frame is the same bytes either way (it is no card, on any strip); and at noon, which
// follows from the law whatever its tone, the square strip and the diagonal one come closer under
// it, and so do the turned strip's patches with each other (G266's blocks). What is printed is the
// measure: the step in L* and ΔE*ab, the two strips' difference, the patches' spread, and a line
// `CARD STEP` of what the law moved in each, signed. Whether the step itself closes is that line's
// to say and no check's: it is an expectation. No straw is in it, since the vertex's own shade is
// off here and draws none; the case after this one has the straw's (G312).
namespace {

struct ScopedTunable {
  tunables::Tunable* tunable = nullptr;
  std::string previous;
  ScopedTunable(const char* name, const char* value) {
    tunable = tunables::find(name);
    REQUIRE_MESSAGE(tunable != nullptr, name);
    tunable->append_value(previous);
    REQUIRE(tunable->set_from_text(value));
  }
  ~ScopedTunable() {
    if (tunable != nullptr) (void)tunable->set_from_text(previous);
  }
};

// The mean L* of an instance range's own pixels, as `measure_step` takes it: of the mean colour.
f64 mean_l(const CapturedFrame& f, u32 first, u32 end, u32& pixels) {
  f64 sum[3] = {};
  pixels = 0;
  for (u32 px = 0; px * 4 < f.color.size(); ++px) {
    const u32 inst = f.ids[px * k_id_words];
    if (inst < first || inst >= end) continue;
    for (u32 c = 0; c < 3; ++c)
      sum[c] += sward_steps::srgb_decode(f.color[px * 4 + c]);
    ++pixels;
  }
  if (pixels == 0) return 0.0;
  return sward_steps::lab_of_linear(sum[0] / pixels, sum[1] / pixels, sum[2] / pixels).l;
}

// The standard deviation of the strip's patches' mean L*, over the patches with enough pixels.
f64 patch_spread(const CapturedFrame& f, const Strip& s, u32& patches) {
  f64 sum = 0.0, square = 0.0;
  patches = 0;
  for (u32 i = s.first; i < s.end; ++i) {
    u32 pixels = 0;
    const f64 l = mean_l(f, i, i + 1, pixels);
    if (pixels < 100) continue;
    sum += l;
    square += l * l;
    ++patches;
  }
  if (patches < 2) return 0.0;
  const f64 mean = sum / patches;
  return std::sqrt(std::max(square / patches - mean * mean, 0.0));
}

}  // namespace

TEST_CASE("sward steps: the card's law closes the step and takes the patch's turn out of it") {
  const test::TempDir tmp("renderer_sward_card_law");
  REQUIRE(tmp.ok());
  const std::string ground = slashes(tmp.file("ground.gltf"));
  const std::string patch = slashes(tmp.file("patch.flora.json"));
  REQUIRE(write_ground(ground));
  REQUIRE(write_text(patch, k_patch));
  const u32 height = frame_height();
  const u32 width = height * 16 / 9;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Config configs[] = {
      {"traced walker flat noon", true, 1.7f, 0.0f, 90.0f, 60.0f},
      {"traced walker flat low-with", true, 1.7f, 0.0f, 90.0f, 10.0f},
      {"traced walker flat low-against", true, 1.7f, 0.0f, 270.0f, 10.0f},
      {"maps walker flat noon", false, 1.7f, 0.0f, 90.0f, 60.0f},
      {"maps walker flat low-with", false, 1.7f, 0.0f, 90.0f, 10.0f},
      {"maps walker flat low-against", false, 1.7f, 0.0f, 270.0f, 10.0f},
  };
  u32 measured = 0;
  for (const Config& cfg : configs) {
    CAPTURE(cfg.name);
    CapturedFrame near_form[2], cards[2];
    Strip turned, square, diagonal;
    bool drawn = true;
    for (u32 law = 0; law < 2 && drawn; ++law) {
      // Read at the load (the records) and when the renderer is made (the constant).
      const ScopedTunable held("renderer.sward.card_law", law == 0 ? "false" : "true");
      SceneDesc desc;
      desc.meshes.push_back(ground);
      desc.meshes.push_back(patch);
      desc.ddc = tmp.file("ddc");
      desc.cache = true;
      desc.instances.push_back(SceneInstance{});  // the ground, mesh 0
      add_strip(desc.instances, turned, 25.0, 0.0, 4, 4, Quat{});
      add_strip(desc.instances, square, 25.0, -0.24, 4, 4, Quat{});
      add_strip(desc.instances, diagonal, 25.0, 0.24, 4, 4, Quat{});
      for (u32 i = square.first; i < square.end; ++i)
        desc.instances[i].transform.rotation = Quat{};
      for (u32 i = diagonal.first; i < diagonal.end; ++i) {
        desc.instances[i].transform.rotation =
            quat_from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, static_cast<f32>(0.25 * k_pi_d));
      }
      SceneData data;
      std::string error;
      REQUIRE_MESSAGE(load_scene(desc, data, error), error);
      REQUIRE(data.sources.size() == 2);
      CHECK(data.sources[1].sward_vertices.empty() == (law == 0));
      RenderSettings settings;
      settings.raster = cfg.traced ? RasterMode::RayTrace : RasterMode::Hardware;
      settings.shadows = cfg.traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
      settings.lights = false;
      settings.lod_fade = 0.0f;
      settings.sun_azimuth_deg = cfg.sun_az_deg;
      settings.sun_elevation_deg = cfg.sun_el_deg;
      ResolvedSettings resolved;
      resolve_settings(settings, gpu.device.features(), &data, resolved);
      if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
        MESSAGE(std::string(cfg.name) << ": not on this device");
        drawn = false;
        continue;
      }
      if (!resolved.flora_motion) {
        MESSAGE(std::string(cfg.name) << ": the field is not posed here");
        drawn = false;
        continue;
      }
      GpuScene scene;
      REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
      SceneRenderer renderer;
      SceneRenderer::Desc rd;
      rd.width = width;
      rd.height = height;
      REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
      FrameDesc frame;
      frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, cfg.eye_m, 0.0f});
      frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -30.0f});
      CaptureChannels channels;
      channels.color = true;
      channels.ids = true;
      auto shot = [&](f32 lod_px, CapturedFrame& out) {
        frame.lod_px = lod_px;
        REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
        REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
      };
      shot(0.5f, near_form[law]);
      shot(1000.0f, cards[law]);
      renderer.destroy();
      scene.destroy();
    }
    if (!drawn) continue;
    // The near form is no card: the law moves no byte of its frame.
    REQUIRE(near_form[0].color.size() == near_form[1].color.size());
    // Two pipelines, one with the constant and one without: a few bytes one apart would be the
    // driver's arithmetic, many or large ones a card found where there is none.
    u32 moved = 0, most = 0;
    for (u32 b = 0; b < near_form[0].color.size(); ++b) {
      const u32 was = near_form[0].color[b], is = near_form[1].color[b];
      const u32 apart = was > is ? was - is : is - was;
      moved += apart != 0u ? 1u : 0u;
      most = std::max(most, apart);
    }
    CHECK_MESSAGE(moved == 0u, moved << " bytes of " << near_form[0].color.size()
                                     << " moved, the largest by " << most);
    f64 step_l[2], turn_l[2], spread[2];  // signed: cards - near form, square - diagonal
    for (u32 law = 0; law < 2; ++law) {
      const sward_steps::Step s = sward_steps::measure_step(
          near_form[law], cards[law], width, height, turned.first, turned.end, 10.0);
      REQUIRE(s.pixels_a > 0);
      REQUIRE(s.pixels_b > 0);
      u32 square_px = 0, diagonal_px = 0, patches = 0;
      const f64 square_l = mean_l(cards[law], square.first, square.end, square_px);
      const f64 diagonal_l = mean_l(cards[law], diagonal.first, diagonal.end, diagonal_px);
      REQUIRE(square_px > 0);
      REQUIRE(diagonal_px > 0);
      step_l[law] = s.l_covered_b - s.l_covered_a;
      turn_l[law] = square_l - diagonal_l;
      spread[law] = patch_spread(cards[law], turned, patches);
      CHECK(patches > 1);
      MESSAGE("CARD LAW | " << std::string(cfg.name) << " | "
                            << std::string(law == 0 ? "off" : "on") << " | H2 L* " << s.l_covered_a
                            << " -> " << s.l_covered_b << ", dE " << s.de_covered
                            << " | square " << square_l << " diagonal " << diagonal_l
                            << " | the turned strip's patches spread " << spread[law] << " L* over "
                            << patches);
    }
    MESSAGE("CARD STEP | " << std::string(cfg.name) << " | cards - near form L* off " << step_l[0]
                           << " on " << step_l[1] << " | square - diagonal L* off " << turn_l[0]
                           << " on " << turn_l[1] << " | spread L*, on - off "
                           << spread[1] - spread[0]);
    if (cfg.sun_el_deg > 30.0f) {
      CHECK(std::abs(turn_l[1]) < std::abs(turn_l[0]));
      CHECK(spread[1] < spread[0]);
    }
    ++measured;
  }
  MESSAGE(measured << " configurations measured at " << width << " x " << height);
  CHECK(measured > 0);
}

// The cards' straw (G312; docs/experiments/grass-sward.md, "The cards' straw (G312)"): H2 under the
// card's law and the vertex's own shade, of the same patch with none of its blades dead and with a
// quarter of them, whose geometry is the same to the byte (`straw_share` marks a blade and moves
// none), and of the second with its cards' ages taken out again, which is the card as it was cooked
// before. The step the straw adds to the one the patch has without it is the row's measure. The low
// suns are ahead and the blades transmit there, so a dead leaf's own share is in it. What is held:
// the near form is the same bytes whatever the cards carry; aged cards are lighter, as a dead leaf
// is than a live one in every channel; and the straw's step is nearer none than the old cards' and
// within `k_straw_step_most`, the row's "about 1", set before the case was ever run.
namespace {
constexpr f64 k_straw_step_most = 1.0;  // L*
}  // namespace

TEST_CASE("sward steps: a patch's straw does not open the step to its cards") {
  const test::TempDir tmp("renderer_sward_card_straw");
  REQUIRE(tmp.ok());
  const std::string ground = slashes(tmp.file("ground.gltf"));
  REQUIRE(write_ground(ground));
  const std::string live = slashes(tmp.file("live.flora.json"));
  const std::string straw = slashes(tmp.file("straw.flora.json"));
  REQUIRE(write_text(live, R"({"species":"sward","sward":{"species":"perennial_ryegrass",)"
                           R"("seed":8801,"straw_share":0}})"));
  REQUIRE(write_text(straw, R"({"species":"sward","sward":{"species":"perennial_ryegrass",)"
                            R"("seed":8801,"straw_share":0.25}})"));
  const u32 height = frame_height();
  const u32 width = height * 16 / 9;
  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  const Config configs[] = {
      {"traced walker flat noon", true, 1.7f, 0.0f, 90.0f, 60.0f},
      {"traced walker flat low-against", true, 1.7f, 0.0f, 270.0f, 10.0f},
      {"maps walker flat noon", false, 1.7f, 0.0f, 90.0f, 60.0f},
      {"maps walker flat low-against", false, 1.7f, 0.0f, 270.0f, 10.0f},
  };
  const ScopedTunable law("renderer.sward.card_law", "true");
  const ScopedTunable shade("renderer.sward.vertex_shade", "true");
  constexpr u32 k_live = 0, k_aged = 1, k_cleared = 2;
  u32 measured = 0;
  for (const Config& cfg : configs) {
    CAPTURE(cfg.name);
    const ScopedTunable through("renderer.sward.transmission",
                                cfg.sun_el_deg < 30.0f ? "true" : "false");
    CapturedFrame near_form[3], cards[3];
    Strip strip;
    bool drawn = true;
    for (u32 arm = 0; arm < 3 && drawn; ++arm) {
      SceneDesc desc;
      desc.meshes.push_back(ground);
      desc.meshes.push_back(arm == k_live ? live : straw);
      desc.ddc = tmp.file("ddc");
      desc.cache = true;
      desc.instances.push_back(SceneInstance{});  // the ground, mesh 0
      add_strip(desc.instances, strip, 25.0, 0.0, 4, 4, Quat{});
      SceneData data;
      std::string error;
      REQUIRE_MESSAGE(load_scene(desc, data, error), error);
      REQUIRE(data.sources.size() == 2);
      REQUIRE(!data.sources[1].sward_vertices.empty());
      // A blade is live or dead, 0 or 255; an age between the two is a card's mean.
      u32 means = 0;
      for (geometry::ClusterFileSwardVertex& record : data.sources[1].sward_vertices) {
        if (record.age == 0 || record.age == 255) continue;
        ++means;
        if (arm == k_cleared) record.age = 0;
      }
      if (arm == k_live) {
        CHECK(means == 0u);
      } else {
        REQUIRE(means > 0u);
      }
      RenderSettings settings;
      settings.raster = cfg.traced ? RasterMode::RayTrace : RasterMode::Hardware;
      settings.shadows = cfg.traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
      settings.lights = false;
      settings.lod_fade = 0.0f;
      settings.sun_azimuth_deg = cfg.sun_az_deg;
      settings.sun_elevation_deg = cfg.sun_el_deg;
      ResolvedSettings resolved;
      resolve_settings(settings, gpu.device.features(), &data, resolved);
      if (check_availability(resolved, gpu.device.features()) != RenderAvailability::Ok) {
        MESSAGE(std::string(cfg.name) << ": not on this device");
        drawn = false;
        continue;
      }
      if (!resolved.flora_motion) {
        MESSAGE(std::string(cfg.name) << ": the field is not posed here");
        drawn = false;
        continue;
      }
      GpuScene scene;
      REQUIRE_MESSAGE(scene.create(gpu.device, data, resolved, &error), error);
      SceneRenderer renderer;
      SceneRenderer::Desc rd;
      rd.width = width;
      rd.height = height;
      REQUIRE_MESSAGE(renderer.create(gpu.device, scene, resolved, rd, &error), error);
      FrameDesc frame;
      frame.camera.position = absolute(WorldPos::origin(), Vec3{0.0f, cfg.eye_m, 0.0f});
      frame.camera.target = absolute(WorldPos::origin(), Vec3{0.0f, 0.0f, -30.0f});
      CaptureChannels channels;
      channels.color = true;
      channels.ids = true;
      auto shot = [&](f32 lod_px, CapturedFrame& out) {
        frame.lod_px = lod_px;
        REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
        REQUIRE_MESSAGE(renderer.capture(frame, channels, out, &error), error);
      };
      shot(0.5f, near_form[arm]);
      shot(1000.0f, cards[arm]);
      renderer.destroy();
      scene.destroy();
    }
    if (!drawn) continue;
    REQUIRE(near_form[k_aged].color.size() == near_form[k_cleared].color.size());
    u32 moved = 0;
    for (u32 b = 0; b < near_form[k_aged].color.size(); ++b)
      moved += near_form[k_aged].color[b] != near_form[k_cleared].color[b] ? 1u : 0u;
    CHECK(moved == 0u);  // one pipeline, one near form: the cards' records are not its
    f64 step[3], card_l[3];
    for (u32 arm = 0; arm < 3; ++arm) {
      const sward_steps::Step s = sward_steps::measure_step(near_form[arm], cards[arm], width,
                                                            height, strip.first, strip.end, 10.0);
      REQUIRE(s.pixels_a > 0);
      REQUIRE(s.pixels_b > 0);
      step[arm] = s.l_covered_b - s.l_covered_a;
      card_l[arm] = s.l_covered_b;
      MESSAGE("CARD STRAW | " << std::string(cfg.name) << " | "
                              << std::string(arm == k_live   ? "no straw"
                                             : arm == k_aged ? "a quarter dead"
                                                             : "a quarter dead, cards as before")
                              << " | H2 L* " << s.l_covered_a << " -> " << s.l_covered_b << ", dE "
                              << s.de_covered);
    }
    const f64 aged = step[k_aged] - step[k_live], cleared = step[k_cleared] - step[k_live];
    MESSAGE("CARD STRAW STEP | " << std::string(cfg.name) << " | cards - near form L* "
                                 << step[k_live] << " with no straw, " << step[k_aged]
                                 << " with a quarter dead: the straw's " << aged << ", as before "
                                 << cleared);
    CHECK(card_l[k_aged] > card_l[k_cleared]);
    CHECK(std::abs(aged) < std::abs(cleared));
    CHECK(std::abs(aged) <= k_straw_step_most);
    ++measured;
  }
  MESSAGE(measured << " configurations measured at " << width << " x " << height);
  CHECK(measured > 0);
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
