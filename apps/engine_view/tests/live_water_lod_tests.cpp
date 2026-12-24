// End to end: a water body drawn from the live state draws at its finest level at any `--lod`
// (roadmap W226; docs/subsystems/water.md, "A body drawn from the live state"). The water
// generator hands a grid body with `scene_gen::PlacementMesh::finest_only`, so the scene's reader
// builds the body's file at one level: its rest pose is parked flat, a simplifier would measure no
// error in any collapse, and a coarse level the pool lifts to the live surface would cut it into
// ledges. content/test-scenes/live-water-drawn in mid break, offscreen, at the default level and at
// `--lod 1e-30`: the body's pixels carry the same ids, instance, cluster and triangle, in both. A
// build without either capability refuses the scene with the registry's form of sentence.
#include "view_process.h"

#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run run_view(const std::vector<std::string>& args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv;
  argv.push_back(exe);
  for (const std::string& a : args)
    argv.push_back(a);
  Run run;
  run.exit_code = view_test::run_program(
      std::span<const std::string_view>(argv.data(), argv.size()), run.output);
  return run;
}

std::string fixture(const char* relative) {
  return test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
}

}  // namespace

// The scene names both blocks. Both switches are defined for this target, 0 or 1 (CMakeLists.txt).
constexpr bool k_live_and_still = ENGINE_VIEW_WATER_LIVE != 0 && ENGINE_VIEW_WATER != 0;

// The live half is written in the case, never in a helper: a helper only a build with the
// capabilities calls is one Clang refuses in a build without them
// (-Wunneeded-internal-declaration).
TEST_CASE("engine-view: a live grid body draws at its finest level at the default --lod") {
  const std::string scene = fixture("content/test-scenes/live-water-drawn/scene.json");
  const std::string camera = fixture("content/test-scenes/live-water-drawn/camera.json");
  const test::TempDir tmp("live_water_lod");
  // One second into the dam break: the front is half way across the basin, the surface a step
  // from 0.4 m to nothing, the relief a coarse level of the body would cut.
  const auto run_at = [&](const std::string& stem, const char* lod) {
    std::vector<std::string> args = {"--scene",
                                     scene,
                                     "--camera-path",
                                     camera,
                                     "--offscreen",
                                     "--frames",
                                     "60",
                                     "--width",
                                     "320",
                                     "--height",
                                     "180",
                                     "--audio",
                                     "off",
                                     "--ddc",
                                     tmp.file("ddc"),
                                     "--tunable",  // W241: the body as its generator hands it
                                     "renderer.water.live_levels=false",
                                     "--capture-channels",
                                     "ids",
                                     "--capture",
                                     tmp.file(stem + ".png")};
    if (lod != nullptr) {
      args.push_back("--lod");
      args.push_back(lod);
    }
    return run_view(args);
  };
  const Run coarse = run_at("default", nullptr);
  if constexpr (!k_live_and_still) {  // either capability off: the scene is refused
    if (coarse.exit_code == 3) {
      MESSAGE("engine-view unavailable here, the refusal not checked: " << coarse.output);
    } else {
      CHECK(coarse.exit_code == 1);
      CHECK(coarse.output.find("which this build does not have") != std::string::npos);
    }
  } else if (coarse.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << coarse.output);
  } else {
    REQUIRE_MESSAGE(coarse.exit_code == 0, coarse.output);
    const Run finest = run_at("finest", "1e-30");
    REQUIRE_MESSAGE(finest.exit_code == 0, finest.output);
    std::string a;
    std::string b;
    REQUIRE(io::read_file(tmp.file("default.ids.bin"), a) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("finest.ids.bin"), b) == io::Status::Ok);
    constexpr usize k_pixel = 3 * sizeof(u32);  // instance, cluster, triangle (capture.cpp)
    REQUIRE(a.size() == usize{320} * 180 * k_pixel);
    REQUIRE(b.size() == a.size());
    // The body is the scene's first instance (it places nothing else; the ground is the last,
    // scene.cpp). The same pixels are the body's in both, and each names the same cluster and
    // triangle: the cut over the body is its finest level at either threshold. The ground has
    // levels of its own, so its pixels may name other clusters, and are not compared.
    u32 body = 0;
    u32 instance_differs = 0;
    u32 body_differs = 0;
    for (usize p = 0; p < a.size(); p += k_pixel) {
      u32 ia = 0;
      u32 ib = 0;
      std::memcpy(&ia, a.data() + p, sizeof(u32));
      std::memcpy(&ib, b.data() + p, sizeof(u32));
      if (ia != ib) ++instance_differs;
      if (ia != 0 && ib != 0) continue;
      ++body;
      if (std::memcmp(a.data() + p, b.data() + p, k_pixel) != 0) ++body_differs;
    }
    MESSAGE("body pixels " << body
                           << ", whole buffers equal: " << std::string(a == b ? "yes" : "no"));
    CHECK(body >= 320 * 180 / 100);  // 2,100 at 1 s (the dam's water; the dry floor is parked)
    CHECK(instance_differs == 0);
    CHECK(body_differs == 0);
  }
}

