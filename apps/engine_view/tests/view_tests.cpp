// End to end: engine-view renders a few frames into a real window and writes a capture. On a
// machine without a display, a Vulkan device, or mesh shaders the app exits 3 and the test
// records the skip; usage errors are checked everywhere.
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

using namespace engine;

namespace {

struct Run {
  i32 exit_code = -1;
  std::string output;
};

// The built executable, or the bundle's copy of it (tests/support/test_paths.h).
const std::string& view_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}

Run view(const std::vector<std::string>& args) {
  Run run;
  run.exit_code = view_test::run_program(view_exe(), args, run.output);
  return run;
}

// T382: the launcher takes strings and no views, so an argument list cannot hold a view of a string
// that is gone by the call. What it refuses is held here, by the compiler.
using RunProgram = decltype(&view_test::run_program);
static_assert(std::is_invocable_v<RunProgram, const std::string&, const std::vector<std::string>&,
                                  std::string&>);
static_assert(!std::is_invocable_v<RunProgram, const std::string&,
                                   const std::vector<std::string_view>&, std::string&>,
              "run_program must not take a list of views");
static_assert(!std::is_invocable_v<RunProgram, std::string_view, const std::vector<std::string>&,
                                   std::string&>,
              "run_program must not take its program as a view");

}  // namespace

// T382: an argument made in the list's own braces reaches the child whole. In a list of views that
// string was freed at the end of the list's statement, and the child was handed what the heap had
// put there: the debug heap's fill in msvc-debug, and the old bytes, so a pass, in release (both
// seen 2026-12-19). It is longer than a string's own buffer, so it is on the heap; a usage error,
// so no device is asked for.
TEST_CASE("engine-view: an argument made in the list reaches the program whole") {
  const auto made = [] { return std::string("--").append(60, 'q'); };
  const std::vector<std::string> args = {made()};
  std::string output;
  const i32 code = view_test::run_program(view_exe(), args, output);
  CHECK(code == 2);
  const std::string refusal = std::string("unknown argument ").append(made());
  CHECK_MESSAGE(output.find(refusal) != std::string::npos, output);
}

TEST_CASE("engine-view: usage errors exit 2") {
  CHECK(view({"--bogus"}).exit_code == 2);
  CHECK(view({"--width"}).exit_code == 2);
  CHECK(view({"--width", "abc"}).exit_code == 2);
  CHECK(view({"--grid", "1"}).exit_code == 2);
  CHECK(view({"--deform"}).exit_code == 2);
  CHECK(view({"--deform", "bogus"}).exit_code == 2);
  CHECK(view({"--deform-amplitude", "abc"}).exit_code == 2);
  // The output encode's flags: their spellings, and the window's depth refused offscreen.
  CHECK(view({"--dither", "maybe"}).exit_code == 2);
  CHECK(view({"--present-bits", "12"}).exit_code == 2);
  CHECK(view({"--offscreen", "--present-bits", "10"}).exit_code == 2);
  // `--terrain-far-ratio` takes what the wire's `terrain_far_ratio` takes (T78): 0, the setting's
  // own "no override", to 128. `--help` after it ends the parse, so a run reaches no device.
  CHECK(view({"--terrain-far-ratio", "0", "--help"}).exit_code == 0);
  CHECK(view({"--terrain-far-ratio", "128", "--help"}).exit_code == 0);
  CHECK(view({"--terrain-far-ratio", "129"}).exit_code == 2);
  CHECK(view({"--terrain-far-ratio", "-1"}).exit_code == 2);
  const Run help = view({"--help"});
  CHECK(help.exit_code == 0);
  CHECK(help.output.find("usage: engine-view") != std::string::npos);
}

// T103 (materials.md, "Where the hosts find it"; apps.md, "The summary's load block"): the
// summary's `load.materials` is the pack the load drew with. This child inherits the test main's
// switch, so with no flag it is none whatever `--ddc` says — where the checkout's own pack would
// otherwise be read — and `--materials` names one.
TEST_CASE("engine-view: the summary says which material pack the load used") {
  const test::TempDir tmp("engine_view_pack");
  REQUIRE(tmp.ok());
  const auto materials_of = [](const Run& run, std::string& out) {
    usize end = run.output.size();
    while (end > 0) {
      usize begin = run.output.find_last_of('\n', end - 1);
      begin = begin == std::string::npos ? 0 : begin + 1;
      JsonValue summary;
      if (begin < end && run.output[begin] == '{' &&
          parse_json(std::string_view(run.output).substr(begin, end - begin), summary).ok) {
        const JsonValue* load = summary.find("load");
        const JsonValue* materials = load != nullptr ? load->find("materials") : nullptr;
        if (materials == nullptr || !materials->is_string()) return false;
        out = std::string(materials->as_string());
        return true;
      }
      if (begin == 0) break;
      end = begin - 1;
    }
    return false;
  };
  const std::vector<std::string> base = {"--offscreen", "--width", "64",           "--height",
                                         "48",          "--grid",  "33",           "--frames",
                                         "1",           "--ddc",   tmp.file("ddc")};
  const Run unnamed = view(base);
  if (unnamed.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << unnamed.output);
    return;
  }
  REQUIRE_MESSAGE(unnamed.exit_code == 0, unnamed.output);
  std::string used = "unread";
  REQUIRE_MESSAGE(materials_of(unnamed, used), unnamed.output);
  CHECK(used.empty());
  std::vector<std::string> with_pack = base;
  with_pack.push_back("--materials");
  with_pack.push_back(tmp.file("pack"));
  const Run named = view(with_pack);
  REQUIRE_MESSAGE(named.exit_code == 0, named.output);
  REQUIRE_MESSAGE(materials_of(named, used), named.output);
  CHECK(used == tmp.file("pack"));
}

