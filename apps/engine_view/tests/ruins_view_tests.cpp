// End to end: a scene with a `ruins` entry over the procedural terrain, drawn by engine-view
// offscreen (docs/subsystems/ruins.md, "Where it runs"). The kit of boxes is written into the
// test's scratch directory; the run must place exactly the assembler's pieces plus the terrain, and
// its capture must show them — the same camera over the same terrain without the ruins draws a
// picture that differs in a real share of its pixels. Compiled only with the ruins capability;
// skips (exit 3) on a machine with no Vulkan device.
#include "view_process.h"

#include <core/json/json.h>
#include <domain/ruins/assembler.h>
#include <domain/ruins/kit.h>
#include <domain/ruins/synthetic_kit.h>
#include <foundation/image/decode.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run view(const std::vector<std::string>& args) {
  static const std::string exe = test::app_path(ENGINE_APP_PATH);
  Run run;
  run.exit_code = view_test::run_program(exe, args, run.output);
  return run;
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

std::string scene_text(bool with_ruins) {
  std::string text = R"({"format":"engine.scene.v1","name":"ruins-view",)"
                     R"("terrain":{"size":65,"extent":60,"seed":4,"dune_height":1.0})";
  if (with_ruins) {
    text += R"(,"ruins":[{"kit":"kit/kit.json","seed":5,"tile_size":24,"tile_min":[-1,-1],)"
            R"("tile_max":[0,0],"count":4,"wind_deg":0}])";
  }
  return text + "}";
}

}  // namespace

TEST_CASE("engine-view: a scene's ruins draw over the terrain, offscreen") {
  const test::TempDir tmp("engine_view_ruins");
  std::string error;
  std::string kit_path;
  REQUIRE_MESSAGE(
      ruins::write_synthetic_kit(tmp.file("kit"), ruins::SyntheticKitOptions{}, &error, &kit_path),
      error);
  REQUIRE(write_text(tmp.file("ruins.json"), scene_text(true)));
  REQUIRE(write_text(tmp.file("bare.json"), scene_text(false)));
  // One camera, a little above the four tiles and looking across them.
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"over","fps":10,"keys":[)"
                     R"({"time":0,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60}]})"));

  // What the assembler puts on those tiles: the count does not depend on the ground.
  ruins::Kit kit;
  REQUIRE_MESSAGE(ruins::read_kit_file(kit_path, kit, error), error);
  Vector<ruins::TileCoord> tiles;
  ruins::choose_tiles(5, ruins::TileCoord{-1, -1}, ruins::TileCoord{0, 0}, 4, 0.0f, tiles);
  ruins::Placement placement;
  placement.world_seed = 5;
  placement.tile_cm = 2400;
  ruins::Output built;
  REQUIRE(ruins::assemble_tiles(kit, placement,
                                std::span<const ruins::TileCoord>(tiles.data(), tiles.size()),
                                nullptr, built, &error));
  REQUIRE(built.sites.size() == 4);

  auto draw = [&](const char* scene, const char* capture) {
    return view({"--scene", tmp.file(scene), "--camera-path", tmp.file("path.json"), "--offscreen",
                 "--frames", "3", "--capture", tmp.file(capture), "--width", "320", "--height",
                 "180", "--shadows", "off", "--ddc", tmp.file("ddc")});
  };
  const Run run = draw("ruins.json", "ruins.png");
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
  const std::string last = run.output.substr(line_start == std::string::npos ? 0 : line_start + 1);
  JsonValue summary;
  REQUIRE_MESSAGE(parse_json(last, summary).ok, last);
  u64 instances = 0;
  REQUIRE(summary.find("instances") != nullptr);
  REQUIRE(summary.find("instances")->get_u64(instances));
  CHECK(instances == 1 + built.instances.size());  // the terrain and every piece

  const Run bare = draw("bare.json", "bare.png");
  REQUIRE_MESSAGE(bare.exit_code == 0, bare.output);
  image::Image with;
  image::Image without;
  REQUIRE(image::read_image(tmp.file("ruins.png"), with) == io::Status::Ok);
  REQUIRE(image::read_image(tmp.file("bare.png"), without) == io::Status::Ok);
  REQUIRE(with.width == without.width);
  REQUIRE(with.height == without.height);
  u32 differing = 0;
  const u32 pixels = with.width * with.height;
  for (u32 p = 0; p < pixels; ++p) {
    u32 d = 0;
    for (u32 c = 0; c < 3; ++c)
      d += static_cast<u32>(std::abs(static_cast<i32>(with.pixels[p * 4 + c]) -
                                     static_cast<i32>(without.pixels[p * 4 + c])));
    differing += d > 24 ? 1u : 0u;
  }
  MESSAGE("ruins: " << built.instances.size() << " pieces in 4 buildings; " << differing << " of "
                    << pixels << " pixels differ from the bare terrain");
  CHECK(differing > pixels / 50);  // more than 2% of the picture is ruins
}

