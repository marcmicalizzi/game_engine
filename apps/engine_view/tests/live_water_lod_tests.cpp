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
    if (coarse.exit_code != 3) {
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
