// End to end: a streamed world's own trees (renderer.md, "Authored instances per tile";
// authored.md). The scene's instances — small oaks with their card levels and spruces with none —
// handed to the `authored` generator a tile at a time draw the whole read's picture where every
// tile is in the inner ring, and a tile handed from one ring's form to the next changes no pixel of
// a still frame (engine-view's handover pass, with the cross-fade off). Compiled with the flora,
// world and authored capabilities; skips (exit 3) on a machine with no Vulkan device.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/image/decode.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace engine;

#if ENGINE_VIEW_WORLD && ENGINE_VIEW_TESTS_FLORA

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run view(const std::vector<std::string>& args) {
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

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream f(path, std::ios::binary);
  f << text;
  return f.good();
}

// authored_scene_tests.cpp's trees, small enough for a debug build.
constexpr const char* k_oak =
    R"({"species":"broadleaf","broadleaf":{"seed":3,"height_m":8,"trunk_radius_m":0.25,)"
    R"("triangle_budget":8000,"card_bake_px":16,"impostor_px":32}})";
// The spruce bakes no chain (`card_bake_px` and `impostor_px` 0): since G120 a conifer bakes one by
// default, which costs a fresh debug cook ten seconds, and this spruce is the decimated-top case.
constexpr const char* k_spruce =
    R"({"species":"conifer","conifer":{"seed":5,"height_m":6,"trunk_radius_m":0.1,)"
    R"("whorls":6,"branches_per_whorl":4,"crown_radius_m":1.5,"triangle_budget":8000,)"
    R"("card_bake_px":0,"impostor_px":0}})";  // no chain (G120): the decimated top, cooked in a
                                              // second

std::string scene_text(const char* world) {
  std::string text =
      R"({"format":"engine.scene.v1","name":"authored-view",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"oak","path":"oak.flora.json"},)"
      R"({"name":"spruce","path":"spruce.flora.json"}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":2,"radius_max":120,"count":70,)"
      R"("seed":11,"scale_min":0.8,"scale_max":1.2},)"
      R"({"mesh":1,"center":[0,0,0],"radius_min":2,"radius_max":120,"count":70,"seed":12}])";
  if (world != nullptr) text += std::string(R"(,"world":)") + world;
  return text + "}";
}

std::vector<std::string> base_args(const test::TempDir& tmp, const char* scene, const char* path,
                                   bool sway = false) {
  return {"--scene",
          tmp.file(scene),
          "--camera-path",
          tmp.file(path),
          "--offscreen",
          "--width",
          "320",
          "--height",
          "180",
          "--shadows",
          "off",
          "--tunable",
          sway ? "renderer.flora.motion=true" : "renderer.flora.motion=false",
          "--ddc",
          tmp.file("ddc")};
}

// The pixels whose colour differs between two captures of one size.
u32 differing_pixels(const std::string& a_path, const std::string& b_path) {
  image::Image a;
  image::Image b;
  REQUIRE(image::read_image(a_path, a) == io::Status::Ok);
  REQUIRE(image::read_image(b_path, b) == io::Status::Ok);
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
  return differing;
}

JsonValue summary_of(const std::string& output) {
  const usize line_start = output.find_last_of('\n', output.size() - 2);
  const std::string last = output.substr(line_start == std::string::npos ? 0 : line_start + 1);
  JsonValue summary;
  REQUIRE_MESSAGE(parse_json(last, summary).ok, last);
  return summary;
}

u64 field_u64(const JsonValue& object, const char* name) {
  const JsonValue* v = object.find(name);
  u64 out = 0;
  if (v != nullptr) v->get_u64(out);
  return out;
}

}  // namespace

TEST_CASE("engine-view: a world's own trees streamed per tile draw the whole read's picture") {
  const test::TempDir tmp("engine_view_authored");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("whole.json"), scene_text(nullptr)));
  // One ring of 30 tiles: every tile the trees stand on is in it, in the full mesh.
  // The 32 m tiles also contain the enlarged three-plane foliage bounds (G87).
  REQUIRE(write_text(tmp.file("streamed.json"),
                     scene_text(R"({"tile_size":32,"rings":[{"radius":30}]})")));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"over","fps":10,"keys":[)"
                     R"({"time":0,"position":[110,30,80],"target":[0,4,0]}]})"));
  std::vector<std::string> whole_args = base_args(tmp, "whole.json", "path.json");
  for (const char* a : {"--frames", "3", "--capture"})
    whole_args.push_back(a);
  whole_args.push_back(tmp.file("whole.png"));
  const Run whole = view(whole_args);
  if (whole.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << whole.output);
    return;
  }
  REQUIRE_MESSAGE(whole.exit_code == 0, whole.output);
  std::vector<std::string> streamed_args = base_args(tmp, "streamed.json", "path.json");
  for (const char* a : {"--frames", "3", "--capture"})
    streamed_args.push_back(a);
  streamed_args.push_back(tmp.file("streamed.png"));
  const Run streamed = view(streamed_args);
  REQUIRE_MESSAGE(streamed.exit_code == 0, streamed.output);
  const JsonValue summary = summary_of(streamed.output);
  const JsonValue* world = summary.find("world");
  REQUIRE(world != nullptr);
  CHECK(field_u64(*world, "authored_streamed") == 140);
  CHECK(field_u64(*world, "tail_pairs") > 0);
  CHECK(field_u64(*world, "refused") == 0);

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
}

TEST_CASE("engine-view: a tree handed to its next ring's distance form changes no pixel") {
  const test::TempDir tmp("engine_view_authored_handover");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(
      tmp.file("streamed.json"),
      scene_text(R"({"tile_size":16,"rings":[{"radius":1.5},{"radius":3},{"radius":6}]})")));
  // Low across the trees from one side to the other, so tiles cross every ring both ways.
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-150,12,10],"target":[0,4,0]},)"
                     R"({"time":4,"position":[150,12,-10],"target":[250,4,0]}]})"));
  std::vector<std::string> args = base_args(tmp, "streamed.json", "path.json");
  for (const char* a : {"--frames", "40", "--lod-fade", "0", "--benchmark"})
    args.push_back(a);
  args.push_back(tmp.file("bench.jsonl"));
  args.push_back("--world-handover");
  args.push_back(tmp.file("handover.jsonl"));
  const Run run = view(args);
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  std::ifstream log(tmp.file("handover.jsonl"), std::ios::binary);
  std::string line;
  u32 handovers = 0;
  u64 changed = 0;
  u64 drawn = 0;
  while (std::getline(log, line)) {
    JsonValue record;
    if (!parse_json(line, record).ok || record.find("coverage_changed") == nullptr) continue;
    ++handovers;
    changed += field_u64(record, "coverage_changed") + field_u64(record, "depth_changed") +
               field_u64(record, "color_changed");
    drawn += field_u64(record, "tile_before");
  }
  MESSAGE(handovers << " handovers over " << drawn << " of their tiles' pixels, " << changed
                    << " changed");
  CHECK(handovers > 0);
  CHECK(drawn > 0);
  CHECK(changed == 0);
}