// T239 (AGENTS.md, "Test hygiene"): an engine-view a case starts with no `--ddc` keeps its pipeline
// cache under the root found above it, the checkout's `ddc/`, shared by every test process at once.
// The test main's switch (test_environment.h, `k_pipeline_cache_env`) keeps it off in every child;
// this holds it, with no root named and with one: the summary's `load.pipeline_cache` says none.
// **Unless the run names one directory for its suites** (T269, `k_test_pipeline_cache_env`): then
// the switch the main gives is that directory and this executable's name, and the child keeps its
// cache there and not under the root it was given, so its pipelines are the next suite's. Both
// values are held here as the test main makes them, so the case says the same in every run.
TEST_CASE("engine-view: a test's engine-view keeps no pipeline cache, with a root named or none") {
  const test::TempDir tmp("engine_view_no_pipeline_cache");
  REQUIRE(tmp.ok());
  const auto cache_of = [](const Run& run, bool& enabled, std::string& path) {
    usize end = run.output.size();
    while (end > 0) {
      usize begin = run.output.find_last_of('\n', end - 1);
      begin = begin == std::string::npos ? 0 : begin + 1;
      JsonValue summary;
      if (begin < end && run.output[begin] == '{' &&
          parse_json(std::string_view(run.output).substr(begin, end - begin), summary).ok) {
        const JsonValue* load = summary.find("load");
        const JsonValue* cache = load != nullptr ? load->find("pipeline_cache") : nullptr;
        const JsonValue* on = cache != nullptr ? cache->find("enabled") : nullptr;
        const JsonValue* file = cache != nullptr ? cache->find("path") : nullptr;
        if (file != nullptr && file->is_string()) path = file->as_string();
        return on != nullptr && on->get_bool(enabled);
      }
      if (begin == 0) break;
      end = begin - 1;
    }
    return false;
  };
  const std::vector<std::string> base = {"--offscreen", "--width", "64", "--height",
                                         "48",          "--grid",  "17", "--frames",
                                         "1",           "--audio", "off"};
  std::vector<std::string> rooted = base;
  rooted.push_back("--ddc");
  rooted.push_back(tmp.file("ddc"));
  {
    const test::ScopedEnv no_run(test::k_pipeline_cache_env,
                                 test::pipeline_cache_switch("", "engine_view_tests"));
    const std::vector<std::string>* const runs[] = {&base, &rooted};
    for (const std::vector<std::string>* args : runs) {
      const Run run = view(*args);
      if (run.exit_code == 3) {
        MESSAGE("engine-view unavailable here: " << run.output);
        return;
      }
      REQUIRE_MESSAGE(run.exit_code == 0, run.output);
      bool enabled = true;
      std::string path;
      REQUIRE_MESSAGE(cache_of(run, enabled, path), run.output);
      CHECK_MESSAGE(!enabled, "a test's engine-view kept a pipeline cache");
    }
  }
  const std::string runs_dir = test::pipeline_cache_switch(tmp.file("run"), "engine_view_tests");
  REQUIRE(runs_dir != "0");
  const test::ScopedEnv in_the_run(test::k_pipeline_cache_env, runs_dir);
  const Run run = view(rooted);
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  bool enabled = false;
  std::string path;
  REQUIRE_MESSAGE(cache_of(run, enabled, path), run.output);
  CHECK_MESSAGE(enabled, "a run's engine-view kept no pipeline cache");
  const std::string kept = std::filesystem::path(path).parent_path().generic_string();
  CHECK_MESSAGE(kept == runs_dir, "the cache " << path << " is not in the run's " << runs_dir);
  std::error_code ec;
  CHECK(std::filesystem::exists(std::filesystem::path(path), ec));  // written as it ended
  CHECK_FALSE(
      std::filesystem::exists(std::filesystem::path(tmp.file("ddc")) / "pipeline-cache", ec));
}

// R158 (apps.md, renderer.md "Sampling over time: the accumulation"): `--capture-channels motion`
// writes the motion pass's vectors beside the picture: two f32 a pixel, a picture of them, and a
// header that says the size and the picture's scale.
TEST_CASE("engine-view: --capture-channels motion writes the vectors beside the picture") {
  const test::TempDir tmp("engine_view_motion");
  REQUIRE(tmp.ok());
  const std::string capture = tmp.file("shot.png");
  const Run run =
      view({"--offscreen", "--width", "64", "--height", "48", "--grid", "33", "--frames", "3",
            "--ddc", tmp.file("ddc"), "--tunable", "renderer.reconstruction.inputs=true",
            "--capture-channels", "motion", "--capture", capture});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  CHECK(std::filesystem::exists(capture));
  CHECK(std::filesystem::exists(tmp.file("shot.motion.png")));
  const std::string bin = tmp.file("shot.motion.bin");
  REQUIRE(std::filesystem::exists(bin));
  CHECK(std::filesystem::file_size(bin) == u64{64} * 48 * 2 * sizeof(f32));
  std::string header;
  REQUIRE(io::read_file(tmp.file("shot.motion.json"), header) == io::Status::Ok);
  JsonValue parsed;
  REQUIRE_MESSAGE(parse_json(header, parsed).ok, header);
  u64 width = 0;
  u64 height = 0;
  REQUIRE(parsed.find("width") != nullptr);
  REQUIRE(parsed.find("height") != nullptr);
  CHECK((parsed.find("width")->get_u64(width) && width == 64));
  CHECK((parsed.find("height")->get_u64(height) && height == 48));
}