// W241 (docs/experiments/live-grid-levels.md, "The pass, and its switch"): with
// `renderer.water.live_levels` on, the measuring scene's lake of 256 x 256 cells, seen from 480 m
// at its fifteen degrees, takes fewer pool vertices than at its finest level, where the same
// flight with the switch off takes the whole body at any distance; and the lake's middle is lake in
// both. Without a word about the switch the flight is the one with it off, or the one with it on:
// whichever the default is, no third picture.
TEST_CASE("engine-view: a far live lake draws from fewer pool vertices with its levels fitted") {
  const std::string scene = fixture("content/test-scenes/live-water-far/scene.json");
  const test::TempDir tmp("live_water_far_levels");
  const std::string camera = tmp.file("camera.json");
  // 480 m along the slant at 15 degrees over the lake's level (y = -1): 124.23 m up, 463.64 out.
  REQUIRE(io::write_file(camera,
                         R"({"format":"engine.camera-path.v1","name":"480 m","fps":60,"keys":[)"
                         R"({"time":0,"fov_deg":55,"position":[0,123.23,463.64],)"
                         R"("target":[0,-1,0]},)"
                         R"({"time":10,"fov_deg":55,"position":[0,123.23,463.64],)"
                         R"("target":[0,-1,0]}]})") ==
          io::Status::Ok);
  const auto run_with = [&](const std::string& stem, const char* levels) {
    std::vector<std::string> args = {"--scene",
                                     scene,
                                     "--camera-path",
                                     camera,
                                     "--offscreen",
                                     "--frames",
                                     "8",
                                     "--width",
                                     "640",
                                     "--height",
                                     "360",
                                     "--shadows",  // the pool's use is in this mode's own line
                                     "csm",
                                     "--audio",
                                     "off",
                                     "--ddc",
                                     tmp.file("ddc"),
                                     "--capture-channels",
                                     "ids",
                                     "--capture",
                                     tmp.file(stem + ".png")};
    if (levels != nullptr) {
      args.push_back("--tunable");
      args.push_back(std::string("renderer.water.live_levels=") + levels);
    }
    return run_view(args);
  };
  const Run off = run_with("off", "false");
  if constexpr (!k_live_and_still) {  // either capability off: the scene is refused
    if (off.exit_code == 3) {
      MESSAGE("engine-view unavailable here, the refusal not checked: " << off.output);
    } else {
      CHECK(off.exit_code == 1);
      CHECK(off.output.find("which this build does not have") != std::string::npos);
    }
  } else if (off.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << off.output);
  } else {
    REQUIRE_MESSAGE(off.exit_code == 0, off.output);
    const Run on = run_with("on", "true");
    REQUIRE_MESSAGE(on.exit_code == 0, on.output);
    const Run unsaid = run_with("unsaid", nullptr);
    REQUIRE_MESSAGE(unsaid.exit_code == 0, unsaid.output);
    // An offscreen flight says the pool's bytes, the last frame counted, in the cascades' summary
    // line (`deform_pool_used_bytes` is a window's summary's). The body casts into no cascade, so
    // they are the picture's own.
    const auto pool_bytes = [](const std::string& output) {
      constexpr std::string_view k_key = "pool_used_bytes=";
      const usize at = output.rfind(k_key);
      REQUIRE_MESSAGE(at != std::string::npos, output);
      u64 bytes = 0;
      for (usize i = at + k_key.size(); i < output.size(); ++i) {
        const char c = output[i];
        if (c < '0' || c > '9') break;
        bytes = bytes * 10u + static_cast<u64>(c - '0');
      }
      return bytes;
    };
    const u64 bytes_off = pool_bytes(off.output);
    const u64 bytes_on = pool_bytes(on.output);
    // How much fewer is the flight's to say; the rule gives fewer, since the still water under one
    // height coarsens and the finest level is the most a cut can take.
    MESSAGE("W241 figure far-lake-pool: " << bytes_off << " bytes off, " << bytes_on << " on");
    CHECK(bytes_on > 0u);
    CHECK(bytes_on < bytes_off);
    std::string a;
    std::string b;
    std::string c;
    REQUIRE(io::read_file(tmp.file("off.ids.bin"), a) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("on.ids.bin"), b) == io::Status::Ok);
    REQUIRE(io::read_file(tmp.file("unsaid.ids.bin"), c) == io::Status::Ok);
    constexpr usize k_pixel = 3 * sizeof(u32);  // instance, cluster, triangle (capture.cpp)
    REQUIRE(a.size() == usize{640} * 360 * k_pixel);
    REQUIRE(b.size() == a.size());
    // The body is the scene's first instance, as above.
    const auto lake_at = [](const std::string& ids, i32 x, i32 y) {
      u32 instance = 0;
      std::memcpy(&instance, ids.data() + (usize{640} * static_cast<usize>(y) +
                                           static_cast<usize>(x)) * k_pixel,
                  sizeof(u32));
      return instance == 0;
    };
    // **What the threshold bounds is a height, not where the lake ends**, so how many pixels
    // changed hands, and how far from the off picture's shore, are figures and hold nothing.
    constexpr i32 k_far = 64;  // where the search for the shore gives up
    u32 body = 0;
    u32 moved = 0;
    i32 farthest = 0;
    // **What the rule does give is the lake's middle.** Every vertex of the body stands in its
    // cell's range, whatever the cut: wet ones at the level, y = -1; dry ones between the level
    // less the park, -1.05, and the parked plain, -0.05. So any cut's surface, a sheet over the
    // whole domain, lies between those two heights. A ray that comes down through both over ground
    // that is under the lower one all the way has crossed the sheet first, and its pixel is the
    // lake's. The ground there: the bowl is 4 m x (1 - (r / 50)^2)^2 deep (terrain_features.cpp),
    // 3.55 m at r = 12, which leaves 2.50 m under -1.05 for the drawn ground's own level of
    // detail, whose error the cut holds under a pixel by the builder's estimate: 1.42 m at the
    // disc's far edge (491 m x 2 tan 27.5 deg / 360). The disc is convex, so a ray inside it at
    // both heights is inside it between them. That is about 49 pixels: a ray at 15 degrees goes
    // 3.7 m between the heights, two discs that far apart share 363 m^2, and a pixel covers 7.5.
    constexpr f64 k_middle_m = 12.0;
    const f64 eye[3] = {0.0, 123.23, 463.64};
    const f64 away = std::sqrt((eye[1] + 1.0) * (eye[1] + 1.0) + eye[2] * eye[2]);
    const f64 ahead_y = -(eye[1] + 1.0) / away;  // towards (0, -1, 0): no x, so right is +x
    const f64 ahead_z = -eye[2] / away;
    const f64 half_tan = std::tan(0.5 * 55.0 * 3.14159265358979323846 / 180.0);
    const f64 half_wide = half_tan * 640.0 / 360.0;
    const auto over_the_middle = [&](i32 x, i32 y) {
      const f64 across = (2.0 * (static_cast<f64>(x) + 0.5) / 640.0 - 1.0) * half_wide;
      const f64 up = (1.0 - 2.0 * (static_cast<f64>(y) + 0.5) / 360.0) * half_tan;
      const f64 ray_y = ahead_y - up * ahead_z;
      const f64 ray_z = ahead_z + up * ahead_y;
      if (ray_y >= 0.0) return false;
      for (const f64 height : {-0.05, -1.05}) {
        const f64 t = (height - eye[1]) / ray_y;
        const f64 px = across * t;
        const f64 pz = eye[2] + ray_z * t;
        if (px * px + pz * pz > k_middle_m * k_middle_m) return false;
      }
      return true;
    };
    u32 middle = 0;
    u32 holes = 0;  // of the middle's pixels, those a picture does not give the lake
    for (i32 y = 0; y < 360; ++y) {
      for (i32 x = 0; x < 640; ++x) {
        const bool was = lake_at(a, x, y);
        const bool now = lake_at(b, x, y);
        body += was ? 1u : 0u;
        if (over_the_middle(x, y)) {
          ++middle;
          holes += was && now ? 0u : 1u;
        }
        if (was == now) continue;
        ++moved;
        i32 reach = 1;
        for (bool shore = false; !shore && reach <= k_far; reach += shore ? 0 : 1) {
          for (i32 ny = std::max(y - reach, 0); ny <= std::min(y + reach, 359); ++ny)
            for (i32 nx = std::max(x - reach, 0); nx <= std::min(x + reach, 639); ++nx)
              shore = shore || lake_at(a, nx, ny) != was;
        }
        farthest = std::max(farthest, reach);
      }
    }
    MESSAGE("W241 figure far-lake-shore: " << body << " lake pixels off, " << moved
                                           << " moved, the farthest " << farthest
                                           << " px from the off picture's shore; " << middle
                                           << " pixels of the middle");
    CHECK(middle > 0u);
    CHECK(holes == 0u);
    const bool as_either = c == a || c == b;
    CHECK(as_either);
  }
}