// Roadmap W74 (renderer.md, "Streamed trees sway"): the trees a tile brings sway as the whole
// read's do, at the same world time — in the inner ring's full mesh, and in the next ring's
// distance form, which is cut for the sway's padded spheres and sways with its source's parts.
TEST_CASE("engine-view: a world's streamed trees sway as the whole read's do") {
  const test::TempDir tmp("engine_view_authored_sway");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("whole.json"), scene_text(nullptr)));
  REQUIRE(write_text(tmp.file("inner.json"),
                     scene_text(R"({"tile_size":32,"rings":[{"radius":30}]})")));
  // Two rings: the trees within two tiles of the camera are full meshes, the rest their ring-1
  // form, whose floor (33 m) is inside the sway's range.
  REQUIRE(write_text(tmp.file("rings.json"),
                     scene_text(R"({"tile_size":32,"rings":[{"radius":2},{"radius":30}]})")));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"over","fps":10,"keys":[)"
                     R"({"time":0,"position":[110,30,80],"target":[0,4,0]}]})"));
  // Thirty frames: the sway's clock at half a second, every tree off its rest pose.
  const auto capture = [&](const char* scene, bool sway, const char* png,
                           const std::vector<const char*>& extra = {}) {
    std::vector<std::string> args = base_args(tmp, scene, "path.json", sway);
    for (const char* a : {"--frames", "30", "--lod-fade", "0", "--capture"})
      args.push_back(a);
    args.push_back(tmp.file(png));
    for (const char* a : extra)
      args.push_back(a);
    return view(args);
  };
  const Run whole = capture("whole.json", true, "whole.png");
  if (whole.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << whole.output);
    return;
  }
  REQUIRE_MESSAGE(whole.exit_code == 0, whole.output);
  const Run rigid = capture("whole.json", false, "rigid.png");
  REQUIRE_MESSAGE(rigid.exit_code == 0, rigid.output);
  const Run inner = capture("inner.json", true, "inner.png");
  REQUIRE_MESSAGE(inner.exit_code == 0, inner.output);
  // The second ring sways only when the range reaches its floor (the default, 0, keeps forms
  // rigid).
  const Run rings =
      capture("rings.json", true, "rings.png", {"--tunable", "renderer.flora.sway_m=100"});
  REQUIRE_MESSAGE(rings.exit_code == 0, rings.output);
  // Before W74: the same streamed world with its tail drawn rigid.
  const Run before =
      capture("inner.json", true, "before.png", {"--tunable", "renderer.flora.tail=false"});
  REQUIRE_MESSAGE(before.exit_code == 0, before.output);

  for (const Run* run : {&inner, &rings}) {
    const JsonValue summary = summary_of(run->output);
    const JsonValue* flora = summary.find("flora");
    REQUIRE(flora != nullptr);
    REQUIRE(flora->is_object());
    CHECK(field_u64(*flora, "tail_instances") == 140);
    CHECK(field_u64(*flora, "tail_records") >= 140);
  }
  const u32 swayed = differing_pixels(tmp.file("whole.png"), tmp.file("rigid.png"));
  const u32 inner_diff = differing_pixels(tmp.file("whole.png"), tmp.file("inner.png"));
  const u32 rings_diff = differing_pixels(tmp.file("whole.png"), tmp.file("rings.png"));
  const u32 before_diff = differing_pixels(tmp.file("whole.png"), tmp.file("before.png"));
  MESSAGE("the sway moves " << swayed << " pixels of the whole read; streamed in one ring "
                            << inner_diff << " differ, in two " << rings_diff
                            << ", with the tail rigid " << before_diff);
  CHECK(swayed > 20);  // 76 at 320 x 180 from 136 m, half a second in (2026-10-24)
  CHECK(inner_diff == 0);
  CHECK(rings_diff == 0);
  CHECK(before_diff > 20);
}

// Roadmap R95 (renderer.md, "The field kind"): a sward is posed by the pool pass from the frame's
// field block alone, so a streamed read draws the whole read's swaying grass to the pixel, in one
// ring and in two, takes no tail record and no part of the pose table, and a second run of the
// same frames draws the same bytes. The caster policy keeps it out of every cascade but the
// nearest and out of the pool there.
constexpr const char* k_sward =
    R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
    R"("tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,"seed":8801,)"
    R"("triangle_budget":2400,"card_px":32}})";

std::string sward_text(const char* world) {
  std::string text =
      R"({"format":"engine.scene.v1","name":"sward-view",)"
      R"("terrain":{"size":65,"extent":200,"seed":7,"dune_height":0.05,"dune_wavelength":60,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"sward","path":"sward.flora.json"}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":0.5,"radius_max":28,"count":160,)"
      R"("seed":21}])";
  if (world != nullptr) text += std::string(R"(,"world":)") + world;
  return text + "}";
}

TEST_CASE("engine-view: a streamed sward sways as a field, as the whole read's does") {
  const test::TempDir tmp("engine_view_sward_field");
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  REQUIRE(write_text(tmp.file("whole.json"), sward_text(nullptr)));
  REQUIRE(write_text(tmp.file("inner.json"),
                     sward_text(R"({"tile_size":16,"rings":[{"radius":30}]})")));
  REQUIRE(write_text(tmp.file("rings.json"),
                     sward_text(R"({"tile_size":16,"rings":[{"radius":1.5},{"radius":30}]})")));
  // Knee height, looking along the grass.
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"low","fps":10,"keys":[)"
                     R"({"time":0,"position":[-3,0.9,-3],"target":[6,0.1,6]}]})"));
  const auto capture = [&](const char* scene, bool sway, const char* png,
                           const std::vector<const char*>& extra = {}) {
    std::vector<std::string> args = base_args(tmp, scene, "path.json", sway);
    for (const char* a : {"--frames", "30", "--lod-fade", "0", "--capture"})
      args.push_back(a);
    args.push_back(tmp.file(png));
    for (const char* a : extra)
      args.push_back(a);
    return view(args);
  };
  const Run whole = capture("whole.json", true, "whole.png");
  if (whole.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << whole.output);
    return;
  }
  REQUIRE_MESSAGE(whole.exit_code == 0, whole.output);
  const Run again = capture("whole.json", true, "again.png");
  REQUIRE_MESSAGE(again.exit_code == 0, again.output);
  const Run rigid = capture("whole.json", false, "rigid.png");
  REQUIRE_MESSAGE(rigid.exit_code == 0, rigid.output);
  const Run inner = capture("inner.json", true, "inner.png");
  REQUIRE_MESSAGE(inner.exit_code == 0, inner.output);
  const Run rings =
      capture("rings.json", true, "rings.png", {"--tunable", "renderer.flora.sway_m=100"});
  REQUIRE_MESSAGE(rings.exit_code == 0, rings.output);

  const JsonValue whole_summary = summary_of(whole.output);
  const JsonValue* whole_flora = whole_summary.find("flora");
  REQUIRE(whole_flora != nullptr);
  REQUIRE(whole_flora->is_object());
  CHECK(field_u64(*whole_flora, "field_instances") == 160);
  CHECK(field_u64(*whole_flora, "instances") == 0);  // nothing the CPU poses
  CHECK(field_u64(*whole_flora, "parts") == 0);
  CHECK(field_u64(*whole_flora, "untraced") == 160);
  CHECK(field_u64(*whole_flora, "casters_nearest") == 160);
  CHECK(field_u64(*whole_flora, "casters_rest") == 160);
  for (const Run* run : {&inner, &rings}) {
    const JsonValue summary = summary_of(run->output);
    const JsonValue* flora = summary.find("flora");
    REQUIRE(flora != nullptr);
    REQUIRE(flora->is_object());
    MESSAGE("streamed: " << field_u64(*flora, "field_instances") << " field instances, "
                         << field_u64(*flora, "tail_records") << " tail records, "
                         << field_u64(*flora, "tail_bytes") << " tail bytes, "
                         << field_u64(*flora, "pose_table_bytes") << " pose-table bytes");
    CHECK(field_u64(*flora, "field_instances") == 160);
    CHECK(field_u64(*flora, "tail_records") == 0);
    CHECK(field_u64(*flora, "tail_bytes") == 0);
    // The table is the field block a slot and nothing else: three slots of 240 bytes (160 until
    // R152 gave the block the far field's rest distance, the roots' reach and the field records).
    CHECK(field_u64(*flora, "pose_table_bytes") == 720);
  }
  const u32 swayed = differing_pixels(tmp.file("whole.png"), tmp.file("rigid.png"));
  const u32 replay = differing_pixels(tmp.file("whole.png"), tmp.file("again.png"));
  const u32 inner_diff = differing_pixels(tmp.file("whole.png"), tmp.file("inner.png"));
  const u32 rings_diff = differing_pixels(tmp.file("whole.png"), tmp.file("rings.png"));
  MESSAGE("the field moves " << swayed << " pixels of the whole read; again " << replay
                             << " differ; streamed in one ring " << inner_diff << ", in two "
                             << rings_diff);
  CHECK(swayed > 100);
  CHECK(replay == 0);
  CHECK(inner_diff == 0);
  CHECK(rings_diff == 0);
}