TEST_CASE("engine-view: renders frames and captures the last one") {
  const test::TempDir tmp("engine_view");
  const std::string capture = tmp.file("view.png");
  const Run run = view({"--width", "320", "--height", "200", "--frames", "6", "--grid", "33",
                        "--no-vsync", "--capture", capture});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  // The last line of output is the JSON summary; warnings may precede it on stderr.
  const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
  const std::string last = run.output.substr(line_start == std::string::npos ? 0 : line_start + 1);
  JsonValue summary;
  REQUIRE_MESSAGE(parse_json(last, summary).ok, last);
  auto number = [&](const char* key) {
    u64 v = 0;
    const JsonValue* value = summary.find(key);
    return value != nullptr && value->get_u64(v) ? v : ~u64{0};
  };
  CHECK(number("frames") == 6);
  CHECK(number("triangles") == 32 * 32 * 2);
  REQUIRE(summary.find("captured") != nullptr);
  CHECK(summary.find("captured")->as_bool());
  // What the picture was quantized into (renderer.md, "The output encode"): `--present-bits auto`
  // takes 10 bits where the surface offers them, in the sRGB non-linear colour space, dithered.
  const JsonValue* output = summary.find("output");
  REQUIRE(output != nullptr);
  const auto text = [&](const char* key) {
    const JsonValue* value = output->find(key);
    return value != nullptr && value->is_string() ? std::string(value->as_string()) : std::string();
  };
  u64 bits = 0;
  REQUIRE(output->find("bits") != nullptr);
  REQUIRE(output->find("bits")->get_u64(bits));
  const bool offered =
      output->find("ten_bit_offered") != nullptr && output->find("ten_bit_offered")->as_bool();
  MESSAGE("the window presented " << text("format") << ", " << bits
                                  << " bits; 10 bits offered: " << offered);
  CHECK(bits == (offered ? 10u : 8u));
  CHECK((!offered || text("format") == "A2B10G10R10Unorm" || text("format") == "A2R10G10B10Unorm"));
  CHECK(text("color_space") == "srgb_nonlinear");
  CHECK(text("requested_bits") == "auto");
  REQUIRE(output->find("dither") != nullptr);
  CHECK(output->find("dither")->as_bool());
  // The capture was read back at the window's own depth before the PNG's 8 bits.
  u64 levels = 0;
  REQUIRE(output->find("capture_levels") != nullptr);
  REQUIRE(output->find("capture_levels")->get_u64(levels));
  CHECK(levels > 1);
  CHECK(levels <= (bits == 10 ? 1024u : 256u));

  REQUIRE(std::filesystem::exists(capture));
  unsigned char head[24] = {};
  {
    std::ifstream f(capture, std::ios::binary);
    REQUIRE(f.is_open());
    f.read(reinterpret_cast<char*>(head), sizeof(head));
    REQUIRE(f.gcount() == static_cast<std::streamsize>(sizeof(head)));
  }
  CHECK(head[0] == 0x89);
  CHECK(head[1] == 'P');
  CHECK(head[2] == 'N');
  CHECK(head[3] == 'G');
  const u32 width = (u32{head[16]} << 24) | (u32{head[17]} << 16) | (u32{head[18]} << 8) | head[19];
  const u32 height =
      (u32{head[20]} << 24) | (u32{head[21]} << 16) | (u32{head[22]} << 8) | head[23];
  CHECK(width >= 320);  // high-DPI scaling can only enlarge the pixel size
  CHECK(height >= 200);
}