#if ENGINE_VIEW_WORLD
TEST_CASE("engine-view: a streamed world draws the ruins its ring holds, as a whole read does") {
  // The same four buildings, read whole and streamed by the world's ring round the camera
  // (docs/subsystems/world.md): the entry names no block kit, so every ring draws sections, and all
  // four are within the rings, so the two pictures are the same ruins — in another instance order,
  // since a streamed scene's tail follows the terrain in tile order, which leaves the colours
  // alone.
  const test::TempDir tmp("engine_view_world");
  std::string error;
  REQUIRE_MESSAGE(
      ruins::write_synthetic_kit(tmp.file("kit"), ruins::SyntheticKitOptions{}, &error, nullptr),
      error);
  REQUIRE(write_text(tmp.file("whole.json"), scene_text(true)));
  std::string streamed = scene_text(true);
  streamed.insert(streamed.size() - 1, R"(,"world":{"tile_size":24})");
  REQUIRE(write_text(tmp.file("streamed.json"), streamed));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"over","fps":10,"keys":[)"
                     R"({"time":0,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60}]})"));
  auto draw = [&](const char* scene, const char* capture, std::vector<std::string> extra) {
    std::vector<std::string> args = {"--scene",
                                     tmp.file(scene),
                                     "--camera-path",
                                     tmp.file("path.json"),
                                     "--offscreen",
                                     "--frames",
                                     "3",
                                     "--capture",
                                     tmp.file(capture),
                                     "--width",
                                     "320",
                                     "--height",
                                     "180",
                                     "--shadows",
                                     "off",
                                     "--ddc",
                                     tmp.file("ddc")};
    for (std::string& e : extra)
      args.push_back(std::move(e));
    return view(args);
  };
  const Run whole = draw("whole.json", "whole.png", {});
  if (whole.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << whole.output);
    return;
  }
  REQUIRE_MESSAGE(whole.exit_code == 0, whole.output);
  const Run run = draw("streamed.json", "streamed.png", {"--world-log", tmp.file("world.jsonl")});
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
  const std::string last = run.output.substr(line_start == std::string::npos ? 0 : line_start + 1);
  JsonValue summary;
  REQUIRE_MESSAGE(parse_json(last, summary).ok, last);
  const JsonValue* world = summary.find("world");
  REQUIRE(world != nullptr);
  REQUIRE(world->is_object());
  u64 assembled = 0;
  REQUIRE(world->find("assembled") != nullptr);
  REQUIRE(world->find("assembled")->get_u64(assembled));
  CHECK(assembled >= 4);
  std::ifstream log(tmp.file("world.jsonl"), std::ios::binary);
  const std::string log_text((std::istreambuf_iterator<char>(log)),
                             std::istreambuf_iterator<char>());
  CHECK(log_text.find("\"format\":\"engine.world-log.v1\"") != std::string::npos);

  image::Image a;
  image::Image b;
  REQUIRE(image::read_image(tmp.file("whole.png"), a) == io::Status::Ok);
  REQUIRE(image::read_image(tmp.file("streamed.png"), b) == io::Status::Ok);
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  u32 differing = 0;
  const u32 pixels = a.width * a.height;
  for (u32 p = 0; p < pixels; ++p) {
    bool d = false;
    for (u32 c = 0; c < 3; ++c)
      d = d || a.pixels[p * 4 + c] != b.pixels[p * 4 + c];
    differing += d ? 1u : 0u;
  }
  MESSAGE("streamed against whole: " << differing << " of " << pixels << " pixels differ");
  CHECK(differing == 0);

  // A streamed world's tail is rigid: deforming it is refused with the flag. (The ray path and
  // traced shadows are not, since 2026-10-12: the tail carries the ray tracing chain.)
  const Run deformed = draw("streamed.json", "deform.png", {"--world", "--deform", "wave"});
  CHECK(deformed.exit_code == 2);
}