// A refused commit keeps the device (renderer.md; R95): with the tail's ceiling at 1 MiB the
// streamed trees' room cannot grow, so their tiles' commits are refused with a sentence before
// anything changes, and the frames go on — the run ends well, its capture written, and nothing
// reaches the device as an out-of-memory loss.
TEST_CASE("engine-view: a tile commit past the tail's budget is refused and the device lives") {
  const test::TempDir tmp("engine_view_tail_refused");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("inner.json"),
                     scene_text(R"({"tile_size":32,"rings":[{"radius":30}]})")));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"over","fps":10,"keys":[)"
                     R"({"time":0,"position":[110,30,80],"target":[0,4,0]}]})"));
  std::vector<std::string> args = base_args(tmp, "inner.json", "path.json", true);
  for (const char* a :
       {"--frames", "8", "--tunable", "renderer.flora.tail_budget_mib=1", "--capture"})
    args.push_back(a);
  args.push_back(tmp.file("refused.png"));
  const Run run = view(args);
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  const JsonValue summary = summary_of(run.output);
  const JsonValue* flora = summary.find("flora");
  REQUIRE(flora != nullptr);
  REQUIRE(flora->is_object());
  const u64 refused = field_u64(*flora, "tail_refused");
  const usize sentence = run.output.find("renderer.flora.tail_budget_mib");
  MESSAGE("refused " << refused << " commits; "
                     << (sentence != std::string::npos ? run.output.substr(sentence, 200) : ""));
  CHECK(refused > 0);
  CHECK(sentence != std::string::npos);
  CHECK(field_u64(*flora, "tail_instances") == 0);  // the frame went on without the tiles
  image::Image picture;
  CHECK(image::read_image(tmp.file("refused.png"), picture) == io::Status::Ok);
}

// The caster policy (renderer.md, "The caster policy"): the sward's species casts into the nearest
// cascade alone, from its rest pose, and is never in the ray tracing chain's structures. Against a
// run with the policy off (every cascade, the swaying pose, traced): fewer cascade pairs, no pool
// block for a cascade's grass, and no cluster of it in the frame's structures.
TEST_CASE("engine-view: a sward casts into the nearest cascade at rest and is never traced") {
  const test::TempDir tmp("engine_view_sward_policy");
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  REQUIRE(write_text(tmp.file("whole.json"), sward_text(nullptr)));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"low","fps":10,"keys":[)"
                     R"({"time":0,"position":[-3,0.9,-3],"target":[6,0.1,6]}]})"));
  const auto run_with = [&](const char* shadows, bool policy, const char* png) {
    std::vector<std::string> args = base_args(tmp, "whole.json", "path.json", true);
    for (std::string& a : args) {
      if (a == "off") a = shadows;  // base_args' `--shadows off`
    }
    for (const char* a : {"--frames", "12", "--lod-fade", "0", "--tunable"})
      args.push_back(a);
    args.push_back(policy ? "renderer.flora.caster_policy=true"
                          : "renderer.flora.caster_policy=false");
    args.push_back("--capture");
    args.push_back(tmp.file(png));
    args.push_back("--benchmark");
    args.push_back(tmp.file(std::string(png) + ".jsonl"));
    return view(args);
  };
  // The flight's summary, the benchmark file's last line: the median of a per-frame count.
  const auto median_of = [&](const char* png, const char* name,
                             const char* inner = nullptr) -> f64 {
    std::ifstream file(tmp.file(std::string(png) + ".jsonl"), std::ios::binary);
    std::string line;
    std::string last;
    while (std::getline(file, line))
      if (!line.empty()) last = line;
    JsonValue record;
    if (!parse_json(last, record).ok) return -1.0;
    const JsonValue* value = record.find(name);
    if (inner != nullptr && value != nullptr && value->is_object()) value = value->find(inner);
    if (value == nullptr || !value->is_object()) return -1.0;
    const JsonValue* median = value->find("median");
    f64 out = -1.0;
    if (median != nullptr) median->get_f64(out);
    return out;
  };
  const Run csm = run_with("csm", true, "csm.png");
  if (csm.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << csm.output);
    return;
  }
  REQUIRE_MESSAGE(csm.exit_code == 0, csm.output);
  const Run csm_all = run_with("csm", false, "csm_all.png");
  REQUIRE_MESSAGE(csm_all.exit_code == 0, csm_all.output);
  const f64 pairs = median_of("csm.png", "shadow_pairs");
  const f64 pairs_all = median_of("csm_all.png", "shadow_pairs");
  MESSAGE("cascades: " << pairs << " shadow pairs with the policy, " << pairs_all
                       << " without; the pictures differ by "
                       << differing_pixels(tmp.file("csm.png"), tmp.file("csm_all.png"))
                       << " pixels");
  CHECK(pairs >= 0.0);
  CHECK(pairs < pairs_all);

  const Run rt = run_with("rt", true, "rt.png");
  if (rt.exit_code == 0) {
    const Run rt_all = run_with("rt", false, "rt_all.png");
    REQUIRE_MESSAGE(rt_all.exit_code == 0, rt_all.output);
    // The chain's structures built a frame (the benchmark's `rt.built`): the ground's alone with
    // the policy, the ground's and the grass's without it.
    const f64 built = median_of("rt.png", "rt", "built");
    const f64 built_all = median_of("rt_all.png", "rt", "built");
    MESSAGE("the chain: " << built << " structures built a frame with the policy, " << built_all
                          << " without it");
    if (built >= 0.0 && built_all >= 0.0) CHECK(built < built_all);
  } else {
    MESSAGE("no traced shadows on this device: " << rt.output.substr(0, 200));
  }
}

// A tile that leaves and comes back brings its trees back in the phase they had: a tree's seed is
// its place in the scene file, never the order the tiles came in, so a flight out of every ring
// and back draws, at the same world time, what a camera that never moved draws.
TEST_CASE("engine-view: a streamed tree that leaves and comes back sways in its own phase") {
  const test::TempDir tmp("engine_view_authored_return");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("streamed.json"),
                     scene_text(R"({"tile_size":32,"rings":[{"radius":2},{"radius":30}]})")));
  REQUIRE(write_text(tmp.file("stay.json"),
                     R"({"format":"engine.camera-path.v1","name":"stay","fps":10,"keys":[)"
                     R"({"time":0,"position":[110,30,80],"target":[0,4,0]},)"
                     R"({"time":4,"position":[110,30,80],"target":[0,4,0]}]})"));
  // Out past the outer ring's 960 m, where every tile has gone, and back for the last two seconds.
  REQUIRE(write_text(tmp.file("away.json"),
                     R"({"format":"engine.camera-path.v1","name":"away","fps":10,"keys":[)"
                     R"({"time":0,"position":[110,30,80],"target":[0,4,0]},)"
                     R"({"time":1,"position":[2600,30,80],"target":[2500,4,0]},)"
                     R"({"time":2,"position":[110,30,80],"target":[0,4,0]},)"
                     R"({"time":4,"position":[110,30,80],"target":[0,4,0]}]})"));
  const auto fly = [&](const char* path, const char* png) {
    std::vector<std::string> args = base_args(tmp, "streamed.json", path, true);
    // Both rings swaying, so every one of the 140 trees leaves and comes back with a phase.
    for (const char* a : {"--tunable", "renderer.flora.sway_m=100", "--frames", "40", "--lod-fade",
                          "0", "--capture"})
      args.push_back(a);
    args.push_back(tmp.file(png));
    return view(args);
  };
  const Run stay = fly("stay.json", "stay.png");
  if (stay.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << stay.output);
    return;
  }
  REQUIRE_MESSAGE(stay.exit_code == 0, stay.output);
  const Run away = fly("away.json", "away.png");
  REQUIRE_MESSAGE(away.exit_code == 0, away.output);
  const JsonValue summary = summary_of(away.output);
  const JsonValue* flora = summary.find("flora");
  REQUIRE(flora != nullptr);
  REQUIRE(flora->is_object());
  CHECK(field_u64(*flora, "tail_instances") == 140);
  const u32 differing = differing_pixels(tmp.file("stay.png"), tmp.file("away.png"));
  MESSAGE("away and back against staying: " << differing << " pixels differ");
  CHECK(differing == 0);
}