// The flythrough harness end to end (docs/plan/09-testing-profiling.md §9.4): a scene file with a
// terrain, a camera path over it, and `--benchmark` with every pass it has — the timed repeats,
// the census, the occlusion check and the marker captures — writing one record per frame and
// repeat, then the summary. Offscreen, so it runs on a machine with a GPU and no display.
TEST_CASE("engine-view: --benchmark flies a camera path and writes a frame per line") {
  const test::TempDir tmp("engine_view_flythrough");
  const std::string scene = tmp.file("scene.json");
  const std::string path = tmp.file("path.json");
  const std::string jsonl = tmp.file("run.jsonl");
  const std::string markers = tmp.file("markers");
  {
    std::ofstream out(scene);
    out << R"({"format":"engine.scene.v1","name":"dunes","terrain":{"size":33,"extent":40,)"
        << R"("seed":5,"ridges":[{"from":[-30,0],"to":[30,0],"height":8,"width":8}]}})";
  }
  {
    std::ofstream out(path);
    out << R"({"format":"engine.camera-path.v1","name":"rise","fps":10,"keys":[)"
        << R"({"time":0,"position":[0,2,30],"ground":true,"target":[0,0,-20]},)"
        << R"({"time":0.5,"position":[0,20,10],"target":[0,0,-20]}],)"
        << R"("markers":[{"frame":0,"name":"low"},{"frame":5,"name":"high"}]})";
  }
  // What it refuses, before it opens anything.
  CHECK(view({"--benchmark", jsonl}).exit_code == 2);  // no path to fly
  CHECK(view({"--census"}).exit_code == 2);            // nothing to take a census of
  CHECK(view({"--repeat", "0"}).exit_code == 2);

  const Run run = view({"--scene",
                        scene,
                        "--camera-path",
                        path,
                        "--benchmark",
                        jsonl,
                        "--repeat",
                        "2",
                        "--warmup",
                        "3",
                        "--warmup-seconds",
                        "0",
                        "--census-pixels",
                        "--verify-occlusion",
                        "--marker-captures",
                        markers,
                        "--width",
                        "160",
                        "--height",
                        "90",
                        "--shadows",
                        "off",
                        "--ddc",
                        tmp.file("ddc")});
  if (run.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << run.output);
    return;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, run.output);
  std::ifstream in(jsonl);
  REQUIRE(in.is_open());
  std::vector<JsonValue> lines;
  for (std::string line; std::getline(in, line);) {
    JsonValue value;
    REQUIRE_MESSAGE(parse_json(line, value).ok, line);
    lines.push_back(std::move(value));
  }
  // Six frames (half a second at 10 fps, both ends) times two repeats, then the summary.
  REQUIRE(lines.size() == 13);
  auto number_of = [](const JsonValue& object, const char* key) {
    u64 v = 0;
    const JsonValue* value = object.find(key);
    return value != nullptr && value->get_u64(v) ? v : ~u64{0};
  };
  for (usize i = 0; i + 1 < lines.size(); ++i) {
    const JsonValue& record = lines[i];
    CHECK(number_of(record, "frame") < 6);
    CHECK(number_of(record, "repeat") < 2);
    REQUIRE(view_test::is_number(record.find("visible_pairs")));
    CHECK(number_of(record, "visible_pairs") > 0);
    REQUIRE(record.find("gpu_ms") != nullptr);
    REQUIRE(record.find("levels") != nullptr);
    CHECK(record.find("levels")->size() > 0);  // the census reached every record
    REQUIRE(record.find("pixels") != nullptr);
    CHECK(record.find("pixels")->size() == 1);  // one mesh: the terrain
  }
  const JsonValue& summary = lines.back();
  const JsonValue* format = summary.find("format");
  REQUIRE(format != nullptr);
  CHECK(format->as_string() == "engine.flythrough.v1");
  CHECK(number_of(summary, "frames") == 6);
  CHECK(number_of(summary, "repeats") == 2);
  // T257: one wall-clock window per repeat, what tools/lib/BoardPower.psm1 reduces the watts over.
  const JsonValue* measured = summary.find("measured");
  REQUIRE(measured != nullptr);
  REQUIRE(measured->size() == 2);
  for (usize r = 0; r < 2; ++r) {
    const JsonValue& window = (*measured)[r];
    CHECK(number_of(window, "repeat") == r);
    REQUIRE(view_test::is_number(window.find("start_unix_ms")));
    REQUIRE(view_test::is_number(window.find("end_unix_ms")));
    CHECK(number_of(window, "start_unix_ms") > 1'700'000'000'000ull);
    CHECK(number_of(window, "start_unix_ms") <= number_of(window, "end_unix_ms"));
  }
  CHECK(number_of(summary, "census_mismatched_frames") == 0);
  const JsonValue* deterministic = summary.find("deterministic");
  REQUIRE(deterministic != nullptr);
  CHECK(deterministic->as_bool());
  const JsonValue* check = summary.find("occlusion_check");
  REQUIRE(check != nullptr);
  CHECK(number_of(*check, "frames") == 6);
  CHECK(number_of(*check, "frames_differing") == 0);
  CHECK(number_of(*check, "frames_culled_visible") == 0);
  // An offscreen run's target is the renderer's own 8-bit one, dithered, and no window's.
  const JsonValue* output = summary.find("output");
  REQUIRE(output != nullptr);
  CHECK(output->find("format")->as_string() == "R8G8B8A8Unorm");
  CHECK(number_of(*output, "bits") == 8);
  CHECK(output->find("dither")->as_bool());
  CHECK(output->find("requested_bits")->as_string().empty());
  const JsonValue* meshes = summary.find("meshes");
  REQUIRE(meshes != nullptr);
  REQUIRE(meshes->size() == 1);
  CHECK((*meshes)[0].find("source")->as_string() == "terrain");
  CHECK(std::filesystem::exists(markers + "/00000-low.png"));
  CHECK(std::filesystem::exists(markers + "/00005-high.png"));
  // The last line on stdout is the same summary.
  const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
  JsonValue printed;
  REQUIRE(
      parse_json(run.output.substr(line_start == std::string::npos ? 0 : line_start + 1), printed)
          .ok);
  CHECK(number_of(printed, "frames") == 6);
}

