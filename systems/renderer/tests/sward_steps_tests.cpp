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
#include <core/schema/json_reflect.h>
#include <domain/flora/flora.h>
#include <domain/flora/sward.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_lod.h>
#include <domain/scene_gen/scene_gen.h>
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
// it, and so do turned patches with each other (G266's blocks). Those are read on a fourth strip,
// one row of eight 8 m out and turned as the first is: at 25 m a patch's card is about 56 pixels on
// the ray path and 15 under the maps (904 and 237 over the strip's sixteen at 1,080 rows), too few
// for a mean of its own, and the hundred a patch must hold stands. What is printed is the
// measure: the step in L* and ΔE*ab, the two strips' difference, the patches' spread, and a line
// `CARD STEP` of what the law moved in each, signed. Whether the step itself closes is that line's
// to say and no check's: it is an expectation, and the straw the cards lack stands in it.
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
    Strip turned, square, diagonal, front;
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
      // Last, so the three strips' instances and turns are what they were; below the far strips in
      // the frame, and its blades' shadows end metres short of them.
      add_strip(desc.instances, front, 8.0, 0.0, 8, 1, Quat{});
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
      spread[law] = patch_spread(cards[law], front, patches);
      CHECK(patches > 1);
      MESSAGE("CARD LAW | " << std::string(cfg.name) << " | "
                            << std::string(law == 0 ? "off" : "on") << " | H2 L* " << s.l_covered_a
                            << " -> " << s.l_covered_b << ", dE " << s.de_covered
                            << " | square " << square_l << " diagonal " << diagonal_l
                            << " | the near row's patches spread " << spread[law] << " L* over "
                            << patches << " of " << front.end - front.first);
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