// Roadmap R94 (renderer.md, "Static structures for rigid forms"): under the ray tracing chain a
// rigid distance form is drawn at its fixed cut — its frontier — and traced against structures
// built once, so the traced shadows of the raster picture and the ray-traced picture itself are
// the bytes the per-frame build of the same cut gives (`renderer.rt.static_build=false`), in two
// rings past the inner one; and the frame builds only what is not a form.
TEST_CASE("engine-view: a rigid form's structures built once trace the per-frame build's bytes") {
  const test::TempDir tmp("engine_view_rt_static_forms");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(
      tmp.file("streamed.json"),
      scene_text(R"({"tile_size":16,"rings":[{"radius":1.5},{"radius":3},{"radius":6}]})")));
  // Low over the trees' edge, looking across them: the inner ring's full meshes, both outer
  // rings' forms, and the forms' traced shadows on the sand.
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  const auto capture = [&](const char* png, const std::vector<const char*>& extra) {
    std::vector<std::string> args = base_args(tmp, "streamed.json", "path.json");
    args.erase(args.begin() + 9, args.begin() + 11);  // the base's --shadows off
    for (const char* a : {"--frames", "3", "--capture"})
      args.push_back(a);
    args.push_back(tmp.file(png));
    for (const char* a : extra)
      args.push_back(a);
    return view(args);
  };
  struct Case {
    const char* name;
    std::vector<const char*> mode;
  };
  const Case cases[] = {{"traced shadows", {"--shadows", "rt"}},
                        {"ray path", {"--raster", "rt", "--shadows", "rt"}}};
  for (const Case& c : cases) {
    std::vector<const char*> per_frame = c.mode;
    for (const char* a : {"--tunable", "renderer.rt.static_build=false"})
      per_frame.push_back(a);
    const Run built_once = capture("once.png", c.mode);
    if (built_once.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << built_once.output);
      return;
    }
    REQUIRE_MESSAGE(built_once.exit_code == 0, built_once.output);
    const Run every_frame = capture("every.png", per_frame);
    REQUIRE_MESSAGE(every_frame.exit_code == 0, every_frame.output);
    const JsonValue once_summary = summary_of(built_once.output);
    const JsonValue every_summary = summary_of(every_frame.output);
    const JsonValue* once_rt = once_summary.find("rt");
    const JsonValue* every_rt = every_summary.find("rt");
    REQUIRE(once_rt != nullptr);
    REQUIRE(every_rt != nullptr);
    const u32 differing = differing_pixels(tmp.file("once.png"), tmp.file("every.png"));
    MESSAGE(std::string(c.name) << ": " << field_u64(*once_rt, "static_forms") << " forms of "
                                << field_u64(*once_rt, "static_clusters")
                                << " clusters built once, "
                                << field_u64(*once_rt, "static_instances")
                                << " instances referencing them; " << differing
                                << " pixels differ from the per-frame build");
    CHECK(field_u64(*once_rt, "static_forms") > 0);
    CHECK(field_u64(*once_rt, "static_instances") > 0);
    CHECK(field_u64(*once_rt, "static_bytes") > 0);
    CHECK(field_u64(*every_rt, "static_instances") == 0);
    CHECK(differing == 0);
  }
}

// Roadmap R435 (renderer.md, "A kept structure's instance leaves the traced lists"): under traced
// primaries and shadows with the bounce, leaving the instances whose structures are kept out of the
// cull's lists moves no pixel and no id, while the lists do shrink; and a rasterized picture is
// given the lists it always had. The comparison is `read` against `on`, which differ by the lists
// alone. `off` and `read` differ by whether a ray reads the fade word of a cluster the frame did
// not list, which nothing wrote (R438): there the ids are held and the colour is only reported.
//
// Two legs. The first is the cull's instance pass alone with the opacity micromaps where the device
// has them; there a shadow, bounce or reflection ray never hands its loop a triangle a micromap
// covers, so only the primary rays ask the fade test. The second has the micromaps off, so that
// every ray loop asks it, and puts the instance pass behind the node pass. The runs are measured
// ones (`--benchmark`), since only those fill the summary's visible pairs. Wants cluster
// acceleration structures and ray queries.
TEST_CASE("engine-view: a kept structure's instance out of the traced lists moves no pixel") {
  const test::TempDir tmp("engine_view_kept_unlisted");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(
      tmp.file("streamed.json"),
      scene_text(R"({"tile_size":16,"rings":[{"radius":1.5},{"radius":3},{"radius":6}]})")));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  struct Shot {
    Run run;
    std::string png;
    std::string ids;     // the capture's id buffer, whole
    f64 listed = -1.0;   // the summary's median of the visible pairs
    u64 referenced = 0;  // instances on a kept structure
  };
  const auto capture = [&](const std::string& stem, const char* kept,
                           const std::vector<const char*>& mode) {
    Shot shot;
    shot.png = tmp.file(stem + ".png");
    std::vector<std::string> args = base_args(tmp, "streamed.json", "path.json");
    args.erase(args.begin() + 9, args.begin() + 11);  // the base's --shadows off
    for (const char* a : {"--frames", "3", "--repeat", "1", "--warmup", "2", "--warmup-seconds",
                          "0", "--capture-channels", "ids", "--tunable", "renderer.gi.mode=bounce",
                          "--capture"})
      args.push_back(a);
    args.push_back(shot.png);
    args.push_back("--benchmark");
    args.push_back(tmp.file(stem + ".jsonl"));
    args.push_back("--tunable");
    args.push_back(std::string("renderer.cull.kept_unlisted=") + kept);
    for (const char* a : mode)
      args.push_back(a);
    shot.run = view(args);
    if (shot.run.exit_code != 0) return shot;
    std::ifstream f(tmp.file(stem + ".ids.bin"), std::ios::binary);
    std::stringstream bytes;
    bytes << f.rdbuf();
    shot.ids = bytes.str();
    REQUIRE(shot.ids.size() == usize{320} * 180 * 12);  // instance, cluster, triangle
    const JsonValue summary = summary_of(shot.run.output);
    const JsonValue* pairs = summary.find("visible_pairs");
    REQUIRE_MESSAGE(pairs != nullptr, shot.run.output);
    const JsonValue* median = pairs->find("median");
    REQUIRE(median != nullptr);
    REQUIRE(median->get_f64(shot.listed));
    REQUIRE(shot.listed > 0.0);  // 0 is an unmeasured run's, and two of them compare equal
    const JsonValue* rt = summary.find("rt");
    REQUIRE(rt != nullptr);
    shot.referenced = field_u64(*rt, "static_instances");
    // A full run would drop pairs, and the runs are sized by what earlier frames listed.
    const JsonValue* runs = summary.find("runs");
    REQUIRE(runs != nullptr);
    REQUIRE(runs->find("drops_last") != nullptr);
    CHECK(field_u64(*runs, "drops_last") == 0);
    return shot;
  };
  struct Leg {
    const char* name;
    const char* nodes;
    const char* micromaps;
  };
  const Leg legs[] = {
      {"micromaps", "renderer.cull.nodes=false", "renderer.shadow.micromaps=true"},
      {"loops", "renderer.cull.nodes=true", "renderer.shadow.micromaps=false"}};
  for (const Leg& leg : legs) {
    const std::string name = leg.name;
    CAPTURE(name);
    const std::vector<const char*> traced = {"--raster",  "rt",      "--shadows", "rt",
                                             "--tunable", leg.nodes, "--tunable", leg.micromaps};
    const Shot off = capture("off-" + name, "off", traced);
    if (off.run.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << off.run.output);
      return;
    }
    REQUIRE_MESSAGE(off.run.exit_code == 0, off.run.output);
    REQUIRE(off.referenced > 0);  // no kept structure: the case would compare two equal runs
    const Shot read = capture("read-" + name, "read", traced);
    REQUIRE_MESSAGE(read.run.exit_code == 0, read.run.output);
    const Shot on = capture("on-" + name, "on", traced);
    REQUIRE_MESSAGE(on.run.exit_code == 0, on.run.output);
    const u32 lists = differing_pixels(read.png, on.png);
    const u32 word = differing_pixels(off.png, read.png);
    MESSAGE(name << ": " << read.listed << " pairs listed, " << on.listed
                 << " with the kept ones out, " << on.referenced << " kept instances; " << lists
                 << " pixels differ by the lists, " << word << " by the unwritten fade word");
    CHECK(on.referenced == off.referenced);
    CHECK(read.listed == off.listed);
    CHECK(on.listed < read.listed);
    CHECK(lists == 0);
    const bool same_ids = on.ids == read.ids;
    CHECK(same_ids);
    const bool same_ids_as_off = off.ids == read.ids;
    CHECK(same_ids_as_off);
  }
  // The rasterized picture under traced shadows draws from the lists: asked for, the switch
  // resolves to off, so the counts, the ids and the colour are the ones without it.
  const std::vector<const char*> rastered = {"--raster", "hw", "--shadows", "rt"};
  const Shot plain = capture("hw-off", "off", rastered);
  REQUIRE_MESSAGE(plain.run.exit_code == 0, plain.run.output);
  const Shot asked = capture("hw-on", "on", rastered);
  REQUIRE_MESSAGE(asked.run.exit_code == 0, asked.run.output);
  CHECK(asked.listed == plain.listed);
  const bool same_raster_ids = asked.ids == plain.ids;
  CHECK(same_raster_ids);
  CHECK(differing_pixels(plain.png, asked.png) == 0);
}