// **The coverage census is nothing when off** (R417; renderer/coverage_census.h): the same small
// flight with `--census` twice, the tunable off and on. Off, the summary carries no `coverage`
// block (absent or null); on, the block counts every census frame, and the timed pass's visible
// pairs are the same in both, since the census reads after the timed pass and never inside it.
// The `reach` block (W430; renderer/reach_census.h) under its own tunable is held to the same, and
// a third flight with that tunable alone shows that neither block comes with the other's. The
// fourth is the third with traced shadows, where the census traces its own rays
// (path_trace_reach.slang): a device that cannot trace them leaves it out and says so.
TEST_CASE("engine-view: the census's coverage and reach blocks are there with their tunables") {
  const test::TempDir tmp("engine_view_coverage");
  const std::string scene = tmp.file("scene.json");
  const std::string path = tmp.file("path.json");
  {
    std::ofstream out(scene);
    out << R"({"format":"engine.scene.v1","name":"dunes","terrain":{"size":33,"extent":40,)"
        << R"("seed":5,"ridges":[{"from":[-30,0],"to":[30,0],"height":8,"width":8}]}})";
  }
  {
    std::ofstream out(path);
    out << R"({"format":"engine.camera-path.v1","name":"rise","fps":10,"keys":[)"
        << R"({"time":0,"position":[0,2,30],"ground":true,"target":[0,0,-20]},)"
        << R"({"time":0.5,"position":[0,20,10],"target":[0,0,-20]}]})";
  }
  const auto summary_of = [](const std::string& jsonl, JsonValue& out) {
    std::ifstream in(jsonl);
    std::string last;
    for (std::string line; std::getline(in, line);)
      if (!line.empty()) last = line;
    return !last.empty() && parse_json(last, out).ok;
  };
  const auto number_of = [](const JsonValue& object, const char* key) {
    u64 v = 0;
    const JsonValue* value = object.find(key);
    return value != nullptr && value->get_u64(v) ? v : ~u64{0};
  };
  // The walk's clusters of one class in a `reach` block. Each step is required, since `number_of`
  // answers a missing key with a number above every bound.
  const auto walk_clusters_of = [&number_of](const JsonValue& block, const char* reach_class) {
    const JsonValue* walk = block.find("walk");
    REQUIRE(walk != nullptr);
    const JsonValue* of_class = walk->find(reach_class);
    REQUIRE(of_class != nullptr);
    REQUIRE_FALSE(of_class->is_null());
    const JsonValue* clusters = of_class->find("clusters");
    REQUIRE(clusters != nullptr);
    REQUIRE(clusters->find("count") != nullptr);
    return number_of(*clusters, "count");
  };
  // Both off, both on, the reach census alone, and the reach census alone with traced shadows.
  constexpr u32 k_flights = 4;
  constexpr u32 k_traced = 3;
  JsonValue summaries[k_flights];
  bool traced = true;
  for (u32 on = 0; on < k_flights; ++on) {
    CAPTURE(on);
    const std::string jsonl = tmp.file("run" + std::to_string(on) + ".jsonl");
    const std::string tunable =
        on == 1 ? "renderer.rt.census_coverage=true" : "renderer.rt.census_coverage=false";
    const std::string reach =
        on != 0 ? "renderer.rt.census_reach=true" : "renderer.rt.census_reach=false";
    const Run run = view({"--scene",
                          scene,
                          "--camera-path",
                          path,
                          "--benchmark",
                          jsonl,
                          "--warmup",
                          "2",
                          "--warmup-seconds",
                          "0",
                          "--census",
                          "--tunable",
                          tunable,
                          "--tunable",
                          reach,
                          "--width",
                          "160",
                          "--height",
                          "90",
                          "--shadows",
                          on == k_traced ? "rt" : "off",
                          "--ddc",
                          tmp.file("ddc")});
    if (run.exit_code == 3 && on == k_traced) {
      // Three flights have drawn on this device, so all it can lack here is what shadow rays need.
      const bool no_rays = run.output.find("cannot trace rays") != std::string::npos ||
                           run.output.find("ray queries") != std::string::npos;
      REQUIRE_MESSAGE(no_rays, run.output);
      MESSAGE("the traced flight is unavailable here: " << run.output);
      traced = false;
      break;
    }
    if (run.exit_code == 3) {
      MESSAGE("engine-view unavailable here: " << run.output);
      return;
    }
    REQUIRE_MESSAGE(run.exit_code == 0, run.output);
    REQUIRE(summary_of(jsonl, summaries[on]));
    CHECK(number_of(summaries[on], "census_mismatched_frames") == 0);
  }
  const JsonValue* off = summaries[0].find("coverage");
  const bool off_absent = off == nullptr || off->is_null();
  CHECK(off_absent);
  const JsonValue* on = summaries[1].find("coverage");
  REQUIRE(on != nullptr);
  REQUIRE_FALSE(on->is_null());
  CHECK(number_of(*on, "frames") == 6);  // half a second at 10 fps, both ends
  CHECK(number_of(*on, "pixels") == 6u * 160u * 90u);
  REQUIRE(view_test::is_number(on->find("pixels_covered")));  // a missing key reads as ~0 (T503)
  CHECK(number_of(*on, "pixels_covered") > 0);
  CHECK(number_of(*on, "pixels_covered") <= number_of(*on, "pixels"));
  const JsonValue* reach_off = summaries[0].find("reach");
  const bool reach_absent = reach_off == nullptr || reach_off->is_null();
  CHECK(reach_absent);
  const JsonValue* reach_on = summaries[1].find("reach");
  REQUIRE(reach_on != nullptr);
  REQUIRE_FALSE(reach_on->is_null());
  REQUIRE(walk_clusters_of(*reach_on, "drawn") > 0);  // the premise: the flight drew something
  CHECK(number_of(*reach_on, "frames") == 6);
  CHECK(number_of(*reach_on, "frames_with_rays") == 0);  // no shadows, so no structures to trace
  // Each block answers to its own tunable: with the reach census alone there is no `coverage`.
  const JsonValue* coverage_alone = summaries[2].find("coverage");
  const bool coverage_absent = coverage_alone == nullptr || coverage_alone->is_null();
  CHECK(coverage_absent);
  const JsonValue* reach_alone = summaries[2].find("reach");
  REQUIRE(reach_alone != nullptr);
  REQUIRE_FALSE(reach_alone->is_null());
  REQUIRE(walk_clusters_of(*reach_alone, "drawn") > 0);
  CHECK(number_of(*reach_alone, "frames") == 6);
  // With traced shadows the census's own rays ran in every frame, and hit something.
  if (traced) {
    const JsonValue* reach_traced = summaries[k_traced].find("reach");
    REQUIRE(reach_traced != nullptr);
    REQUIRE_FALSE(reach_traced->is_null());
    REQUIRE(walk_clusters_of(*reach_traced, "drawn") > 0);
    REQUIRE(number_of(*reach_traced, "frames") == 6);
    REQUIRE(number_of(*reach_traced, "frames_with_rays") == 6);
    REQUIRE(walk_clusters_of(*reach_traced, "hit") > 0);
  }
  // The timed pass is the same flight either way.
  const JsonValue* pairs_off = summaries[0].find("visible_pairs");
  const JsonValue* pairs_on = summaries[1].find("visible_pairs");
  REQUIRE(pairs_off != nullptr);
  REQUIRE(pairs_on != nullptr);
  const JsonValue* median_off = pairs_off->find("median");
  const JsonValue* median_on = pairs_on->find("median");
  REQUIRE(median_off != nullptr);
  REQUIRE(median_on != nullptr);
  f64 a = -1.0;
  f64 b = -2.0;
  CHECK(median_off->get_f64(a));
  CHECK(median_on->get_f64(b));
  CHECK(a == b);
}

