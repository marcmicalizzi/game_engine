// R485 (docs/experiments/ground-composed-near-the-eye.md): were the ground's composed layers kept
// in a window of texels round the eye, how many of the window's texels would two consecutive frames
// of a recorded camera path have in common, and how many would be new? A count over the committed
// paths, with no device and nothing of the renderer drawn: it holds no cache and proposes none.
//
// The window is a square of the ground's plan, world x and z, on a lattice of `texel_mm`, and it
// follows the eye by whole texels. The eye's height, what the frame sees and the level a pixel
// would read are not in it (the page says what that leaves out and to which side it errs).
//
// **The figures are the same text from every toolchain.** A position is the path's f64 arithmetic
// (additions, products, quotients and a square root, all rounded as the standard says, with
// contraction off), the lattice is a floor, the counts are integers and a share is printed from an
// integer quotient. Nothing here calls a function of the C library that may differ.
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/math/world.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/terrain.h>

#include <doctest/doctest.h>
#include <test_paths.h>

#include <algorithm>
#include <cmath>
#include <string>

using namespace engine;

namespace {

// The page's table: four texel sizes, four half-widths.
constexpr u32 k_texels_mm[] = {1, 2, 4, 8};
constexpr u32 k_radii_m[] = {4, 8, 16, 32};

struct GroundTexel {
  i64 x = 0;
  i64 z = 0;
};

// The texel of the ground's lattice under a point.
GroundTexel texel_under(WorldPos p, u32 texel_mm) {
  const f64 mm = static_cast<f64>(texel_mm);
  return GroundTexel{static_cast<i64>(std::floor(p.x * 1000.0 / mm)),
                     static_cast<i64>(std::floor(p.z * 1000.0 / mm))};
}

// Texels along the window's side: twice the half-width, whole for every pair of the table.
u64 window_side(u32 radius_m, u32 texel_mm) {
  return 2000u * static_cast<u64>(radius_m) / texel_mm;
}

// What two spans of `side` texels have in common when one is moved by the difference of a and b.
u64 span_shared(i64 a, i64 b, u64 side) {
  const u64 moved = static_cast<u64>(a > b ? a - b : b - a);
  return moved >= side ? 0u : side - moved;
}

// The overlap of two squares: a product over the two axes, so what enters depends on the move's
// part along each and not on its length alone.
u64 window_shared(GroundTexel a, GroundTexel b, u64 side) {
  return span_shared(a.x, b.x, side) * span_shared(a.z, b.z, side);
}

// A share as a percentage to two places, rounded down, so 100.00 is every texel and nothing less.
std::string percent(u64 part, u64 whole) {
  const u64 hundredths = part * 10000u / whole;
  const u64 cents = hundredths % 100u;
  return std::to_string(hundredths / 100u) + (cents < 10u ? ".0" : ".") + std::to_string(cents);
}

// The lower median of values in rising order.
u64 lower_median(const Vector<u64>& sorted) { return sorted[(sorted.size() - 1) / 2]; }

struct RecordedPath {
  const char* file;  // under content/test-scenes
  const char* what;
};

// The committed paths over the forests and the deserts, and the two scenes of layered ground.
constexpr RecordedPath k_paths[] = {
    {"desert-overlook/camera-path.json", "the desert overlook flown"},
    {"desert-erg/walk-path.json", "a dune walked"},
    {"streamed-forest/camera-path.json", "the streamed forest flown above its crowns"},
    {"streamed-forest/fast-flight.json", "the same forest walked and flown fast"},
    {"grove/camera-path.json", "a grove circled and then walked"},
    {"elder-grove/camera-path.json", "the elder grove"},
    {"forest-litter/camera-path.json", "the forest's litter"},
    {"ground-by-place/camera-path.json", "ground of masked colour layers"},
    {"village/camera-path.json", "a village walked over ground of textured layers"},
};

}  // namespace

TEST_CASE("world: the texels two ground windows share are the overlap of two squares") {
  // Against a count texel by texel, on a window small enough to walk.
  constexpr u64 side = 5;
  for (i64 dx = -6; dx <= 6; ++dx) {
    for (i64 dz = -6; dz <= 6; ++dz) {
      u64 counted = 0;
      for (i64 x = 0; x < 5; ++x) {
        for (i64 z = 0; z < 5; ++z) {
          if (x >= dx && x < dx + 5 && z >= dz && z < dz + 5) ++counted;
        }
      }
      CHECK(window_shared(GroundTexel{0, 0}, GroundTexel{dx, dz}, side) == counted);
    }
  }

  for (const u32 texel_mm : k_texels_mm) {
    for (const u32 radius_m : k_radii_m) {
      CAPTURE(texel_mm);
      CAPTURE(radius_m);
      const u64 n = window_side(radius_m, texel_mm);
      REQUIRE(n * texel_mm == 2000u * static_cast<u64>(radius_m));
      // Eyes at the middle of a texel, so no sum below stands at a texel's edge.
      const f64 step = static_cast<f64>(texel_mm) / 1000.0;
      const WorldPos eye{0.5 * step, 1.7, 0.5 * step};
      const GroundTexel at = texel_under(eye, texel_mm);
      // The same eye twice: every texel.
      CHECK(window_shared(at, texel_under(eye, texel_mm), n) == n * n);
      // The eye raised and not moved: every texel, since the window is a plan.
      const WorldPos raised{eye.x, 40.0, eye.z};
      CHECK(window_shared(at, texel_under(raised, texel_mm), n) == n * n);
      // One texel along an axis, either way and over the origin: a row of n is new, so the share is
      // (n - 1) / n exactly.
      const WorldPos east{1.5 * step, 1.7, 0.5 * step};
      const WorldPos west{-0.5 * step, 1.7, 0.5 * step};
      const WorldPos south{0.5 * step, 1.7, 1.5 * step};
      CHECK(window_shared(at, texel_under(east, texel_mm), n) == n * (n - 1));
      CHECK(window_shared(at, texel_under(west, texel_mm), n) == n * (n - 1));
      CHECK(window_shared(at, texel_under(south, texel_mm), n) == n * (n - 1));
      // Further than the window is wide: none.
      const WorldPos away{2.0 * static_cast<f64>(radius_m) + 1.0, 1.7, 0.5 * step};
      CHECK(window_shared(at, texel_under(away, texel_mm), n) == 0u);
    }
  }
}