// Roadmap R101 (renderer.md, "The resident cluster structure cache"): the inner ring's trees are
// rigid full meshes, so their clusters' structures are built once into the cache and referenced
// by every instance and frame after; with the static forms off, the forms are cut by distance and
// cached as well. Under traced shadows and under the ray path the picture is the bytes the
// per-frame build gives (`renderer.rt.cache=false`), and a streamed world's frames build into the
// cache only what they draw first.
TEST_CASE("engine-view: a streamed world's cached structures trace the per-frame build's bytes") {
  const test::TempDir tmp("engine_view_rt_cache");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(
      tmp.file("streamed.json"),
      scene_text(R"({"tile_size":16,"rings":[{"radius":1.5},{"radius":3},{"radius":6}]})")));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  const auto capture = [&](const char* png, const std::vector<const char*>& extra) {
    std::vector<std::string> args = base_args(tmp, "streamed.json", "path.json");
    args.erase(args.begin() + 9, args.begin() + 11);  // the base's --shadows off
    for (const char* a : {"--frames", "3", "--capture"})
      args.push_back(a);
    args.push_back(tmp.file(png));
    for (const char* a : extra)
      args.push_back(a);
    return view(args);
  };
  struct Case {
    const char* name;
    std::vector<const char*> mode;
  };
  const Case cases[] = {{"traced shadows", {"--shadows", "rt"}},
                        {"ray path", {"--raster", "rt", "--shadows", "rt"}},
                        {"forms cut by distance",
                         {"--shadows", "rt", "--tunable", "renderer.rt.static_forms=false"}}};
  for (const Case& c : cases) {
    std::vector<const char*> per_frame = c.mode;
    for (const char* a : {"--tunable", "renderer.rt.cache=false"})
      per_frame.push_back(a);
    std::vector<const char*> with_cache = c.mode;
    for (const char* a : {"--tunable", "renderer.rt.cache=true"})
      with_cache.push_back(a);
    const Run cached = capture("cached.png", with_cache);
    if (cached.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << cached.output);
      return;
    }
    REQUIRE_MESSAGE(cached.exit_code == 0, cached.output);
    const Run every_frame = capture("every.png", per_frame);
    REQUIRE_MESSAGE(every_frame.exit_code == 0, every_frame.output);
    const JsonValue cached_summary = summary_of(cached.output);
    const JsonValue every_summary = summary_of(every_frame.output);
    const JsonValue* cached_rt = cached_summary.find("rt");
    const JsonValue* every_rt = every_summary.find("rt");
    REQUIRE(cached_rt != nullptr);
    REQUIRE(every_rt != nullptr);
    const u32 differing = differing_pixels(tmp.file("cached.png"), tmp.file("every.png"));
    MESSAGE(std::string(c.name) << ": the cache keeps " << field_u64(*cached_rt, "cache_clusters")
                                << " clusters of " << field_u64(*cached_rt, "cache_meshes")
                                << " meshes in " << field_u64(*cached_rt, "cache_slots")
                                << " slots, built " << field_u64(*cached_rt, "cache_built_total")
                                << " of them; " << differing
                                << " pixels differ from the per-frame build");
    CHECK(field_u64(*cached_rt, "cache_meshes") > 0);
    CHECK(field_u64(*cached_rt, "cache_built_total") > 0);
    CHECK(field_u64(*cached_rt, "cache_overflow") == 0);
    CHECK(field_u64(*every_rt, "cache_slots") == 0);
    CHECK(differing == 0);
  }
}

namespace {

// A denser grove than `scene_text`'s — 1,200 of each tree, a wider inner ring — so that a frame
// under traced shadows wants several thousand structures, well past what 16 MiB of them hold.
// It was 400 until 2026-11-04, when main's flora commits made the trees lighter and the frame's
// demand fell to 2,574 structures, under the 2,621 that 16 MiB holds: nothing overflowed.
std::string dense_scene_text() {
  std::string text = scene_text(R"({"tile_size":16,"rings":[{"radius":4},{"radius":8}]})");
  for (usize at = text.find(R"("count":70)"); at != std::string::npos;
       at = text.find(R"("count":70)", at)) {
    text.replace(at, 10, R"("count":1200)");
  }
  return text;
}

// How many frame records a run's benchmark wrote: the frames its summary's sums cover.
u64 records_of(const std::string& bench) {
  std::ifstream log(bench, std::ios::binary);
  std::string line;
  u64 records = 0;
  while (std::getline(log, line)) {
    JsonValue record;
    if (parse_json(line, record).ok && record.find("frame") != nullptr) ++records;
  }
  return records;
}

// The most structures a frame of a run wanted, from its benchmark records (`rt_wanted`).
u64 wanted_most(const std::string& bench) {
  std::ifstream log(bench, std::ios::binary);
  std::string line;
  u64 most = 0;
  while (std::getline(log, line)) {
    JsonValue record;
    if (!parse_json(line, record).ok || record.find("frame") == nullptr) continue;
    most = std::max(most, field_u64(record, "rt_wanted"));
  }
  return most;
}

// The most shadow casters a frame of the run kept (the summary's percentiles; still frames).
u64 casters_max(const JsonValue& summary) {
  const JsonValue* casters = summary.find("shadow_casters");
  return casters != nullptr ? field_u64(*casters, "max") : 0u;
}

// Traced shadows over the dense grove at 640 x 360, `frames` frames into `bench` and `png`.
Run traced_dense(const test::TempDir& tmp, const char* bench, const char* png, u32 frames,
                 const std::vector<const char*>& extra) {
  std::vector<std::string> args = base_args(tmp, "dense.json", "path.json");
  args[6] = "640";
  args[8] = "360";
  args[10] = "rt";  // --shadows rt
  for (const std::string& a :
       {std::string("--frames"), std::to_string(frames), std::string("--benchmark"),
        tmp.file(bench), std::string("--capture"), tmp.file(png)})
    args.push_back(a);
  for (const char* a : extra)
    args.push_back(a);
  return view(args);
}

}  // namespace