// `--deform identity` fills the per-frame vertex pool with the rest pose, so the picture and the
// cut must be exactly what the rigid run produced — the flag is wired up when nothing changes
// except the pool appearing and the pass running (experiment E25, docs/subsystems/gfx.md).
TEST_CASE("engine-view: --deform fills the vertex pool without changing the cut") {
  // No occlusion culling: its Hi-Z comes from the rasterized depth, and a deformed instance's
  // depth differs from a rigid one's in the last bit (the pool stores what the rasterizer would
  // have recomputed), which could flip a marginal cluster and make this comparison flaky.
  auto run_mode = [](const char* mode) {
    return view({"--width", "320", "--height", "200", "--frames", "8", "--grid", "65", "--orbit",
                 "22", "--no-vsync", "--no-occlusion", "--shadows", "off", "--deform", mode});
  };
  const Run rigid = run_mode("none");
  if (rigid.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << rigid.output);
    return;
  }
  const Run identity = run_mode("identity");
  REQUIRE_MESSAGE(rigid.exit_code == 0, rigid.output);
  REQUIRE_MESSAGE(identity.exit_code == 0, identity.output);
  auto summary_of = [](const Run& run) {
    const usize line_start = run.output.find_last_of('\n', run.output.size() - 2);
    const std::string last =
        run.output.substr(line_start == std::string::npos ? 0 : line_start + 1);
    JsonValue value;
    REQUIRE_MESSAGE(parse_json(last, value).ok, last);
    return value;
  };
  const JsonValue rigid_summary = summary_of(rigid);
  const JsonValue identity_summary = summary_of(identity);
  auto number = [](const JsonValue& summary, const char* key) {
    u64 v = 0;
    const JsonValue* value = summary.find(key);
    return value != nullptr && value->get_u64(v) ? v : ~u64{0};
  };
  REQUIRE(rigid_summary.find("deform") != nullptr);
  CHECK(rigid_summary.find("deform")->as_string() == "none");
  CHECK(identity_summary.find("deform")->as_string() == "identity");
  CHECK(number(rigid_summary, "deform_pool_bytes") == 0);
  REQUIRE(view_test::is_number(identity_summary.find("deform_pool_bytes")));
  REQUIRE(view_test::is_number(identity_summary.find("visible_pairs_last")));
  CHECK(number(identity_summary, "deform_pool_bytes") > 0);
  // The same camera and the same threshold select the same clusters whether they deform or not.
  CHECK(number(identity_summary, "visible_pairs_last") ==
        number(rigid_summary, "visible_pairs_last"));
  CHECK(number(identity_summary, "visible_pairs_last") > 0);
}