// The far card's steps (G275; docs/experiments/grass-sward.md, "The far card's steps (G275)") on
// either side of the inner ring's edge. One patch is cooked with all fifteen steps, and three 16 m
// tiles painted evenly at 42, 100 and 200 of 255 stand past the hand-off's band (34 m and farther;
// the band ends at 29). Every mesh, place, turn and role is the sward generator's own answer for
// ring 0 and for ring 1, so the test is never compared with itself. **Side A** is what the inner
// ring places: each cell's near form with its share, which draws nothing out here, and its card
// with the far role. **Side B** is what ring 1 places: the card alone, no role. Under `centred` and
// `quartered` the two frames are the same card triangles and the same colours, pixel for pixel;
// under `off` they must differ, which is what the row mends; under `moved` they are not expected to
// agree and the count is printed. The cards stand first in both sides' lists, so a pair has one
// number in both frames and an instance's sway one key. The last run is a gradient painted across
// one tile under `centred`, its two sides' step printed: a bound on it is owed (G275_PIN_OWED).
namespace {

constexpr const char* k_patch_steps =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","seed":8801,"card_steps":15}})";
constexpr u32 k_paint_cells = 16;  // a tile's edge, metres and cells
constexpr u32 k_first_card = 2;    // the ground and the anchor stand before the cards

struct PaintedGround {
  scene_gen::GroundMaskInfo info;
  Vector<u32> words;
};
const scene_gen::GroundMaskOps k_painted_masks{
    .present = [](const void*, i32, i32) noexcept { return true; },
    .info =
        [](const void* state, scene_gen::GroundMaskInfo& out) noexcept {
          out = static_cast<const PaintedGround*>(state)->info;
          return true;
        },
    .tile =
        [](const void* state, i32, i32, std::span<u32> out) noexcept {
          const auto& ground = *static_cast<const PaintedGround*>(state);
          for (u32 i = 0; i < ground.words.size(); ++i)
            out[i] = ground.words[i];
          return true;
        }};

// Cooks the patch, its whole card and its fifteen steps into `tmp`, and returns the family that
// names them. The whole card is the sixteenth step (`sward_card_step`), not the content tool's
// `distance.clusters`; no paint here draws it but under `off`.
flora::SwardFamily cook_steps(const test::TempDir& tmp) {
  flora::FloraFile file;
  std::string error;
  REQUIRE_MESSAGE(flora::read_flora_file(k_patch_steps, file, error), error);
  const geometry::ClusterLodOptions lod{};
  geometry::ClusterFileData patch;
  REQUIRE_MESSAGE(flora::build_flora_container(file, lod, 0, patch, nullptr, error), error);
  assets::MeshData mesh;
  flora::Motion motion;
  flora::TreeLevels levels;
  Vector<geometry::ClusterFileSwardVertex> attributes;
  REQUIRE_MESSAGE(
      flora::solve_sward(file.sward, mesh, nullptr, &error, &motion, &levels, &attributes), error);
  flora::SwardFamily family;
  family.density = 1.0f;
  const std::string near_path = slashes(tmp.file("patch.clusters"));
  REQUIRE_MESSAGE(geometry::write_cluster_file(near_path, patch, &error), error);
  family.near.push_back(near_path);
  for (u32 k = 1; k <= flora::k_sward_card_sixteenths; ++k) {
    CAPTURE(k);
    geometry::ClusterFileData step;
    REQUIRE_MESSAGE(
        flora::build_sward_card_step(
            file.sward, patch, mesh, motion, levels,
            std::span<const geometry::ClusterFileSwardVertex>(attributes.data(), attributes.size()),
            k, lod, step, nullptr, &error),
        error);
    const std::string path = slashes(tmp.file("card-s" + std::to_string(k) + ".clusters"));
    REQUIRE_MESSAGE(geometry::write_cluster_file(path, step, &error), error);
    if (k == flora::k_sward_card_sixteenths) {
      family.cards.push_back(path);
    } else {
      family.steps.push_back(path);
    }
  }
  return family;
}

struct PlacedSide {
  Vector<std::string> meshes;    // the entry's list, in its order
  Vector<SceneInstance> cards;   // the far forms, tile by tile
  Vector<SceneInstance> nears;   // the near forms (ring 0 alone)
  Vector<u32> tile_end;          // the cards' count after each tile
};

// What `ring` places in one tile, set down `east` metres to the side and 50 m ahead of the eye.
void place_painted(const flora::SwardPlacements& entry, u8 ring, u32 paint, bool gradient, f64 east,
                   PlacedSide& out) {
  PaintedGround ground;
  ground.info.cells = k_paint_cells;
  ground.info.spacing_mm = 1000;
  ground.info.palette = 2;
  ground.info.tile_max_x = 0;
  ground.info.tile_max_z = 0;
  ground.words.resize(scene_gen::mask_tile_words(k_paint_cells), 0);
  ground.words[0] = 0xffff0001u;  // the grass is palette 1, channel 0
  for (u32 m = 0; m < scene_gen::mask_mips(k_paint_cells); ++m) {
    const u32 side = scene_gen::mask_mip_side(k_paint_cells, m);
    const u32 base = scene_gen::mask_mip_offset(k_paint_cells, m);
    for (u32 i = 0; i < side * side; ++i)
      ground.words[base + i + 1] = gradient ? (i % side) * 255u / (side - 1) : paint;
  }
  scene_gen::Context ctx;
  ctx.tile_size = static_cast<f32>(k_paint_cells);
  ctx.ring = ring;
  ctx.ground.context = &ground;
  ctx.ground.surface_fn = [](const void*, i64, i64) noexcept -> f64 { return 0.0; };
  ctx.ground.masks_fn = [](const void* state, scene_gen::GroundMasks& masks, std::string*) {
    masks = {&k_painted_masks, state};
    return true;
  };
  const scene_gen::PlacementGeneratorDesc* gen =
      scene_gen::GeneratorRegistry::global().find_placement("sward");
  REQUIRE(gen != nullptr);
  std::string error;
  void* state = nullptr;
  REQUIRE_MESSAGE(gen->open(schema::to_json(entry), ctx, &state, &error), error);
  Vector<scene_gen::PlacementMesh> meshes;
  scene_gen::Placements placed;
  const bool read = gen->meshes(state, ctx, meshes, &error) &&
                    gen->tile(state, scene_gen::TileCoord{0, 0}, ctx, placed, &error);
  gen->close(state);
  REQUIRE_MESSAGE(read, error);
  out.meshes.clear();
  for (const scene_gen::PlacementMesh& mesh : meshes)
    out.meshes.push_back(mesh.path);
  for (const scene_gen::Placement& p : placed.instances) {
    SceneInstance instance;
    instance.mesh = 1 + p.mesh;  // the ground is the scene's first mesh
    instance.transform = p.turn();
    instance.origin = WorldPos{p.position.x + east, p.position.y, p.position.z - 50.0};
    instance.handoff = p.handoff;
    instance.lift = p.lift;
    instance.motion_key = p.id;
    if (scene_gen::handoff_role(p.handoff) == scene_gen::k_handoff_near) {
      out.nears.push_back(instance);
    } else {
      out.cards.push_back(instance);
    }
  }
  out.tile_end.push_back(out.cards.size());
}

struct SideShot {
  CapturedFrame eye[2];    // a walker's eye, and one 10 m up
  u32 card_px[2][3] = {};  // each tile's cards' pixels
  u32 near_px[2] = {};     // the near forms', which stand past their band
};

// One side drawn from both eyes. False where the path is not on this device, with a line saying so.
bool draw_side(const gfx::Device& device, const test::TempDir& tmp, const std::string& ground,
               const PlacedSide& side, bool traced, u32 width, u32 height, SideShot& out) {
  SceneDesc desc;
  desc.meshes.push_back(ground);
  for (const std::string& path : side.meshes)
    desc.meshes.push_back(path);
  desc.ddc = tmp.file("ddc");
  desc.cache = true;
  desc.instances.push_back(SceneInstance{});
  // A near form of no role behind the eye on both sides, so the scene's extent, which the cascades
  // are fitted to, does not follow whether a side has near forms.
  SceneInstance anchor;
  anchor.mesh = 1;
  anchor.origin = WorldPos{0.0, 0.0, 60.0};
  desc.instances.push_back(anchor);
  for (const SceneInstance& card : side.cards)
    desc.instances.push_back(card);
  const u32 cards_end = desc.instances.size();
  for (const SceneInstance& blades : side.nears)
    desc.instances.push_back(blades);
  SceneData data;
  std::string error;
  REQUIRE_MESSAGE(load_scene(desc, data, error), error);
  RenderSettings settings;
  settings.raster = traced ? RasterMode::RayTrace : RasterMode::Hardware;
  settings.shadows = traced ? ShadowMode::RayTraced : ShadowMode::Cascaded;
  settings.lights = false;
  settings.lod_fade = 0.0f;
  settings.sun_azimuth_deg = 90.0f;
  settings.sun_elevation_deg = 60.0f;
  ResolvedSettings resolved;
  resolve_settings(settings, device.features(), &data, resolved);
  if (check_availability(resolved, device.features()) != RenderAvailability::Ok) {
    MESSAGE(std::string(traced ? "traced" : "maps") << ": not on this device");
    return false;
  }
  if (!resolved.flora_motion) {
    MESSAGE(std::string(traced ? "traced" : "maps") << ": the field is not posed here");
    return false;
  }
  GpuScene scene;
  REQUIRE_MESSAGE(scene.create(device, data, resolved, &error), error);
  SceneRenderer renderer;
  SceneRenderer::Desc rd;
  rd.width = width;
  rd.height = height;
  REQUIRE_MESSAGE(renderer.create(device, scene, resolved, rd, &error), error);
  CaptureChannels channels;
  channels.color = true;
  channels.ids = true;
  for (u32 e = 0; e < 2; ++e) {
    FrameDesc frame;
    frame.camera.position = WorldPos{0.0, e == 0 ? 1.7 : 10.0, 0.0};
    frame.camera.target = WorldPos{0.0, 0.0, -42.0};
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out.eye[e], &error), error);
    REQUIRE_MESSAGE(renderer.capture(frame, channels, out.eye[e], &error), error);
    for (u32 px = 0; px < width * height; ++px) {
      const u32 instance = out.eye[e].ids[px * k_id_words];
      if (instance == k_no_id || instance < k_first_card) continue;
      if (instance >= cards_end) {
        ++out.near_px[e];
        continue;
      }
      u32 tile = 0;
      while (tile + 1 < side.tile_end.size() && instance - k_first_card >= side.tile_end[tile])
        ++tile;
      ++out.card_px[e][std::min(tile, 2u)];
    }
  }
  renderer.destroy();
  scene.destroy();
  return true;
}