// R94: the first capacity is what the scene could want — its pairs less the static forms', in
// every view — clamped to the budget, so a streamed world's first frame is drawn complete and no
// growth lands as its first tiles arrive. The floor is lowered to 256 (`renderer.rt.initial_
// clusters`), under which the old first capacity (the union or the floor) dropped instances over
// the first frames while the policy grew towards what they wanted.
TEST_CASE("engine-view: a streamed world's first frames under traced shadows are complete") {
  const test::TempDir tmp("engine_view_rt_first_capacity");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("dense.json"), dense_scene_text()));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  // The frame's own builds: the grove is rigid, so with the cluster cache (renderer.md, "The
  // resident cluster structure cache") it would build none and have nothing to size.
  const Run run = traced_dense(
      tmp, "bench.jsonl", "first.png", 60,
      {"--tunable", "renderer.rt.initial_clusters=256", "--tunable", "renderer.rt.cache=false"});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  const JsonValue summary = summary_of(run.output);
  const JsonValue* rt = summary.find("rt");
  REQUIRE(rt != nullptr);
  std::ifstream log(tmp.file("bench.jsonl"), std::ios::binary);
  std::string line;
  u32 frames = 0;
  u32 incomplete = 0;
  u64 wanted_max = 0;
  while (std::getline(log, line)) {
    JsonValue record;
    if (!parse_json(line, record).ok || record.find("frame") == nullptr) continue;
    ++frames;
    const u64 built = field_u64(record, "rt_built");
    const u64 wanted = field_u64(record, "rt_wanted");
    wanted_max = std::max(wanted_max, wanted);
    incomplete += built < wanted ? 1u : 0u;
  }
  MESSAGE(frames << " frames, " << incomplete << " incomplete, at most " << wanted_max
                 << " structures wanted, " << field_u64(*rt, "grows") << " growths, peak capacity "
                 << field_u64(*rt, "peak_capacity"));
  CHECK(frames >= 60);
  CHECK(wanted_max > 256);  // the floor alone would not have held the first frame
  CHECK(incomplete == 0);
  CHECK(field_u64(*rt, "overflow_frames") == 0);
  CHECK(field_u64(*rt, "grows") == 0);
}

TEST_CASE("engine-view: four rings with static forms and grass keep traced casters") {
  const test::TempDir tmp("engine_view_rt_four_rings");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("sward.flora.json"), k_sward));
  std::string text = scene_text(
      R"({"tile_size":16,"rings":[{"radius":2},{"radius":4},{"radius":8},{"radius":12}]})");
#if ENGINE_VIEW_TESTS_DUNES
  // Waves has no millimetre entries, so only a carried dunes provider can exercise the
  // terrain tile slots beside the four placement rings. Builds without it keep the waves.
  const usize provider = text.find("Waves");
  REQUIRE(provider != std::string::npos);
  text.replace(provider, 5, "Dunes");
#endif
  // A denser grove than scene_text's 70 of each tree: since the flora commits the trees are static
  // forms and since R128 a frame past the budget keeps whole instances, drawn clusters before any
  // caster, so at 70 the drawn demand fit the 1 MiB limit and only casters dropped.
  for (usize at = text.find(R"("count":70)"); at != std::string::npos;
       at = text.find(R"("count":70)", at)) {
    text.replace(at, 10, R"("count":400)");
  }
  const usize meshes = text.find(R"("scatters")");
  REQUIRE(meshes != std::string::npos);
  const usize mesh_end = text.rfind(']', meshes);
  text.insert(mesh_end, R"(,{"name":"sward","path":"sward.flora.json"})");
  const usize scatter_end = text.find(R"(],"world")");
  REQUIRE(scatter_end != std::string::npos);
  text.insert(scatter_end,
              R"(,{"mesh":2,"center":[0,0,0],"radius_max":100,"count":800,"seed":21})");
  REQUIRE(write_text(tmp.file("dense.json"), text));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"four","fps":10,"keys":[)"
                     R"({"time":0,"position":[-30,14,10],"target":[30,2,0]}]})"));
  const Run complete = traced_dense(tmp, "all.jsonl", "all.png", 12,
                                    {"--raster", "hw", "--terrain-tiles", "--terrain-far", "0",
                                     "--tunable", "renderer.flora.motion=true"});
  if (complete.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << complete.output);
    return;
  }
  REQUIRE_MESSAGE(complete.exit_code == 0, complete.output);
  const JsonValue summary = summary_of(complete.output);
  const JsonValue* rt = summary.find("rt");
  const JsonValue* world = summary.find("world");
  REQUIRE(rt != nullptr);
  REQUIRE(world != nullptr);
  const JsonValue* pairs = summary.find("pair_breakdown");
  REQUIRE(pairs != nullptr);
  CHECK(field_u64(*pairs, "prefix_pairs") + field_u64(*pairs, "ring_slot_pairs") +
            field_u64(*pairs, "tail_live_pairs") + field_u64(*pairs, "tail_hole_pairs") ==
        field_u64(*pairs, "pair_count"));
  const JsonValue* rings = pairs->find("rings");
  REQUIRE(rings != nullptr);
#if ENGINE_VIEW_TESTS_DUNES
  REQUIRE(rings->as_array().size() == 4);
#else
  CHECK(rings->as_array().empty());
#endif
  u64 reserved = 0;
  for (const auto& ring : rings->as_array()) {
    CHECK(field_u64(ring, "reserved_pairs") ==
          field_u64(ring, "slots_reserved") * field_u64(ring, "reserved_tile_pairs"));
    CHECK(field_u64(ring, "slots_used") <= field_u64(ring, "slots_reserved"));
    reserved += field_u64(ring, "reserved_pairs");
  }
  CHECK(reserved == field_u64(*pairs, "ring_slot_pairs"));
  const JsonValue* placement_rings = pairs->find("placement_rings");
  REQUIRE(placement_rings != nullptr);
  REQUIRE(placement_rings->as_array().size() == 4);
  u64 tail = 0;
  for (const auto& ring : placement_rings->as_array()) {
    tail += field_u64(ring, "live_pairs");
    const auto* forms = ring.find("forms");
    REQUIRE(forms != nullptr);
    u64 form_pairs = 0;
    for (const auto& form : forms->as_array()) {
      CHECK(field_u64(form, "pairs") == field_u64(form, "instances") * field_u64(form, "clusters"));
      form_pairs += field_u64(form, "pairs");
    }
    CHECK(form_pairs == field_u64(ring, "live_pairs"));
  }
  CHECK(tail == field_u64(*pairs, "tail_live_pairs"));
  CHECK(casters_max(summary) > 0);
  CHECK(field_u64(*rt, "static_instances") > 0);
  CHECK(field_u64(*rt, "overflow_frames") == 0);
  CHECK(field_u64(*rt, "dropped_instances") == 0);
  CHECK(field_u64(*world, "refused") == 0);
  const JsonValue* withheld = world->find("ring_withheld");
  REQUIRE(withheld != nullptr);
  REQUIRE(withheld->as_array().size() == 4);
  for (u32 i = 0; i < withheld->as_array().size(); ++i) {
    u64 count = 1;
    REQUIRE(withheld->as_array()[i].get_u64(count));
    CHECK(count == 0);
  }
  const Run small = traced_dense(
      tmp, "small.jsonl", "small.png", 12,
      {"--raster", "hw", "--rt-budget-mib", "1", "--tunable", "renderer.flora.motion=true"});
  REQUIRE_MESSAGE(small.exit_code == 0, small.output);
  const JsonValue limited = summary_of(small.output);
  const JsonValue* limited_rt = limited.find("rt");
  REQUIRE(limited_rt != nullptr);
  // What the frame wanted against the 1 MiB budget, and what it dropped (R128: since main's lighter
  // flora the frame's drawn clusters fit and only casters go, so dropped_instances is 0).
  MESSAGE("1 MiB: " << wanted_most(tmp.file("small.jsonl"))
                    << " structures wanted against a limit of " << field_u64(*limited_rt, "limit")
                    << "; " << field_u64(*limited_rt, "overflow_frames") << " frames past it, "
                    << field_u64(*limited_rt, "dropped_instances") << " instances and "
                    << field_u64(*limited_rt, "dropped_caster_instances")
                    << " instances' casters dropped");
  CHECK(field_u64(*limited_rt, "overflow_frames") > 0);
  // G133: the run's drop sums are its measured frames' and the capture's, not its warm-up's
  // (seconds of frames at the path's first camera, which the sums counted: 7,426 for this run).
  CHECK(field_u64(*limited_rt, "overflow_frames") <= records_of(tmp.file("small.jsonl")) + 1);
  CHECK(field_u64(*limited_rt, "dropped_instances") > 0);
  CHECK(field_u64(*limited.find("world"), "refused") == 0);
}