TEST_CASE("world: a made-up camera path shares the ground texels its keys say") {
  // A frame a second and a key a frame: held, moved 8 mm along x (one texel of 8 mm), then moved
  // 100 m. Read by the reader the recorded paths are read by.
  constexpr const char* text = R"({
    "format": "engine.camera-path.v1",
    "name": "made-up",
    "interpolation": "Linear",
    "fps": 1,
    "keys": [
      {"time": 0, "position": [0.004, 1.7, 0.004], "target": [0.004, 1.7, -10]},
      {"time": 1, "position": [0.004, 1.7, 0.004], "target": [0.004, 1.7, -10]},
      {"time": 2, "position": [0.012, 1.7, 0.004], "target": [0.012, 1.7, -10]},
      {"time": 3, "position": [100.004, 1.7, 0.004], "target": [100.004, 1.7, -10]}
    ]
  })";
  renderer::CameraPath path;
  std::string error;
  REQUIRE_MESSAGE(renderer::parse_camera_path(text, nullptr, path, error), error);
  const u32 frames = path.frame_count();
  REQUIRE(frames == 4u);
  constexpr u32 texel_mm = 8;
  constexpr u32 radius_m = 4;
  const u64 n = window_side(radius_m, texel_mm);
  REQUIRE(n == 1000u);
  GroundTexel at[4];
  for (u32 f = 0; f < frames; ++f)
    at[f] = texel_under(renderer::camera_path_frame(path, f, frames).position, texel_mm);
  CHECK(window_shared(at[0], at[1], n) == 1000000u);
  CHECK(window_shared(at[1], at[2], n) == 999000u);
  CHECK(window_shared(at[2], at[3], n) == 0u);
}

TEST_CASE("world: ground window texels shared along the recorded camera paths") {
  // Prints and asserts nothing of the figures: they are read off this case's output into the page.
  const std::string root =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes", "content/test-scenes");
  // A key held over the ground takes its height from this and nothing else; the plan is the keys'.
  const renderer::TerrainDesc ground;
  for (const RecordedPath& recorded : k_paths) {
    const std::string file = root + "/" + recorded.file;
    REQUIRE_MESSAGE(test::path_exists(file), "no recorded camera path at ", file);
    renderer::CameraPath path;
    std::string error;
    REQUIRE_MESSAGE(renderer::read_camera_path(file, &ground, path, error), error);
    const u32 frames = path.frame_count();
    REQUIRE_MESSAGE(frames >= 2u, file, " holds no two frames");

    Vector<WorldPos> eyes;
    eyes.reserve(frames);
    for (u32 f = 0; f < frames; ++f)
      eyes.push_back(renderer::camera_path_frame(path, f, frames).position);

    // How far the eye moves over the ground in a frame, whole millimetres rounded down.
    Vector<u64> moved_mm;
    moved_mm.reserve(frames - 1);
    for (u32 f = 1; f < frames; ++f) {
      const f64 dx = eyes[f].x - eyes[f - 1].x;
      const f64 dz = eyes[f].z - eyes[f - 1].z;
      moved_mm.push_back(static_cast<u64>(std::sqrt(dx * dx + dz * dz) * 1000.0));
    }
    std::sort(moved_mm.begin(), moved_mm.end());

    std::string table = std::string(recorded.file) + ": " + recorded.what + ", " +
                        std::to_string(frames) + " frames, " +
                        std::to_string(std::llround(static_cast<f64>(path.fps))) +
                        " a second; the eye moves " + std::to_string(lower_median(moved_mm)) +
                        " mm a frame at the median and " +
                        std::to_string(moved_mm[moved_mm.size() - 1]) + " at most\n" +
                        "texel mm | radius m | window texels | shared %, median | shared %, worst" +
                        " | new texels, median | new texels, most\n";
    Vector<u64> shared;
    shared.reserve(frames - 1);
    for (const u32 texel_mm : k_texels_mm) {
      for (const u32 radius_m : k_radii_m) {
        const u64 n = window_side(radius_m, texel_mm);
        const u64 whole = n * n;
        shared.clear();
        for (u32 f = 1; f < frames; ++f)
          shared.push_back(window_shared(texel_under(eyes[f - 1], texel_mm),
                                         texel_under(eyes[f], texel_mm), n));
        std::sort(shared.begin(), shared.end());
        const u64 median = lower_median(shared);
        const u64 worst = shared[0];
        table += std::to_string(texel_mm) + " | " + std::to_string(radius_m) + " | " +
                 std::to_string(whole) + " | " + percent(median, whole) + " | " +
                 percent(worst, whole) + " | " + std::to_string(whole - median) + " | " +
                 std::to_string(whole - worst) + "\n";
      }
    }
    MESSAGE(table);
  }
}