// R239 (the Toronto proof of concept's G-T25; renderer.md, "A lamp that throws its light one
// way", and "Exposure"): the command line rules over the scene file. `--no-lights` puts out a
// scene file's lamp as well as the stand-in's two lights, so the scene with its lamp under the
// flag draws the bytes of the same scene with none; and `--exposure-ev100` holds the exposure of a
// sky that says `Fixed` at the flag's value, which the summary's `sun.sky.ev100` reports.
// R256 (the forest session's need): each half of `--no-lights` alone, by the lamp case's method
// above. `--no-scene-lights` puts out the scene's lamp and keeps the stand-in's two, so the lamp's
// scene under it draws the bytes of the same ground with no lamp; `--no-stand-in-lights` keeps the
// lamp, so it draws what `--no-lights` does only on a scene with no light of its own.
TEST_CASE("engine-view: --no-stand-in-lights and --no-scene-lights each put out one half") {
  const test::TempDir tmp("engine_view_light_halves");
  REQUIRE(tmp.ok());
  const std::string terrain = R"("terrain":{"size":33,"extent":16,"seed":3})";
  const std::string lit = tmp.file("lit.json");
  const std::string bare = tmp.file("bare.json");
  REQUIRE(io::write_file(lit, R"({"format":"engine.scene.v1","name":"lit",)" + terrain +
                                  R"(,"lamps":[{"name":"l","position":[0,1,0],"ground":true,)"
                                  R"("intensity":40,"reach_m":30}]})") == io::Status::Ok);
  REQUIRE(io::write_file(bare, R"({"format":"engine.scene.v1","name":"bare",)" + terrain + "}") ==
          io::Status::Ok);
  const auto shot = [&](const std::string& scene, const std::string& png, const char* flag) {
    std::vector<std::string> args = {
        "--scene",     scene,   "--offscreen",   "--width", "96",
        "--height",    "64",    "--frames",      "2",       "--capture",
        tmp.file(png), "--ddc", tmp.file("ddc"), "--audio", "off"};
    if (flag != nullptr) args.push_back(flag);
    const Run run = view(args);
    std::string bytes;
    if (run.exit_code == 0) REQUIRE(io::read_file(tmp.file(png), bytes) == io::Status::Ok);
    return std::make_pair(run, bytes);
  };
  const auto [first, lit_scene_off] = shot(lit, "lit-scene-off.png", "--no-scene-lights");
  if (first.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << first.output);
    return;
  }
  REQUIRE_MESSAGE(first.exit_code == 0, first.output);
  const auto [r1, bare_plain] = shot(bare, "bare.png", nullptr);
  const auto [r2, lit_plain] = shot(lit, "lit.png", nullptr);
  const auto [r3, lit_stand_in_off] = shot(lit, "lit-stand-in-off.png", "--no-stand-in-lights");
  const auto [r4, lit_all_off] = shot(lit, "lit-all-off.png", "--no-lights");
  const auto [r5, bare_stand_in_off] = shot(bare, "bare-stand-in-off.png", "--no-stand-in-lights");
  const auto [r6, bare_all_off] = shot(bare, "bare-all-off.png", "--no-lights");
  for (const Run* run : {&r1, &r2, &r3, &r4, &r5, &r6})
    REQUIRE_MESSAGE(run->exit_code == 0, run->output);
  CHECK(lit_scene_off == bare_plain);        // the lamp out, the stand-in's two lit
  CHECK(lit_plain != lit_scene_off);         // and the lamp is what the flag put out
  CHECK(lit_stand_in_off != lit_all_off);    // the lamp still lit under the stand-in's half
  CHECK(lit_stand_in_off != lit_plain);      // and the stand-in's two out
  CHECK(bare_stand_in_off == bare_all_off);  // with no light of its own, the same as both
}
TEST_CASE("engine-view: --no-lights and --exposure-ev100 rule over the scene file") {
  const test::TempDir tmp("engine_view_scene_switches");
  REQUIRE(tmp.ok());
  const std::string terrain = R"("terrain":{"size":33,"extent":16,"seed":3})";
  const std::string lit = tmp.file("lit.json");
  const std::string bare = tmp.file("bare.json");
  REQUIRE(io::write_file(lit, R"({"format":"engine.scene.v1","name":"lit",)" + terrain +
                                  R"(,"lamps":[{"name":"l","position":[0,1,0],"ground":true,)"
                                  R"("intensity":40,"reach_m":30}]})") == io::Status::Ok);
  REQUIRE(io::write_file(bare, R"({"format":"engine.scene.v1","name":"bare",)" + terrain + "}") ==
          io::Status::Ok);
  const auto shot = [&](const std::string& scene, const std::string& png, bool no_lights,
                        std::vector<std::string> more = {}) {
    std::vector<std::string> args = {
        "--scene",     scene,   "--offscreen",   "--width", "96",
        "--height",    "64",    "--frames",      "2",       "--capture",
        tmp.file(png), "--ddc", tmp.file("ddc"), "--audio", "off"};
    if (no_lights) args.push_back("--no-lights");
    for (std::string& m : more)
      args.push_back(std::move(m));
    return view(args);
  };
  const Run a = shot(lit, "lit-off.png", true);
  if (a.exit_code == 3) {
    MESSAGE("engine-view unavailable here: " << a.output);
    return;
  }
  REQUIRE_MESSAGE(a.exit_code == 0, a.output);
  const Run b = shot(bare, "bare-off.png", true);
  REQUIRE_MESSAGE(b.exit_code == 0, b.output);
  const Run c = shot(lit, "lit-on.png", false);
  REQUIRE_MESSAGE(c.exit_code == 0, c.output);
  std::string lit_off, bare_off, lit_on;
  REQUIRE(io::read_file(tmp.file("lit-off.png"), lit_off) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("bare-off.png"), bare_off) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("lit-on.png"), lit_on) == io::Status::Ok);
  CHECK(lit_off == bare_off);  // the lamp is out under the flag
  CHECK(lit_on != lit_off);    // and lit without it

  // A sky fixed at 15; the flag's 13 is what the frame is drawn at.
  const std::string sky = tmp.file("sky.json");
  REQUIRE(io::write_file(sky, R"({"format":"engine.scene.v1","name":"sky",)" + terrain +
                                  R"(,"sky":{"exposure":"Fixed","exposure_ev100":15}})") ==
          io::Status::Ok);
  const auto ev100_of = [](const Run& run) {
    usize end = run.output.size();
    while (end > 0) {
      usize begin = run.output.find_last_of('\n', end - 1);
      begin = begin == std::string::npos ? 0 : begin + 1;
      JsonValue summary;
      if (begin < end && run.output[begin] == '{' &&
          parse_json(std::string_view(run.output).substr(begin, end - begin), summary).ok) {
        const JsonValue* sun = summary.find("sun");
        const JsonValue* block = sun != nullptr ? sun->find("sky") : nullptr;
        const JsonValue* ev = block != nullptr ? block->find("ev100") : nullptr;
        f64 out = -100.0;
        return ev != nullptr && ev->get_f64(out) ? out : -100.0;
      }
      if (begin == 0) break;
      end = begin - 1;
    }
    return -100.0;
  };
  // With no sky the flag changes nothing, and says so once at start-up. Before the sky's legs: a
  // build with no sky provider (the minimal one) still owes this.
  const std::string warning = "this scene has no sky, so they change nothing";
  const Run no_sky = shot(bare, "bare-ev.png", true, {"--exposure-ev100", "5"});
  REQUIRE_MESSAGE(no_sky.exit_code == 0, no_sky.output);
  const usize said = no_sky.output.find(warning);
  CHECK(said != std::string::npos);
  CHECK(no_sky.output.find(warning, said + 1) == std::string::npos);
  std::string bare_ev;
  REQUIRE(io::read_file(tmp.file("bare-ev.png"), bare_ev) == io::Status::Ok);
  CHECK(bare_ev == bare_off);

  // At noon: a frame at the sky's own hour may be a night, black at either exposure.
  const Run scene_ev = shot(sky, "sky-15.png", false, {"--time-of-day", "12"});
  if (scene_ev.exit_code != 0 &&
      scene_ev.output.find("which this build does not have") != std::string::npos) {
    MESSAGE("no sky provider in this build: the exposure's legs are not flown");
    return;
  }
  REQUIRE_MESSAGE(scene_ev.exit_code == 0, scene_ev.output);
  const Run run_ev =
      shot(sky, "sky-13.png", false, {"--time-of-day", "12", "--exposure-ev100", "13"});
  REQUIRE_MESSAGE(run_ev.exit_code == 0, run_ev.output);
  MESSAGE("EV100: the scene's " << ev100_of(scene_ev) << ", with --exposure-ev100 13 "
                                << ev100_of(run_ev));
  CHECK(ev100_of(scene_ev) == 15.0);
  CHECK(ev100_of(run_ev) == 13.0);
  std::string at15, at13;
  REQUIRE(io::read_file(tmp.file("sky-15.png"), at15) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("sky-13.png"), at13) == io::Status::Ok);
  CHECK(at15 != at13);

  // The Toronto report as it was made (G-T25): a night, a lit lamp, a sky fixed at 7 and the run's
  // 5. The summary says 5, and the lamp-lit picture is not the scene's (the renderer's sky case
  // "rules at night over a lamp-lit ground" holds the two stops on the ground's light).
  const std::string night = tmp.file("night.json");
  REQUIRE(io::write_file(night, R"({"format":"engine.scene.v1","name":"night",)" + terrain +
                                    R"(,"lamps":[{"name":"l","position":[0,6,0],"ground":true,)"
                                    R"("intensity":3000,"reach_m":30}],)"
                                    R"("sky":{"exposure":"Fixed","exposure_ev100":7}})") ==
          io::Status::Ok);
  const Run night_scene = shot(night, "night-7.png", false, {"--time-of-day", "0.5"});
  REQUIRE_MESSAGE(night_scene.exit_code == 0, night_scene.output);
  const Run night_run =
      shot(night, "night-5.png", false, {"--time-of-day", "0.5", "--exposure-ev100", "5"});
  REQUIRE_MESSAGE(night_run.exit_code == 0, night_run.output);
  CHECK(ev100_of(night_scene) == 7.0);
  CHECK(ev100_of(night_run) == 5.0);
  std::string at7, at5;
  REQUIRE(io::read_file(tmp.file("night-7.png"), at7) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("night-5.png"), at5) == io::Status::Ok);
  CHECK(at7 != at5);
  // A scene with a sky is never told so.
  CHECK(night_scene.output.find(warning) == std::string::npos);
}