// R94, R174: past the budget a frame keeps the largest on screen first, drawn clusters before
// casters at one size (`gfx::ClusterRecordParams::keep`; renderer.md, "Past the capacity, by size
// on screen"), and which structures it drops is a function of the scene and the camera — two runs
// draw the same traced shadows.
TEST_CASE("engine-view: past the budget the chain drops the same structures every run") {
  const test::TempDir tmp("engine_view_rt_drop_order");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("dense.json"), dense_scene_text()));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  // The frame's own builds past their budget: without the cluster cache, which would build none.
  const Run a = traced_dense(tmp, "a.jsonl", "a.png", 3,
                             {"--rt-budget-mib", "16", "--tunable", "renderer.rt.cache=false"});
  if (a.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << a.output);
    return;
  }
  REQUIRE_MESSAGE(a.exit_code == 0, a.output);
  const Run b = traced_dense(tmp, "b.jsonl", "b.png", 3,
                             {"--rt-budget-mib", "16", "--tunable", "renderer.rt.cache=false"});
  REQUIRE_MESSAGE(b.exit_code == 0, b.output);
  for (const Run* run : {&a, &b}) {
    const JsonValue summary = summary_of(run->output);
    const JsonValue* rt = summary.find("rt");
    REQUIRE(rt != nullptr);
    // The premise: the frame wants well more than 16 MiB holds.
    const u64 wanted = wanted_most(tmp.file(run == &a ? "a.jsonl" : "b.jsonl"));
    REQUIRE_MESSAGE(wanted >= 2 * field_u64(*rt, "limit"),
                    wanted << " structures wanted against a limit of " << field_u64(*rt, "limit"));
    MESSAGE(wanted << " wanted, " << field_u64(*rt, "overflow_frames") << " frames past "
                   << field_u64(*rt, "limit") << " structures, "
                   << field_u64(*rt, "dropped_caster_instances") << " casters' instances dropped");
    CHECK(field_u64(*rt, "overflow_frames") > 0);
    // G133: three path frames a repeat and the capture, never the warm-up (8,313 before).
    CHECK(field_u64(*rt, "overflow_frames") <=
          records_of(tmp.file(run == &a ? "a.jsonl" : "b.jsonl")) + 1);
  }
  CHECK(differing_pixels(tmp.file("a.png"), tmp.file("b.png")) == 0);
}

namespace {

// The dense grove's 2,400 trees as a list the scene file holds, first to last or last to first
// (R174): the same placements, each tree's line the same text in both, so the two scenes differ
// only in the order their instances come in. The places are an annulus of 2 to 120 m drawn from a
// fixed sequence, as the scatters' are, and stand on the ground.
std::string listed_grove_text(bool reversed) {
  constexpr u32 k_each = 1200;
  std::vector<std::string> lines;
  u64 state = 0x9e3779b97f4a7c15ull;
  const auto next = [&state]() {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return static_cast<f64>(state >> 11) / static_cast<f64>(u64{1} << 53);
  };
  for (u32 mesh = 0; mesh < 2; ++mesh) {
    for (u32 k = 0; k < k_each; ++k) {
      const f64 angle = next() * 6.283185307179586;
      const f64 radius = std::sqrt(4.0 + (14400.0 - 4.0) * next());
      const f64 scale = mesh == 0 ? 0.8 + 0.4 * next() : 1.0;
      const f64 yaw = next() * 360.0;
      char line[200];
      std::snprintf(line, sizeof(line),
                    R"({"mesh":%u,"translation":[%.3f,0,%.3f],"ground":true,"yaw_deg":%.2f,)"
                    R"("scale":[%.3f,%.3f,%.3f]})",
                    mesh, radius * std::cos(angle), radius * std::sin(angle), yaw, scale, scale,
                    scale);
      lines.emplace_back(line);
    }
  }
  if (reversed) std::reverse(lines.begin(), lines.end());
  std::string text =
      R"({"format":"engine.scene.v1","name":"listed-grove",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"oak","path":"oak.flora.json"},)"
      R"({"name":"spruce","path":"spruce.flora.json"}],"instances":[)";
  for (usize i = 0; i < lines.size(); ++i) {
    if (i > 0) text += ",";
    text += lines[i];
  }
  return text + "]}";
}

}  // namespace