TEST_CASE("engine-view: a streamed world's hand-over reads only the tiles it changed") {
  // W81 (world.md, "The consumers"; renderer.md, "Instances that come and go"): the placements
  // hand the renderer each tile's own instances and a version, and the renderer keeps a tile whose
  // version it holds without reading one of its instances. The camera flies east until the four
  // buildings' tiles have left the rings, one column before the other, and back: every commit's
  // `compared` — the instances read to tell a block from the one its key held — is zero, while
  // blocks were kept beside tiles that came and went. Until 2026-10-31 every commit compared every
  // held tile instance by instance. The picture at the end is the one a camera that never left
  // draws.
  const test::TempDir tmp("engine_view_handover");
  std::string error;
  REQUIRE_MESSAGE(
      ruins::write_synthetic_kit(tmp.file("kit"), ruins::SyntheticKitOptions{}, &error, nullptr),
      error);
  std::string streamed = scene_text(true);
  streamed.insert(
      streamed.size() - 1,
      R"(,"world":{"tile_size":24,"rings":[{"radius":1.5},{"radius":3},{"radius":5}]})");
  REQUIRE(write_text(tmp.file("streamed.json"), streamed));
  REQUIRE(write_text(tmp.file("still.json"),
                     R"({"format":"engine.camera-path.v1","name":"still","fps":10,"keys":[)"
                     R"({"time":0,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60}]})"));
  REQUIRE(write_text(tmp.file("flight.json"),
                     R"({"format":"engine.camera-path.v1","name":"east-and-back","fps":10,"keys":[)"
                     R"({"time":0,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60},)"
                     R"({"time":3,"position":[262,9,30],"target":[238,1,-4],"fov_deg":60},)"
                     R"({"time":6,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60}]})"));
  auto draw = [&](const char* path, const char* capture, const char* log) {
    return view({"--scene", tmp.file("streamed.json"), "--camera-path", tmp.file(path),
                 "--offscreen", "--frames", "60", "--capture", tmp.file(capture), "--width", "320",
                 "--height", "180", "--shadows", "off", "--ddc", tmp.file("ddc"), "--world-log",
                 tmp.file(log)});
  };
  const Run flight = draw("flight.json", "flight.png", "flight.jsonl");
  if (flight.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << flight.output);
    return;
  }
  REQUIRE_MESSAGE(flight.exit_code == 0, flight.output);
  std::ifstream log(tmp.file("flight.jsonl"), std::ios::binary);
  std::string line;
  u64 compared = 0;
  u64 kept = 0;
  u64 placed = 0;
  u64 freed = 0;
  u32 commits = 0;
  u32 mixed = 0;  // commits that kept some blocks and changed others
  while (std::getline(log, line)) {
    JsonValue frame;
    REQUIRE_MESSAGE(parse_json(line, frame).ok, line);
    const JsonValue* p = frame.find("placements");
    if (p == nullptr || !p->is_object()) continue;
    auto field = [&](const char* name) {
      u64 v = 0;
      const JsonValue* x = p->find(name);
      REQUIRE_MESSAGE(view_test::is_number(x), "no number at " << name);
      (void)x->get_u64(v);
      return v;
    };
    if (field("handed") == 0) continue;
    ++commits;
    compared += field("compared");
    kept += field("kept");
    placed += field("placed");
    freed += field("freed");
    const u64 changed = field("placed") + field("freed") + field("rewritten");
    mixed += field("kept") > 0 && changed > 0 ? 1u : 0u;
  }
  MESSAGE("flight: " << commits << " commits, " << kept << " blocks kept, " << placed << " placed, "
                     << freed << " freed, " << compared << " instances compared");
  CHECK(commits > 2);
  CHECK(placed > 0);
  CHECK(freed > 0);
  CHECK(mixed > 0);
  CHECK(compared == 0);

  const Run still = draw("still.json", "still.png", "still.jsonl");
  REQUIRE_MESSAGE(still.exit_code == 0, still.output);
  image::Image a;
  image::Image b;
  REQUIRE(image::read_image(tmp.file("flight.png"), a) == io::Status::Ok);
  REQUIRE(image::read_image(tmp.file("still.png"), b) == io::Status::Ok);
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  u32 differing = 0;
  for (u32 i = 0; i < a.width * a.height * 4; ++i)
    differing += a.pixels[i] != b.pixels[i] ? 1u : 0u;
  CHECK(differing == 0);
}
TEST_CASE(
    "engine-view: a streamed world's flight names the turn between frames, and a commit "
    "builds no more tiles than the budget") {
  // W82 (apps.md, "The frame record's world"; world.md, "The consumers"): a flight's record carries
  // `world`, the host's turn before the frame — the world's update and what it did inside it, the
  // ground's frame, the rest — measured whole and split into disjoint parts that sum to it, each
  // nested where the record says, and the turn and the renderer's own milliseconds both fit in the
  // wall time to the next frame. Until 2026-11-01 the record named none of it, and the owner's v24
  // flight spent 1.5 s of a 1.6 s frame outside every section it had. The budget: with
  // `world.placements.max_builds` at 1, no frame's update builds more than one tile, where the
  // town's columns come back two tiles at a time, and the second waits as due.
  //
  // T530: the tiles are built on a worker below normal priority (T131) and nothing paces these
  // frames, so on a loaded machine sixty of them were over before it had built one. Each frame
  // waits for the job the last one started, two seconds at most: a flight that still builds none
  // had a worker that did not run for two minutes.
  const test::TempDir tmp("engine_view_world_turn");
  std::string error;
  REQUIRE_MESSAGE(
      ruins::write_synthetic_kit(tmp.file("kit"), ruins::SyntheticKitOptions{}, &error, nullptr),
      error);
  std::string streamed = scene_text(true);
  streamed.insert(
      streamed.size() - 1,
      R"(,"world":{"tile_size":24,"rings":[{"radius":1.5},{"radius":3},{"radius":5}]})");
  REQUIRE(write_text(tmp.file("streamed.json"), streamed));
  REQUIRE(write_text(tmp.file("flight.json"),
                     R"({"format":"engine.camera-path.v1","name":"east-and-back","fps":10,"keys":[)"
                     R"({"time":0,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60},)"
                     R"({"time":3,"position":[262,9,30],"target":[238,1,-4],"fov_deg":60},)"
                     R"({"time":6,"position":[22,9,30],"target":[-2,1,-4],"fov_deg":60}]})"));
  const Run run = view({"--scene",
                        tmp.file("streamed.json"),
                        "--camera-path",
                        tmp.file("flight.json"),
                        "--offscreen",
                        "--frames",
                        "60",
                        "--width",
                        "320",
                        "--height",
                        "180",
                        "--shadows",
                        "off",
                        "--ddc",
                        tmp.file("ddc"),
                        "--repeat",
                        "1",
                        "--benchmark",
                        tmp.file("frames.jsonl"),
                        "--tunable",
                        "world.placements.max_builds=1",
                        "--tunable",
                        "world.placements.build_wait_ms=2000"});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  std::ifstream lines(tmp.file("frames.jsonl"), std::ios::binary);
  std::string line;
  struct Frame {
    u64 frame = 0;
    f64 frame_ms = 0.0;
    f64 cpu_ms = 0.0;
    f64 total = 0.0;
    u64 tiles = 0;
  };
  std::vector<Frame> frames;
  u64 built = 0;
  u64 most = 0;
  u64 pending_seen = 0;
  f64 handover = 0.0;
  while (std::getline(lines, line)) {
    JsonValue r;
    REQUIRE_MESSAGE(parse_json(line, r).ok, line);
    const JsonValue* w = r.find("world");
    if (r.find("frame") == nullptr) continue;  // the summary
    REQUIRE_MESSAGE(w != nullptr, line);
    REQUIRE(w->is_object());
    auto num = [](const JsonValue* o, const char* name) {
      f64 v = 0.0;
      const JsonValue* x = o->find(name);
      REQUIRE_MESSAGE(view_test::is_number(x), "no number at " << name);
      (void)x->get_f64(v);
      return v;
    };
    const f64 total = num(w, "total_ms");
    const f64 parts = num(w, "update_ms") + num(w, "ground_ms") + num(w, "props_ms") +
                      num(w, "ticks_ms") + num(w, "input_ms");
    CAPTURE(line);
    CHECK(total >= 0.0);
    CHECK(num(w, "other_ms") >= -0.001);  // the named parts lie inside the measured turn
    CHECK(std::abs(total - (parts + num(w, "other_ms"))) < 0.001);
    // Nested: the placements' and the renderer's shares inside the update, the hand-over's inside
    // the hand-over.
    CHECK(num(w, "tiles_ms") + num(w, "admit_ms") + num(w, "commit_ms") + num(w, "handover_ms") <=
          num(w, "update_ms") + 0.01);
    CHECK(num(w, "compare_ms") + num(w, "layout_ms") + num(w, "write_ms") + num(w, "after_ms") +
              num(w, "fires_ms") + num(w, "far_ms") + num(w, "relayout_ms") <=
          num(w, "handover_ms") + 0.01);
    // Version 2 (W155): the update by who spent it, disjoint, and the placements' calls by part.
    CHECK(num(w, "ring_ms") + num(w, "drawn_ms") + num(w, "placements_ms") + num(w, "restand_ms") <=
          num(w, "update_ms") + 0.01);
    CHECK(num(w, "events_ms") + num(w, "due_ms") + num(w, "meshes_ms") + num(w, "cells_ms") +
              num(w, "admit_ms") + num(w, "commit_ms") + num(w, "handover_ms") <=
          num(w, "placements_ms") + 0.01);
    if (num(w, "update_ms") > 0.0) CHECK(num(w, "placements_ms") > 0.0);
    const u64 tiles = static_cast<u64>(num(w, "tiles_built"));
    built += tiles;
    pending_seen = std::max(pending_seen, static_cast<u64>(num(w, "pending")));
    handover += num(w, "handover_ms");
    frames.push_back(Frame{static_cast<u64>(num(&r, "frame")), num(&r, "frame_ms"),
                           num(&r, "cpu_ms"), total, tiles});
  }
  REQUIRE(frames.size() == 60);
  std::sort(frames.begin(), frames.end(),
            [](const Frame& a, const Frame& b) { return a.frame < b.frame; });
  // The turn before frame f and its renderer's milliseconds lie inside the wall time from f's
  // start to f + 1's, which is f's own `frame_ms` (FrameRecord version 25, W155).
  for (usize i = 0; i + 1 < frames.size(); ++i) {
    CAPTURE(frames[i].frame);
    // The first frame's update is the restart's complete fill, which the budget does not bound.
    if (frames[i + 1].frame != 0) most = frames[i + 1].tiles > most ? frames[i + 1].tiles : most;
    CHECK(frames[i].frame_ms + 0.001 >= frames[i].total + frames[i].cpu_ms);
  }
  MESSAGE("flight: " << built << " tiles built, at most " << most << " in a frame; hand-over "
                     << handover << " ms");
  f64 wall_ms = 0.0;
  for (const Frame& f : frames)
    wall_ms += f.frame_ms;
  CHECK_MESSAGE(built > 0, "no tile was built in "
                               << frames.size() << " frames and " << wall_ms
                               << " ms, where each frame waits up to 2000 ms for the tile job "
                                  "before it: the worker the tiles are built on never ran, or the "
                                  "frames did not wait");
  CHECK(handover > 0.0);
  CHECK(most <= 1);
  CHECK(pending_seen > 0);
}
#endif