// The pixels whose instance, cluster or triangle differs, and those whose colour does.
struct Apart {
  u32 ids = 0, colours = 0;
};
Apart apart(const CapturedFrame& a, const CapturedFrame& b) {
  Apart out;
  REQUIRE(a.ids.size() == b.ids.size());
  REQUIRE(a.color.size() == b.color.size());
  for (u32 px = 0; px * 4 < a.color.size(); ++px) {
    out.ids += std::memcmp(&a.ids[px * k_id_words], &b.ids[px * k_id_words],
                           k_id_words * sizeof(u32)) != 0
                   ? 1u
                   : 0u;
    out.colours += std::memcmp(&a.color[px * 4], &b.color[px * 4], 4) != 0 ? 1u : 0u;
  }
  return out;
}

}  // namespace

TEST_CASE("sward steps: a cell's stepped card draws the same on both sides of the ring's edge") {
  // The cook and the placement need no device and come first, as in the first case above.
  const test::TempDir tmp("renderer_sward_far_share");
  REQUIRE(tmp.ok());
  const std::string ground = slashes(tmp.file("ground.gltf"));
  REQUIRE(write_ground(ground));
  flora::SwardPlacements entry;
  entry.layer = 1;
  entry.families.push_back(cook_steps(tmp));
  const u32 height = frame_height();
  const u32 width = height * 16 / 9;
  constexpr u32 k_paints[3] = {42, 100, 200};

  struct Word {
    const char* name;
    flora::SwardFarShare far;
    bool gradient;
  };
  const Word words[] = {{"centred", flora::SwardFarShare::centred, false},
                        {"quartered", flora::SwardFarShare::quartered, false},
                        {"moved", flora::SwardFarShare::moved, false},
                        {"off", flora::SwardFarShare::off, false},
                        {"centred, a gradient", flora::SwardFarShare::centred, true}};
  constexpr u32 k_words = sizeof(words) / sizeof(words[0]);
  PlacedSide sides[k_words][2];
  for (u32 w = 0; w < k_words; ++w) {
    CAPTURE(words[w].name);
    entry.far_share = words[w].far;
    for (u32 ring = 0; ring < 2; ++ring) {
      if (words[w].gradient) {
        place_painted(entry, static_cast<u8>(ring), 0, true, -8.0, sides[w][ring]);
      } else {
        for (u32 t = 0; t < 3; ++t) {
          place_painted(entry, static_cast<u8>(ring), k_paints[t], false, 18.0 * t - 26.0,
                        sides[w][ring]);
        }
      }
      CHECK(sides[w][ring].cards.size() > 0);
    }
    CHECK(sides[w][0].nears.size() > 0);  // the inner ring places both forms
    CHECK(sides[w][1].nears.size() == 0);
    CHECK(sides[w][0].meshes.size() == sides[w][1].meshes.size());
  }

  Gpu gpu;
  if (!gpu.ok) {
    MESSAGE("renderer unavailable here: " << gpu.why);
    return;
  }
  u32 measured = 0;
  for (const bool traced : {true, false}) {
    for (u32 w = 0; w < k_words; ++w) {
      CAPTURE(traced);
      CAPTURE(words[w].name);
      SideShot shots[2];
      if (!draw_side(gpu.device, tmp, ground, sides[w][0], traced, width, height, shots[0])) break;
      REQUIRE(draw_side(gpu.device, tmp, ground, sides[w][1], traced, width, height, shots[1]));
      const u32 tiles = words[w].gradient ? 1u : 3u;
      for (u32 e = 0; e < 2; ++e) {
        CAPTURE(e);
        const Apart found = apart(shots[0].eye[e], shots[1].eye[e]);
        const std::string at = std::string(traced ? "traced" : "maps") +
                               (e == 0 ? " from 1.7 m" : " from 10 m") + " | " + words[w].name;
        MESSAGE("RING EDGE | " << at << " | cards' px inner " << shots[0].card_px[e][0] << "/"
                               << shots[0].card_px[e][1] << "/" << shots[0].card_px[e][2]
                               << ", ring 1 " << shots[1].card_px[e][0] << "/"
                               << shots[1].card_px[e][1] << "/" << shots[1].card_px[e][2]
                               << " | pixels apart: ids " << found.ids << ", colours "
                               << found.colours);
        for (u32 side = 0; side < 2; ++side) {
          CAPTURE(side);
          CHECK(shots[side].near_px[e] == 0);  // every near form stands past its band
          for (u32 t = 0; t < tiles; ++t) {
            CAPTURE(t);
            CHECK(shots[side].card_px[e][t] > 0);  // two empty frames are no agreement
          }
        }
        if (words[w].gradient) {
          const u32 cards = std::max(sides[w][0].cards.size(), sides[w][1].cards.size());
          const u32 end = k_first_card + cards;
          const sward_steps::Step s = sward_steps::measure_step(
              shots[0].eye[e], shots[1].eye[e], width, height, k_first_card, end, 10.0);
          MESSAGE("RING EDGE STEP | " << at << " | px " << s.pixels_a << " -> " << s.pixels_b
                                      << " (x" << s.coverage_ratio << ") | dE covered "
                                      << s.de_covered << " (L* " << s.l_covered_a << " -> "
                                      << s.l_covered_b << ") | dE window " << s.de_window
                                      << " | changed >10 dE " << 100.0 * s.changed_share << " %");
        } else if (words[w].far == flora::SwardFarShare::off) {
          CHECK(found.ids > 0);
          CHECK(found.colours > 0);
        } else if (words[w].far != flora::SwardFarShare::moved) {
          CHECK(found.ids == 0);
          CHECK(found.colours == 0);
        }
      }
      ++measured;
    }
  }
  MESSAGE(measured << " pairs of sides measured at " << width << " x " << height);
  CHECK(measured > 0);
}

#endif  // ENGINE_RENDERER_TESTS_FLORA