// R174: past the budget which structures a frame keeps is a function of the placements and the
// camera, not of the order the scene lists them (renderer.md, "Past the capacity, by size on
// screen"). The grove listed first to last and last to first, under traced primaries past 16 MiB,
// draws the same picture once both runs stand at one capacity and one limit — the frame's own
// builds with the cache off, and with the cache on and the trees swaying (a swaying tree is built
// every frame; the cache holds the ground), where the guarantee holds for a frame whose cache
// misses all found room, so every frame's must have.
TEST_CASE("engine-view: past the budget the chain drops the same structures in either order") {
  const test::TempDir tmp("engine_view_rt_keep_order");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("forward.json"), listed_grove_text(false)));
  REQUIRE(write_text(tmp.file("reversed.json"), listed_grove_text(true)));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  struct Mode {
    const char* name;
    std::vector<const char*> args;
    bool cache;
  };
  const Mode modes[] = {
      {"the frame's own builds", {"--tunable", "renderer.rt.cache=false"}, false},
      {"the cache on, the trees swaying",
       {"--tunable", "renderer.rt.cache=true", "--tunable", "renderer.flora.motion=true"},
       true}};
  for (const Mode& mode : modes) {
    const std::string name = mode.name;
    CAPTURE(name);
    JsonValue summaries[2];
    for (u32 order = 0; order < 2; ++order) {
      std::vector<std::string> args =
          base_args(tmp, order == 0 ? "forward.json" : "reversed.json", "path.json");
      args[6] = "640";
      args[8] = "360";
      args[10] = "rt";  // --shadows rt
      for (const std::string& a :
           {std::string("--raster"), std::string("rt"), std::string("--rt-budget-mib"),
            std::string("16"), std::string("--frames"), std::string("3"),
            std::string("--benchmark"), tmp.file(order == 0 ? "forward.jsonl" : "reversed.jsonl"),
            std::string("--capture"), tmp.file(order == 0 ? "forward.png" : "reversed.png")})
        args.push_back(a);
      for (const char* a : mode.args)
        args.push_back(a);
      const Run run = view(args);
      if (run.exit_code == 3) {
        MESSAGE("engine-view unavailable here: " << run.output);
        return;
      }
      REQUIRE_MESSAGE(run.exit_code == 0, run.output);
      summaries[order] = summary_of(run.output);
    }
    const JsonValue* rt[2] = {summaries[0].find("rt"), summaries[1].find("rt")};
    REQUIRE(rt[0] != nullptr);
    REQUIRE(rt[1] != nullptr);
    // What each frame built, from its record: the summary's `built_last` is not a path frame's.
    u64 built[2][2] = {};  // per order: the least and the most a frame built
    for (u32 order = 0; order < 2; ++order) {
      const std::string bench = tmp.file(order == 0 ? "forward.jsonl" : "reversed.jsonl");
      const u64 wanted = wanted_most(bench);
      built[order][0] = ~u64{0};
      std::ifstream log(bench, std::ios::binary);
      std::string line;
      while (std::getline(log, line)) {
        JsonValue record;
        if (!parse_json(line, record).ok || record.find("frame") == nullptr) continue;
        built[order][0] = std::min(built[order][0], field_u64(record, "rt_built"));
        built[order][1] = std::max(built[order][1], field_u64(record, "rt_built"));
      }
      MESSAGE((order == 0 ? "first to last: " : "last to first: ")
              << wanted << " wanted against a capacity of " << field_u64(*rt[order], "capacity")
              << " and a limit of " << field_u64(*rt[order], "limit") << ", a frame built "
              << built[order][0] << " to " << built[order][1] << ", "
              << field_u64(*rt[order], "overflow_frames") << " frames past it");
      REQUIRE(wanted > field_u64(*rt[order], "limit"));  // the premise: past the budget
      CHECK(field_u64(*rt[order], "overflow_frames") > 0);
      REQUIRE(built[order][1] > 0);  // some frame was recorded
      CHECK(built[order][0] > 0);    // and none kept nothing
      CHECK(built[order][1] <= field_u64(*rt[order], "capacity"));
      if (mode.cache) {  // a benchmark's summary is FlythroughRt's, its cache fields flat
        CHECK(field_u64(*rt[order], "cache_meshes") > 0);
        CHECK(field_u64(*rt[order], "cache_unbuilt_frames") == 0);
      }
    }
    REQUIRE(field_u64(*rt[0], "capacity") == field_u64(*rt[1], "capacity"));
    REQUIRE(field_u64(*rt[0], "limit") == field_u64(*rt[1], "limit"));
    CHECK(built[0][0] == built[1][0]);
    CHECK(built[0][1] == built[1][1]);
    if (!mode.cache) {
      CHECK(differing_pixels(tmp.file("forward.png"), tmp.file("reversed.png")) == 0);
      continue;
    }
    // Swaying trees draw differently in the two orders inside the budget too (61,874 pixels of
    // 230,400 on the RTX 5090, 2026-11-18, the same command twice the same bytes): that is the
    // sway's or the cache's, not the keep's. So this mode draws both orders again at a chain
    // that holds everything, and past the budget no pixel may part that the whole chain kept.
    for (u32 order = 0; order < 2; ++order) {
      std::vector<std::string> args =
          base_args(tmp, order == 0 ? "forward.json" : "reversed.json", "path.json");
      args[6] = "640";
      args[8] = "360";
      args[10] = "rt";
      for (const std::string& a :
           {std::string("--raster"), std::string("rt"), std::string("--rt-budget-mib"),
            std::string("4096"), std::string("--frames"), std::string("3"),
            std::string("--capture"),
            tmp.file(order == 0 ? "fit-forward.png" : "fit-reversed.png")})
        args.push_back(a);
      for (const char* a : mode.args)
        args.push_back(a);
      const Run run = view(args);
      REQUIRE_MESSAGE(run.exit_code == 0, run.output);
      const JsonValue fit_summary = summary_of(run.output);
      const JsonValue* fit_rt = fit_summary.find("rt");
      REQUIRE(fit_rt != nullptr);
      CHECK(field_u64(*fit_rt, "overflow_frames") == 0);
    }
    image::Image fit[2];
    image::Image past[2];
    REQUIRE(image::read_image(tmp.file("fit-forward.png"), fit[0]) == io::Status::Ok);
    REQUIRE(image::read_image(tmp.file("fit-reversed.png"), fit[1]) == io::Status::Ok);
    REQUIRE(image::read_image(tmp.file("forward.png"), past[0]) == io::Status::Ok);
    REQUIRE(image::read_image(tmp.file("reversed.png"), past[1]) == io::Status::Ok);
    const u32 pixels = fit[0].width * fit[0].height;
    for (const image::Image* i : {&fit[1], &past[0], &past[1]})
      REQUIRE(i->width * i->height == pixels);
    const auto parts = [](const image::Image& a, const image::Image& b, u32 p) {
      for (u32 c = 0; c < 3; ++c)
        if (a.pixels[p * 4 + c] != b.pixels[p * 4 + c]) return true;
      return false;
    };
    u32 sway = 0;
    u32 beyond = 0;
    for (u32 p = 0; p < pixels; ++p) {
      if (parts(fit[0], fit[1], p)) {
        ++sway;
        continue;
      }
      beyond += parts(past[0], past[1], p) ? 1u : 0u;
    }
    MESSAGE(sway << " pixels part between the orders at a whole chain; past the budget " << beyond
                 << " more");
    CHECK(beyond == 0);
  }
}

// R94: the caster horizon. With `--shadow-distance` and `renderer.rt.caster_horizon`, a shadow
// caster farther from the eye than the distance is not built and is counted; one nearer is built
// as before, so the casters kept and the casters past it are the casters without it.
TEST_CASE("engine-view: a shadow caster past the caster horizon casts nothing and is counted") {
  const test::TempDir tmp("engine_view_rt_caster_horizon");
  REQUIRE(write_text(tmp.file("oak.flora.json"), k_oak));
  REQUIRE(write_text(tmp.file("spruce.flora.json"), k_spruce));
  REQUIRE(write_text(tmp.file("dense.json"), dense_scene_text()));
  REQUIRE(write_text(tmp.file("path.json"),
                     R"({"format":"engine.camera-path.v1","name":"across","fps":10,"keys":[)"
                     R"({"time":0,"position":[-60,14,10],"target":[30,2,0]}]})"));
  const Run all = traced_dense(tmp, "all.jsonl", "all.png", 3, {"--shadow-distance", "30"});
  if (all.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << all.output);
    return;
  }
  REQUIRE_MESSAGE(all.exit_code == 0, all.output);
  const Run near =
      traced_dense(tmp, "near.jsonl", "near.png", 3,
                   {"--shadow-distance", "30", "--tunable", "renderer.rt.caster_horizon=true"});
  REQUIRE_MESSAGE(near.exit_code == 0, near.output);

  const JsonValue all_summary = summary_of(all.output);
  const JsonValue near_summary = summary_of(near.output);

  const JsonValue* all_rt = all_summary.find("rt");
  const JsonValue* near_rt = near_summary.find("rt");

  REQUIRE(all_rt != nullptr);
  REQUIRE(near_rt != nullptr);

  const u64 casters_all = casters_max(all_summary);
  const u64 casters_near = casters_max(near_summary);
  const u32 changed = differing_pixels(tmp.file("all.png"), tmp.file("near.png"));

  MESSAGE("casters " << casters_all << " without the horizon, " << casters_near << " within 30 m ("
                     << field_u64(*near_rt, "horizon_casters") << " past it); " << changed
                     << " pixels of the traced shadows change");
  CHECK(field_u64(*all_rt, "horizon_casters") == 0);
  CHECK(field_u64(*near_rt, "horizon_casters") > 0);
  CHECK(casters_near < casters_all);
  CHECK(casters_near + field_u64(*near_rt, "horizon_casters") == casters_all);
}

#endif
