// The frame loop allocates nothing in steady state, on the repository's three path scenes
// (AGENTS.md, "No allocations in the frame loop in steady state"; plan 11 §11.2; docs/subsystems/
// renderer.md, "The frame loop allocates nothing"). engine-view flies each scene's committed camera
// path offscreen with `--benchmark`, and every frame's record says what the frame loop allocated on
// the frame's thread — engine allocations (`mem::allocations_on_thread`) and device buffers
// (`gfx::buffers_created_on_thread`) over the host's turn, `begin_frame` and `submit_frame`, less
// what the host records for the benchmark (`renderer::FlightBookkeeping`).
//
// **Steady state is the second flight over the path.** The path is flown twice (`--repeat 2`), each
// time after `k_warmup` frames at its first camera, and a streamed world starts over at each. The
// first flight is the warm-up: the lists that grow with what a frame holds — the world's tile
// ring and its tiers, the terrain's staging records — reach the most the path needs in it, a
// growth at a time, and on the endless desert that is a few dozen allocations over its first
// frames (2026-10-07). **The second flight allocates nothing**, which is the rule: an allocation
// made every frame, or by a list that keeps growing, shows in it as it does in the first.
//
// **The scenes are the committed ones made small enough for a debug build**: the overlook's and the
// erg's ground at 257 samples over their own extents, the endless desert's world in three rings
// and two far levels, each path resampled to `k_frames` frames so the whole of it is flown in
// coarse steps (which moves more tiles a frame than the path's own 60 fps would), at 160x96, into a
// derived-data cache in the test's scratch directory. What they keep is what allocates: the
// overlook's meshes, palms and terrain with occlusion culling, the erg's rings round a walker, the
// endless desert's tiles and far squares made and let go, with the shadows each scene draws by
// default. The full-size flights are the frame budgets' (tools/frame-budget.ps1), whose summaries
// carry the same `frame_loop` block.
//
// **They are a CTest test of their own**, `engine_view.frame_loop`
// (apps/engine_view/CMakeLists.txt): the three flights take about 220 s in `msvc-debug` and 60 s in
// `msvc-release`, which inside `engine_view` would double its run and bring it near its timeout. So
// they are marked `doctest::skip()`, which the `engine_view` run honours, and
// `engine_view.frame_loop` runs the same executable with `--no-skip` and these cases alone. Two
// flights are such tests of their own, each its one case: `engine_view.frame_transfer` (R227) and,
// under a texture ceiling, `engine_view.frame_loop_ceiling` (W169).
#include "view_process.h"

#include <core/json/json.h>
#include <foundation/image/decode.h>
#include <foundation/image/png.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstring>
#include <filesystem>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace engine;

// Everything below is for the cases at the end, and every one of them is behind
// ENGINE_VIEW_TESTS_DUNES: with the dunes off this file has no cases, and Clang would otherwise
// refuse the helpers as unused functions (-Werror), as linux-clang-minimal did on 2026-10-08.
#if ENGINE_VIEW_TESTS_DUNES
namespace {

constexpr u32 k_frames = 96;
constexpr u32 k_warmup = 12;
constexpr u32 k_repeats = 2;

struct Run {
  i32 exit_code = -1;
  std::string output;
};

Run view(const std::vector<std::string>& args) {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  Run run;
  run.exit_code = view_test::run_program(exe, args, run.output);
  return run;
}

std::string committed_dir(const char* scene) {
  const std::string relative = std::string("content/test-scenes/") + scene;
  return test::data_path(std::string(ENGINE_SOURCE_DIR "/") + relative, relative);
}

bool read_json(const std::string& file, JsonValue& out) {
  std::string text;
  if (io::read_file(file, text) != io::Status::Ok) return false;
  return parse_json(text, out).ok;
}

std::string forward_slashes(std::string s) {
  for (char& c : s)
    if (c == '\\') c = '/';
  return s;
}

u64 number(const JsonValue& object, const char* key) {
  const JsonValue* value = object.find(key);
  u64 v = 0;
  return value != nullptr && value->get_u64(v) ? v : ~u64{0};
}

// What one flight's records said, frame by frame.
struct Flown {
  bool ran = false;
  u64 allocations = 0;
  u64 buffers = 0;
  u32 records = 0;
  // The first flight's, the warm-up: reported, not asserted.
  u64 first_allocations = 0;
  u64 first_buffers = 0;
  std::string first;             // the first frames that allocated, for the message
  std::string allocation_sites;  // debug child output, printed only when zero is violated
  std::string provider;          // the last record's `reconstruction.provider`
  // R289: the second flight's records whose `gpu_frame` carries `zones_ns`, and what building that
  // flight's records allocated (the summary's `measured[].record_allocations`; ~0 when absent).
  u32 zone_records = 0;
  u32 transfer_records = 0;  // R227: the same of `gpu_frame.transfer`
  // The zones' names over the flights, each once, in the order they were first timed.
  std::vector<std::string> zone_names;
  u64 record_allocations = ~u64{0};
  JsonValue summary;
};

// Flies `scene` along `path` and reads the `.jsonl` back. False (and a MESSAGE) when this machine
// cannot draw it, which is a skip and not a failure.
Flown fly(const test::TempDir& tmp, const std::string& name, const std::string& scene,
          const std::string& path, const std::vector<std::string>& extra, u32 frames = k_frames) {
  Flown out;
  const std::string jsonl = tmp.file(name + ".jsonl");
  std::vector<std::string> args = {"--scene",
                                   scene,
                                   "--camera-path",
                                   path,
                                   "--offscreen",
                                   "--benchmark",
                                   jsonl,
                                   "--frames",
                                   std::to_string(frames),
                                   "--repeat",
                                   std::to_string(k_repeats),
                                   "--warmup",
                                   std::to_string(k_warmup),
                                   "--warmup-seconds",
                                   "0",
                                   "--width",
                                   "160",
                                   "--height",
                                   "96",
                                   "--ddc",
                                   tmp.file("ddc")};
  args.insert(args.end(), extra.begin(), extra.end());
  const Run run = view(args);
  if (run.exit_code == 3) {
    MESSAGE(name << ": engine-view cannot draw it here: " << run.output);
    return out;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, name << ": " << run.output);
  std::string text;
  REQUIRE(io::read_file(jsonl, text) == io::Status::Ok);
  std::istringstream lines(text);
  u32 listed = 0;
  for (std::string line; std::getline(lines, line);) {
    if (line.empty()) continue;
    JsonValue value;
    REQUIRE_MESSAGE(parse_json(line, value).ok, line);
    if (value.find("format") != nullptr) {
      out.summary = std::move(value);
      continue;
    }
    ++out.records;
    if (const JsonValue* rec = value.find("reconstruction"); rec != nullptr) {
      if (const JsonValue* provider = rec->find("provider"); provider != nullptr)
        out.provider = provider->as_string();
    }
    const JsonValue* gpu = value.find("gpu_frame");
    const JsonValue* zones = gpu != nullptr && gpu->is_object() ? gpu->find("zones_ns") : nullptr;
    if (zones != nullptr && zones->is_object() && number(value, "repeat") == k_repeats - 1)
      ++out.zone_records;
    const JsonValue* moved = gpu != nullptr && gpu->is_object() ? gpu->find("transfer") : nullptr;
    if (moved != nullptr && moved->is_object() && number(value, "repeat") == k_repeats - 1)
      ++out.transfer_records;
    // A name is written once a file, in the record of the frame that first timed it (`added`).
    const JsonValue* added =
        zones != nullptr && zones->is_object() ? zones->find("added") : nullptr;
    for (usize n = 0; added != nullptr && n < added->size(); ++n)
      out.zone_names.emplace_back((*added)[n].as_string());
    const u64 a = number(value, "allocations");
    const u64 b = number(value, "buffers");
    REQUIRE_MESSAGE(a != ~u64{0}, "a record without `allocations`: " << line.substr(0, 200));
    REQUIRE(b != ~u64{0});
    if (number(value, "repeat") == 0) {
      out.first_allocations += a;
      out.first_buffers += b;
      continue;
    }
    out.allocations += a;
    out.buffers += b;
    if ((a > 0 || b > 0) && listed < 8) {
      out.first += (listed++ > 0 ? ", " : "") + std::string("frame ") +
                   std::to_string(number(value, "frame")) + ": " + std::to_string(a) +
                   " allocations, " + std::to_string(b) + " buffers";
    }
  }
  REQUIRE(out.records == frames * k_repeats);
  const JsonValue* loop = out.summary.find("frame_loop");
  REQUIRE_MESSAGE(loop != nullptr, "the summary has no frame_loop block");
  // The summary's block is the records' totals.
  CHECK(number(*loop, "allocations") == out.first_allocations + out.allocations);
  CHECK(number(*loop, "buffers") == out.first_buffers + out.buffers);
  // R377 (gfx.md, "Pipelines after the first frame"): and no pipeline made in play, in either
  // flight. The summary is written after both, so its count covers every frame.
  const JsonValue* load = out.summary.find("load");
  REQUIRE_MESSAGE((load != nullptr && load->find("pipelines") != nullptr),
                  "the summary has no load.pipelines block");
  CHECK_MESSAGE(number(*load->find("pipelines"), "after_first_frame") == 0,
                name << ": pipelines made after the first frame: "
                     << write_json(*load->find("pipelines"), JsonWriteOptions{.pretty = false}));
  if (const JsonValue* windows = out.summary.find("measured"); windows != nullptr) {
    for (usize w = 0; w < windows->size(); ++w) {
      if (number((*windows)[w], "repeat") == k_repeats - 1)
        out.record_allocations = number((*windows)[w], "record_allocations");
    }
  }
  const JsonValue* device = out.summary.find("device");
  REQUIRE(device != nullptr);
  CHECK_FALSE(device->as_string().empty());
  MESSAGE(name << " on " << device->as_string() << ", " << frames
               << " frames a flight: the first " << out.first_allocations << " allocations and "
               << out.first_buffers << " device buffers on the frame's thread, the second "
               << out.allocations << " and " << out.buffers
               << (out.first.empty() ? std::string() : " (" + out.first + ")"));
  if (out.allocations != 0) out.allocation_sites = run.output;
  out.ran = true;
  return out;
}

// The desert overlook made small, written into `tmp`; empty (and a MESSAGE) where it cannot be.
std::string overlook_scene(const test::TempDir& tmp) {
  const std::string dir = committed_dir("desert-overlook");
  JsonValue scene;
  if (!read_json(dir + "/scene.json", scene)) {
    MESSAGE("the desert overlook is not in this bundle");
    return {};
  }
  // Its meshes are the Khronos samples, named relative to the committed file: made absolute so
  // the copy in the scratch directory finds them, and the flight skipped where they were not
  // fetched (tools/fetch-samples.ps1).
  JsonValue* meshes = scene.find("meshes");
  REQUIRE(meshes != nullptr);
  for (usize m = 0; m < meshes->size(); ++m) {
    JsonValue& mesh = (*meshes)[m];
    const JsonValue* relative = mesh.find("path");
    if (relative == nullptr) continue;
    const std::string absolute = forward_slashes(
        std::filesystem::weakly_canonical(std::filesystem::path(dir) / relative->as_string())
            .string());
    if (!test::path_exists(absolute)) {
      MESSAGE("the desert overlook's samples are not fetched here (" << absolute << "); skipped");
      return {};
    }
    mesh.set("path", JsonValue(absolute));
  }
  JsonValue terrain = *scene.find("terrain");
  terrain.set("size", JsonValue(static_cast<u64>(257)));
  scene.set("terrain", std::move(terrain));
  scene.set("camera_path", JsonValue(forward_slashes(dir + "/camera-path.json")));
  const std::string file = tmp.file("overlook.json");
  REQUIRE(io::write_file(file, write_json(scene)) == io::Status::Ok);
  return file;
}

}  // namespace

TEST_CASE("frame loop: the desert overlook allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_overlook");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  // With `--report` (T212's review, M2): its long frames are classified at the end of an offscreen
  // run, and nothing of it may reach the frame (the window's per-frame classifier is held to zero
  // by frame_records_tests.cpp's count, since no window's record counts its allocations).
  const std::string report = tmp.file("report.json");
  const Flown flown =
      fly(tmp, "desert-overlook", file, committed_dir("desert-overlook") + "/camera-path.json",
          {"--report", report});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
  std::string text;
  CHECK(io::read_file(report, text) == io::Status::Ok);
  CHECK(text.find("\"long_frames\"") != std::string::npos);
}

// Roadmap T241 (apps.md, "--listen: a camera from outside"): the same flight with the listener
// serving and no client. Its threads are the listener's and allocate on their own; the frame's
// thread reads the door with no lock and allocates nothing for it.
TEST_CASE("frame loop: the desert overlook with a listener allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_listen");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const Flown flown =
      fly(tmp, "desert-overlook listening", file,
          committed_dir("desert-overlook") + "/camera-path.json", {"--listen", "127.0.0.1:0"});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Roadmap R289 (docs/experiments/frame-waits-on-the-card.md, "17. The zones on every record"):
// what `renderer.frame.zones` costs a flight, the same flight with the switch off and on. The
// record is built outside the frame-loop count by design, so the frame-loop count alone would hold
// nothing of this row: the flight counts what building each repeat's records allocated
// (`MeasuredWindow::record_allocations`), and of the second flight — the measured one, whose
// records meet no zone name for the file's first time — this case holds: off, the records carry no
// zones and building them allocates the figure below, which is what the base's `frame_record` made
// (R289 adds one test of an empty span to that path and nothing else); on, every record carries
// `zones_ns` and each costs exactly three allocations more (the three lists; the names are
// `std::string`, outside the engine's count, and none is new to the file). Either way the frame
// itself allocates nothing and makes no buffer. A device whose timer has no zones carries none and
// says so; then the "on" figure is not judged.
TEST_CASE(
    "frame loop: the desert overlook with its zones on allocates nothing in its second flight" *
    doctest::skip()) {
  // Engine allocations building one record of the overlook's second flight with the zones off:
  // none (2026-12-11, msvc-debug on the RTX 5090, R289's night: 0 for 96 records off, 288 on).
  constexpr u64 k_record_allocations_off = 0;
  const test::TempDir tmp("engine_view_frame_loop_zones");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const std::string path = committed_dir("desert-overlook") + "/camera-path.json";
  const Flown off = fly(tmp, "desert-overlook zones off", file, path,
                        {"--tunable", "renderer.frame.zones=false"});
  if (!off.ran) return;
  const Flown on =
      fly(tmp, "desert-overlook zones on", file, path, {"--tunable", "renderer.frame.zones=true"});
  if (!on.ran) return;
  MESSAGE("building the second flight's "
          << k_frames << " records allocated " << off.record_allocations << " with the zones off, "
          << on.record_allocations << " on; " << on.zone_records << " of them carried zones_ns");
  for (const Flown* flown : {&off, &on}) {
    CHECK_MESSAGE(flown->allocations == 0, flown->first << '\n' << flown->allocation_sites);
    CHECK(flown->buffers == 0);
    REQUIRE(flown->record_allocations != ~u64{0});  // the summary says what the records cost
  }
  CHECK(off.zone_records == 0u);
  CHECK(off.record_allocations == k_frames * k_record_allocations_off);
  if (on.zone_records == 0) {
    MESSAGE(
        "no record carries zones_ns: this device's timer has no zones; the on side stands alone");
    return;
  }
  CHECK(on.zone_records == k_frames);
  CHECK(on.record_allocations == off.record_allocations + 3 * u64{k_frames});
}

// Roadmap R227 (renderer.md, "What a frame writes for the card and copies back"): with
// `renderer.frame.transfer` on, every write of the frame adds to a count held inline and the
// frame's snapshot goes into its slot's place, so the frame allocates nothing, nor does building
// its record (the block is fifteen numbers). The other flights of this file are the switch off, and
// their records carry the field as null. Named apart from them, because CTest runs it alone
// (`engine_view.frame_transfer`, CMakeLists.txt): `engine_view.frame_loop` has no time to spare.
TEST_CASE(
    "frame transfer loop: the desert overlook with its count on allocates nothing in its second "
    "flight" *
    doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_transfer");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const std::string path = committed_dir("desert-overlook") + "/camera-path.json";
  const Flown on = fly(tmp, "desert-overlook transfer on", file, path,
                       {"--tunable", "renderer.frame.transfer=true"});
  if (!on.ran) return;
  CHECK_MESSAGE(on.allocations == 0, on.first << '\n' << on.allocation_sites);
  CHECK(on.buffers == 0);
  if (on.transfer_records == 0) {
    MESSAGE("no record carries a transfer block: this device's timer gives no frame span");
    return;
  }
  CHECK(on.transfer_records == k_frames);
  CHECK(on.record_allocations == 0);  // the zones' case above has the base's own figure, none
  const JsonValue* moved = on.summary.find("transfer");
  REQUIRE(moved != nullptr);
  REQUIRE(moved->is_object());
  const JsonValue* params = moved->find("params");
  REQUIRE(params != nullptr);
  REQUIRE(view_test::is_number(moved->find("records")));
  CHECK(number(*moved, "records") >= k_frames);
}
// Roadmap R158 (renderer.md, "Sampling over time: the accumulation"): with the engine's own
// accumulation on, its images are made at load and at a resize and nothing in a frame, and its
// inputs (the motion pass, last frame's buffers, the moved table) keep what they had. The same
// flight as above, accumulating.
TEST_CASE("frame loop: the desert overlook accumulating allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_accumulation");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const Flown flown = fly(tmp, "desert-overlook accumulating", file,
                          committed_dir("desert-overlook") + "/camera-path.json",
                          {"--tunable", "renderer.reconstruction.accumulation=on"});
  if (!flown.ran) return;
  REQUIRE(flown.provider == "engine");  // the premise: these frames were accumulated
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Roadmap R283 (resolve-in-passes.md): with the sun's shadow ray in a pass of its own, its mask
// buffer is made by the first frame that records it and every later frame dispatches into it, so
// the second flight allocates nothing and makes no buffer. The summary names the resolve's word,
// the sun pass's bit alone, which is also the premise that the pass was on (M5).
TEST_CASE("frame loop: the desert overlook with the sun pass allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_sun_pass");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const Flown flown = fly(tmp, "desert-overlook sun pass", file,
                          committed_dir("desert-overlook") + "/camera-path.json",
                          {"--shadows", "rt", "--tunable", "renderer.shadow.sun_pass=true"});
  if (!flown.ran) return;
  REQUIRE(number(flown.summary, "resolve_diagnose") == 8u);  // gfx::k_resolve_diagnose_sun_pass
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Roadmap R162 (renderer.md, "The sun's ray on alternating pixels"): the same with half the pass's
// rays, whose two histories and blocks are made at the load; a frame swaps them and writes a block
// a view. The premise is the provider's name and the pass's bit; that the rays alternate is
// systems/renderer's own cases'.
TEST_CASE("frame loop: the desert overlook with the sun's alternating rays allocates nothing" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_sun_alternate");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const Flown flown =
      fly(tmp, "desert-overlook sun alternate", file,
          committed_dir("desert-overlook") + "/camera-path.json",
          {"--shadows", "rt", "--tunable", "renderer.shadow.sun_pass=true", "--tunable",
           "renderer.shadow.sun_alternate=true", "--tunable",
           "renderer.reconstruction.accumulation=on"});
  if (!flown.ran) return;
  REQUIRE(flown.provider == "engine");
  REQUIRE(number(flown.summary, "resolve_diagnose") == 8u);  // gfx::k_resolve_diagnose_sun_pass
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Whether this engine-view reads a scene with water: defined for this target, 0 or 1
// (CMakeLists.txt).
constexpr bool k_view_has_water = ENGINE_VIEW_WATER != 0;

// Roadmap R380 (resolve-in-passes.md, "The water's reflection in a pass"): as the sun pass's flight
// above, over the oasis pool, because the pass is refused where a scene has no water. Its planes
// are made by the first frame that records it and every later frame dispatches into them. The
// switch is no bit of the resolve's word, so the premise is the pass's own zone in the records.
// Tier: a device with ray queries; elsewhere engine-view refuses the rays and nothing is judged.
TEST_CASE(
    "frame loop: the oasis pool with the water's reflection in a pass allocates nothing in "
    "its second flight" *
    doctest::skip()) {
  if constexpr (!k_view_has_water) {
    MESSAGE("this engine-view was built without water");
    return;
  }
  const std::string dir = committed_dir("oasis-pool");
  if (!test::path_exists(dir + "/scene.json")) {
    MESSAGE("the oasis pool is not in this bundle");
    return;
  }
  const test::TempDir tmp("engine_view_frame_loop_water_reflect");
  const Flown flown =
      fly(tmp, "oasis-pool water reflect", dir + "/scene.json", dir + "/camera-path.json",
          {"--shadows", "rt", "--tunable", "renderer.water.reflect_pass=true", "--tunable",
           "renderer.frame.zones=true"});
  if (!flown.ran) return;
  if (flown.zone_records == 0) {
    MESSAGE("no zones on this device, so the pass is not known to have run");
  } else {
    bool passed = false;
    for (const std::string& zone : flown.zone_names)
      passed = passed || zone == "water reflect";
    REQUIRE(passed);
  }
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Roadmap S122 (world_sound.md, "The refresh off the frame's thread"): the same flight heard, the
// world's sound on the null backend in a hand wind, its refresh gathered on the frame's thread,
// computed on `page_jobs`' Efficiency pool and applied at its tick. The frame's thread allocates
// nothing in the second flight with the sound on.
TEST_CASE("frame loop: the desert overlook heard allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_heard");
  const std::string file = overlook_scene(tmp);
  if (file.empty()) return;
  const Flown flown = fly(tmp, "desert-overlook heard", file,
                          committed_dir("desert-overlook") + "/camera-path.json",
                          {"--audio", "null", "--tunable", "renderer.wind.speed_m_s=6"});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

// Roadmap R260 (reflection-reach.md, "The far field"): with a reflection's far field on, its two
// passes (the top level's records from the eye, then its build) are in every frame, and the frame's
// thread allocates nothing for them in the second flight. The glass-reach fixture, whose glass
// reflects, traced, along its own path.
TEST_CASE("frame loop: glass reach with the far field allocates nothing in its second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_glass_far");
  const std::string dir = committed_dir("glass-reach");
  const Flown flown = fly(tmp, "glass-reach far field", dir + "/scene.json",
                          dir + "/camera-path.json",
                          {"--raster", "rt", "--shadows", "rt", "--tunable", "renderer.reflect.far=1"});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

TEST_CASE("frame loop: the erg's walk on its rings allocates nothing in its second pass" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_erg");
  const std::string dir = committed_dir("desert-erg");
  JsonValue scene;
  if (!read_json(dir + "/scene.json", scene)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  JsonValue terrain = *scene.find("terrain");
  terrain.set("size", JsonValue(static_cast<u64>(257)));
  scene.set("terrain", std::move(terrain));
  scene.set("camera_path", JsonValue(forward_slashes(dir + "/walk-path.json")));
  const std::string file = tmp.file("erg.json");
  REQUIRE(io::write_file(file, write_json(scene)) == io::Status::Ok);
  // The walk is the erg's path scene (its README's benchmark line), on the rings round the walker.
  const Flown flown =
      fly(tmp, "desert-erg walk", file, dir + "/walk-path.json", {"--terrain-rings"});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

#if ENGINE_VIEW_WORLD
TEST_CASE(
    "frame loop: the endless desert's flight over its tiles allocates nothing in its "
    "second flight" *
    doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_endless");
  const std::string dir = committed_dir("desert-endless");
  JsonValue scene;
  if (!read_json(dir + "/scene.json", scene)) {
    MESSAGE("the endless desert is not in this bundle");
    return;
  }
  // Its world's rings brought in to six tiles (as render_tests.cpp's flight does), so a debug
  // build lays a ring out in seconds; the tiles, their cells, the bands, the sky and the time are
  // the scene's own. Two far levels past them (`--terrain-far 2`) instead of six.
  JsonValue world = *scene.find("world");
  JsonValue rings = JsonValue::array();
  const f64 radii[3] = {1.5, 3.0, 6.0};
  const u64 cells[3] = {32, 16, 8};
  for (u32 k = 0; k < 3; ++k) {
    JsonValue ring = JsonValue::object();
    ring.set("radius", JsonValue(radii[k]));
    ring.set("ground_cells", JsonValue(cells[k]));
    rings.push_back(std::move(ring));
  }
  world.set("rings", std::move(rings));
  scene.set("world", std::move(world));
  scene.set("camera_path", JsonValue(forward_slashes(dir + "/camera-path.json")));
  const std::string file = tmp.file("endless.json");
  REQUIRE(io::write_file(file, write_json(scene)) == io::Status::Ok);
  const Flown flown =
      fly(tmp, "desert-endless", file, dir + "/camera-path.json", {"--terrain-far", "2"});
  if (!flown.ran) return;
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

namespace {

// What a standing camera's frames did (roadmap W149; world.md, "A camera that stands").
struct Stood {
  bool ran = false;
  u32 records = 0;
  // The first recorded frame from which every frame did nothing (~0u: some frame after it did).
  u32 quiet_from = ~0u;
  // Summed over the frames from `quiet_from` on — every one of them zero when it is set — and,
  // apart, over the frames before it: the settling, reported.
  u64 tiles_built = 0, slots_written = 0, chunks_built = 0, chunk_bytes = 0, page_bytes = 0;
  u64 allocations = 0, buffers = 0, events = 0;
  u64 settling_work = 0;
  // The premise: the world filled in the warm-up, and every record says what its ground and its
  // world did (a record with neither would make every count above zero for nothing).
  u64 fill_events = 0;
  u32 with_ground = 0;
  u32 with_world = 0;
  std::string capture;  // the last frame's picture
  std::string busy;     // the frames that did something, for the message
};

// A count a record or a log line may leave out (a frame with no world, no terrain): zero then.
u64 count(const JsonValue& object, const char* key) {
  const u64 v = number(object, key);
  return v == ~u64{0} ? 0 : v;
}
u64 field(const JsonValue& object, const char* parent, const char* key) {
  const JsonValue* p = object.find(parent);
  return p == nullptr || p->is_null() ? 0 : count(*p, key);
}

// Stands `frames` frames at the one camera of `path` (after `k_warmup` at it, where the world
// fills) with the world clock running and the ground's time stopped, as the forest's staging is
// loaded, and reads every frame's record and the world log's lines back.
Stood stand(const test::TempDir& tmp, const std::string& name, const std::string& scene,
            const std::string& path, u32 frames, const std::vector<std::string>& extra) {
  Stood out;
  const std::string jsonl = tmp.file(name + ".jsonl");
  const std::string world_log = tmp.file(name + "-world.jsonl");
  out.capture = tmp.file(name + ".png");
  std::vector<std::string> args = {"--scene",
                                   scene,
                                   "--camera-path",
                                   path,
                                   "--offscreen",
                                   "--benchmark",
                                   jsonl,
                                   "--world-log",
                                   world_log,
                                   "--capture",
                                   out.capture,
                                   "--frames",
                                   std::to_string(frames),
                                   "--repeat",
                                   "1",
                                   "--warmup",
                                   std::to_string(k_warmup),
                                   "--warmup-seconds",
                                   "0",
                                   "--width",
                                   "160",
                                   "--height",
                                   "96",
                                   "--time-rate",
                                   "0",
                                   "--world-rate",
                                   "1",
                                   "--terrain-async",
                                   "--ddc",
                                   tmp.file("ddc")};
  args.insert(args.end(), extra.begin(), extra.end());
  const Run run = view(args);
  if (run.exit_code == 3) {
    MESSAGE(name << ": engine-view cannot draw it here: " << run.output);
    return out;
  }
  REQUIRE_MESSAGE(run.exit_code == 0, name << ": " << run.output);
  // Each recorded frame's work, by frame: the records' and the world log's.
  std::vector<u64> work(frames, 0);
  std::vector<std::string> what(frames);
  std::string text;
  REQUIRE(io::read_file(world_log, text) == io::Status::Ok);
  {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      JsonValue value;
      if (line.empty() || !parse_json(line, value).ok) continue;
      const JsonValue* recorded = value.find("recorded");
      const u64 f = count(value, "frame");
      const u64 events =
          count(value, "activated") + count(value, "changed") + count(value, "deactivated");
      if (recorded == nullptr || !recorded->as_bool()) {
        out.fill_events += events;  // the warm-up's: the world filling round the camera
        continue;
      }
      if (f < frames && events > 0) {
        work[f] += events;
        what[f] += " " + std::to_string(events) + " tile events";
      }
    }
  }
  REQUIRE(io::read_file(jsonl, text) == io::Status::Ok);
  std::vector<JsonValue> records;
  {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      if (line.empty()) continue;
      JsonValue value;
      REQUIRE_MESSAGE(parse_json(line, value).ok, line);
      if (value.find("format") != nullptr) continue;
      records.push_back(std::move(value));
    }
  }
  out.records = static_cast<u32>(records.size());
  REQUIRE(out.records == frames);
  for (u32 r = 0; r < out.records; ++r) {
    const JsonValue& v = records[r];
    const u64 f = number(v, "frame");
    REQUIRE(f < frames);
    // `count` reads a missing key, or a null, as nothing done.
    REQUIRE(view_test::is_number(v.find("allocations")));
    REQUIRE(view_test::is_number(v.find("buffers")));
    const JsonValue* ground = v.find("terrain");
    const JsonValue* world = v.find("world");
    out.with_ground += ground != nullptr && ground->is_object() ? 1u : 0u;
    out.with_world += world != nullptr && world->is_object() ? 1u : 0u;
    const u64 parts[] = {field(v, "world", "tiles_built"),
                         field(v, "world", "slots_written"),
                         field(v, "terrain", "chunks_built"),
                         field(v, "terrain", "chunk_upload_bytes"),
                         count(v, "upload_bytes"),
                         count(v, "allocations"),
                         count(v, "buffers")};
    static const char* const names[] = {"tiles built", "slots written", "chunks built",
                                        "chunk bytes", "page bytes",    "allocations",
                                        "buffers"};
    for (u32 k = 0; k < 7; ++k) {
      if (parts[k] == 0) continue;
      work[f] += parts[k];
      what[f] += " " + std::to_string(parts[k]) + " " + names[k];
    }
  }
  // Quiet from the first frame after the last that did anything.
  u32 last_busy = ~0u;
  for (u32 f = 0; f < frames; ++f)
    if (work[f] > 0) last_busy = f;
  out.quiet_from = last_busy == ~0u ? 0u : last_busy + 1;
  for (u32 f = 0; f < frames; ++f) {
    if (work[f] == 0) continue;
    out.settling_work += work[f];
    if (out.busy.size() < 600) out.busy += "frame " + std::to_string(f) + ":" + what[f] + "; ";
  }
  for (u32 r = 0; r < out.records; ++r) {
    const JsonValue& v = records[r];
    if (number(v, "frame") < out.quiet_from) continue;
    out.tiles_built += field(v, "world", "tiles_built");
    out.slots_written += field(v, "world", "slots_written");
    out.chunks_built += field(v, "terrain", "chunks_built");
    out.chunk_bytes += field(v, "terrain", "chunk_upload_bytes");
    out.page_bytes += count(v, "upload_bytes");
    out.allocations += count(v, "allocations");
    out.buffers += count(v, "buffers");
  }
  MESSAGE(name << ": " << frames << " frames standing after " << k_warmup
               << " at the camera (the warm-up's fill: " << out.fill_events
               << " tile events); quiet from frame " << out.quiet_from
               << (out.busy.empty() ? std::string(" (every one)") : " after: " + out.busy));
  out.ran = true;
  return out;
}

bool same_picture(const std::string& a, const std::string& b, u64& differing) {
  image::Image x;
  image::Image y;
  if (image::read_image(a, x) != io::Status::Ok || image::read_image(b, y) != io::Status::Ok)
    return false;
  if (x.width != y.width || x.height != y.height || x.pixels.size() != y.pixels.size())
    return false;
  differing = 0;
  for (u32 i = 0; i + 3 < x.pixels.size(); i += 4)
    differing += std::memcmp(&x.pixels[i], &y.pixels[i], 4) != 0 ? 1u : 0u;
  return true;
}

}  // namespace

// Roadmap W149 (world.md, "A camera that stands"): the endless desert's world tiles and two far
// levels, the camera standing where its path starts, the world clock running and the sand's time
// stopped (`--time-rate 0 --world-rate 1 --terrain-async`, as the forest's staging is loaded).
// Within the warm-up the place settles; from then on no frame activates, moves or deactivates a
// tile, builds a placements tile or writes a table slot, builds or uploads a ground chunk, uploads
// a geometry page, or allocates — and the picture at the end of the flight is the picture of its
// first frame, byte for byte. A one-frame flight is that first frame.
TEST_CASE("frame loop: the endless desert standing still builds, uploads and allocates nothing" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_standing");
  const std::string dir = committed_dir("desert-endless");
  JsonValue scene;
  if (!read_json(dir + "/scene.json", scene)) {
    MESSAGE("the endless desert is not in this bundle");
    return;
  }
  JsonValue world = *scene.find("world");
  JsonValue rings = JsonValue::array();
  const f64 radii[3] = {1.5, 3.0, 6.0};
  const u64 cells[3] = {32, 16, 8};
  for (u32 k = 0; k < 3; ++k) {
    JsonValue ring = JsonValue::object();
    ring.set("radius", JsonValue(radii[k]));
    ring.set("ground_cells", JsonValue(cells[k]));
    rings.push_back(std::move(ring));
  }
  world.set("rings", std::move(rings));
  scene.set("world", std::move(world));
  // Standing where the committed path starts, looking where it looks.
  const std::string path =
      R"({"format":"engine.camera-path.v1","name":"standing","fps":60,"znear":0.1,"keys":[)"
      R"({"time":0,"position":[-2000,90,0],"ground":true,"target":[-1300,0,0],"target_ground":true},)"
      R"({"time":10,"position":[-2000,90,0],"ground":true,"target":[-1300,0,0],"target_ground":true}]})";
  REQUIRE(io::write_file(tmp.file("standing.json"), path) == io::Status::Ok);
  scene.set("camera_path", JsonValue(forward_slashes(tmp.file("standing.json"))));
  const std::string file = tmp.file("endless.json");
  REQUIRE(io::write_file(file, write_json(scene)) == io::Status::Ok);
  const std::vector<std::string> far = {"--terrain-far", "2"};
  const Stood first = stand(tmp, "first", file, tmp.file("standing.json"), 1, far);
  if (!first.ran) return;
  const Stood stood = stand(tmp, "standing", file, tmp.file("standing.json"), 240, far);
  if (!stood.ran) return;
  // The premise: the world filled round the camera, and every frame reported its ground and world.
  CHECK(stood.fill_events > 0);
  CHECK(stood.with_ground == stood.records);
  CHECK(stood.with_world == stood.records);
  // Settled by the end of the warm-up, or within its first frames: a frame that waits for its
  // layout (offscreen) leaves the async ground nothing to finish later.
  CHECK(stood.quiet_from <= 30);
  CHECK(stood.tiles_built == 0);
  CHECK(stood.slots_written == 0);
  CHECK(stood.chunks_built == 0);
  CHECK(stood.chunk_bytes == 0);
  CHECK(stood.page_bytes == 0);
  CHECK(stood.allocations == 0);
  CHECK(stood.buffers == 0);
  u64 differing = 0;
  REQUIRE(same_picture(first.capture, stood.capture, differing));
  CHECK_MESSAGE(differing == 0, differing << " pixels differ between the first frame standing "
                                          << "and the 240th");
}

#if ENGINE_VIEW_TESTS_FLORA
// Roadmap W74 (renderer.md, "Streamed trees sway"): a streamed world's own trees sway with their
// tiles, each taking a record of its mesh's free list when its tile arrives and giving it back when
// it leaves. The first flight makes the records a mesh needs at most; the second (`--repeat`
// starts the world over, so every tile arrives and leaves again) reuses them. Tile changes are
// steady state: both the rigid and the swaying flight must allocate nothing.
TEST_CASE("frame loop: a streamed world's swaying trees allocate nothing in their second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_trees");
  // authored_view_tests.cpp's trees, small enough for a debug build, in two rings of 32 m tiles.
  const std::string oak =
      R"({"species":"broadleaf","broadleaf":{"seed":3,"height_m":8,"trunk_radius_m":0.25,)"
      R"("triangle_budget":8000,"card_bake_px":16,"impostor_px":32}})";
  const std::string spruce =
      R"({"species":"conifer","conifer":{"seed":5,"height_m":6,"trunk_radius_m":0.1,)"
      R"("whorls":6,"branches_per_whorl":4,"crown_radius_m":1.5,"triangle_budget":8000,)"
      R"("card_bake_px":0,"impostor_px":0}})";  // no chain (G120): the decimated top
  REQUIRE(io::write_file(tmp.file("oak.flora.json"), oak) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("spruce.flora.json"), spruce) == io::Status::Ok);
  const std::string scene =
      R"({"format":"engine.scene.v1","name":"frame-loop-trees",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"oak","path":"oak.flora.json"},)"
      R"({"name":"spruce","path":"spruce.flora.json"}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":2,"radius_max":120,"count":70,)"
      R"("seed":11,"scale_min":0.8,"scale_max":1.2},)"
      R"({"mesh":1,"center":[0,0,0],"radius_min":2,"radius_max":120,"count":70,"seed":12}],)"
      R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":3}]}})";
  REQUIRE(io::write_file(tmp.file("trees.json"), scene) == io::Status::Ok);
  // Low across the grove, so tiles cross both rings both ways.
  const std::string path = R"({"format":"engine.camera-path.v1","name":"across","fps":60,"keys":[)"
                           R"({"time":0,"position":[-220,14,10],"target":[0,4,0]},)"
                           R"({"time":1.6,"position":[220,14,-10],"target":[400,4,0]}]})";
  REQUIRE(io::write_file(tmp.file("path.json"), path) == io::Status::Ok);
  const Flown rigid = fly(tmp, "streamed-trees-rigid", tmp.file("trees.json"),
                          tmp.file("path.json"), {"--tunable", "renderer.flora.tail=false"});
  if (!rigid.ran) return;
  const Flown flown = fly(tmp, "streamed-trees", tmp.file("trees.json"), tmp.file("path.json"), {});
  if (!flown.ran) return;
  MESSAGE("second flight, swaying: " << flown.allocations << " allocations, " << flown.buffers
                                     << " buffers; rigid: " << rigid.allocations << ", "
                                     << rigid.buffers);
  CHECK_MESSAGE(rigid.allocations == 0, rigid.first << '\n' << rigid.allocation_sites);
  CHECK(rigid.buffers == 0);
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
  // W154-2: in a storm (force 12, the hand wind) the first frame steps the trees' padding ladder to
  // its top and every tile that comes after is placed at that rung, its still forms leaned; the
  // second flight's tiles take their records, their grass and their still slots from lists the
  // first flight grew, and allocate nothing.
  const Flown storm = fly(tmp, "streamed-trees-storm", tmp.file("trees.json"),
                          tmp.file("path.json"), {"--tunable", "renderer.wind.speed_m_s=34.8"});
  if (!storm.ran) return;
  MESSAGE("second flight at force 12: " << storm.allocations << " allocations, " << storm.buffers
                                        << " buffers");
  CHECK_MESSAGE(storm.allocations == 0, storm.first << '\n' << storm.allocation_sites);
  CHECK(storm.buffers == 0);
}

// Roadmap W149, with the forest's other inputs: a streamed world's own trees, swaying on the world
// clock, in two rings round a camera that stands among them. The sway moves the picture every frame
// (so no picture is compared); nothing it reads reaches a tile's key, its placements or its ground,
// so after the warm-up no tile is touched, built or uploaded and nothing is allocated.
TEST_CASE("frame loop: a streamed world's swaying trees round a standing camera build nothing" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_standing_trees");
  const std::string oak =
      R"({"species":"broadleaf","broadleaf":{"seed":3,"height_m":8,"trunk_radius_m":0.25,)"
      R"("triangle_budget":8000,"card_bake_px":16,"impostor_px":32}})";
  REQUIRE(io::write_file(tmp.file("oak.flora.json"), oak) == io::Status::Ok);
  const std::string scene =
      R"({"format":"engine.scene.v1","name":"frame-loop-standing-trees",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Waves"},)"
      R"("meshes":[{"name":"oak","path":"oak.flora.json"}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":2,"radius_max":120,"count":90,)"
      R"("seed":11,"scale_min":0.8,"scale_max":1.2}],)"
      R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":3}]}})";
  REQUIRE(io::write_file(tmp.file("trees.json"), scene) == io::Status::Ok);
  // Standing at the grove's edge, a tile boundary in reach of the second ring's band.
  const std::string path =
      R"({"format":"engine.camera-path.v1","name":"standing","fps":60,"keys":[)"
      R"({"time":0,"position":[-40,6,10],"target":[0,4,0]},)"
      R"({"time":10,"position":[-40,6,10],"target":[0,4,0]}]})";
  REQUIRE(io::write_file(tmp.file("path.json"), path) == io::Status::Ok);
  const Stood stood = stand(tmp, "standing-trees", tmp.file("trees.json"), tmp.file("path.json"),
                            240, {"--tunable", "renderer.flora.motion=true"});
  if (!stood.ran) return;
  CHECK(stood.fill_events > 0);
  CHECK(stood.with_world == stood.records);
  CHECK(stood.quiet_from <= 30);
  CHECK(stood.tiles_built == 0);
  CHECK(stood.slots_written == 0);
  CHECK(stood.chunks_built == 0);
  CHECK(stood.chunk_bytes == 0);
  CHECK(stood.page_bytes == 0);
  CHECK(stood.allocations == 0);
  CHECK(stood.buffers == 0);
}

// Roadmap F28 (renderer.md, "The frame loop allocates nothing"): a walker's eye over a sward on the
// ground drawn from the world's tiles (`--terrain-tiles`; a millimetre provider, which Waves is
// not), across three 16 m tiles in the inner ring. A frame a tile or a patch arrived in — the world
// built a placements tile or wrote a table slot, the instance table copied slots, the ground built
// or let go a chunk — is told from the others by the frame's own record; in the second flight no
// other frame allocates or makes a buffer. **No worker decides which frame a tile lands in**: the
// placements are built inside the frame's update (`world.placements.max_builds=0`), and an
// offscreen frame waits for the ground's rebuild, so the flight is a function of its frames. **The
// first flight's frames with nothing arrived are held at zero too** (roadmap F45, 2026-12-11): the
// one per-frame path F43 left there, the visible list's runs laid out again by their policy with no
// run dropped (three buffers and one allocation, frame 152 of a debug flight of the meadow's
// 1920x1080 walk, inferred for frames 7 and 162 of a release one), now waits up to two frames (what
// the policy's projection covers) for a frame already allocating or arriving, retires into no list
// (`StepDeferral`, renderer.md, "The frame loop allocates nothing"). **At this case's size the runs
// cannot step**: they start at the pair stride, 36,864 entries (measured 2026-12-11; 49,152 with
// five times the scatters), under the policy's one step of 65,536, which is the least it lays out
// and the stride the most. So the assertion holds what F41 and F43 reserved, and the runs' step is
// held by `runs' step: headroom waits for a busy frame, at most the window, and a drop does not`
// and the meadow's flights. The runs' block of the summary is reported, and no frame of either
// flight may reach the picture with a pair dropped (`drop_frames` above `redraws`). The world
// ring's lists, which grew on such frames to the walk's high-water mark, are held by `world: a
// walk grows none of the ring's lists past what configure reserved`; the ground's reserve (F28)
// and the tail admission's (F41) fall on arrival frames and are held by the renderer's `world
// tiles: no hand-over grows a list on the frame's thread` and `tail budget: more blocks than any
// commit before grow no list past the declared tiles`.
TEST_CASE("frame loop: a walk over a sward on the world's tiles allocates only as tiles arrive" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_sward_walk");
  const std::string sward =
      R"({"species":"sward","sward":{"species":"perennial_ryegrass","blades_m2":192,"density":0.5,)"
      R"("tillers_per_clump":4,"leaves_per_tiller":3,"clumpiness":0.6,"seed":8801,)"
      R"("triangle_budget":2400,"card_px":32}})";
  REQUIRE(io::write_file(tmp.file("sward.flora.json"), sward) == io::Status::Ok);
  const std::string scene =
      R"({"format":"engine.scene.v1","name":"frame-loop-sward-walk",)"
      R"("terrain":{"size":65,"extent":400,"seed":7,"dune_height":0.3,"dune_wavelength":60,)"
      R"("generator":"Dunes"},)"
      R"("meshes":[{"name":"sward","path":"sward.flora.json"}],)"
      R"("scatters":[{"mesh":0,"center":[0,0,0],"radius_min":0.5,"radius_max":60,"count":400,)"
      R"("seed":21}],)"
      R"("world":{"tile_size":16,"rings":[{"radius":1.5},{"radius":3}]}})";
  REQUIRE(io::write_file(tmp.file("walk.json"), scene) == io::Status::Ok);
  // 48.7 m at 1.4 m/s, the eye 1.7 m over the ground, looking 10 m ahead along the walk.
  const std::string path =
      R"({"format":"engine.camera-path.v1","name":"walk","fps":30,"keys":[)"
      R"({"time":0,"position":[-24,1.7,4],"ground":true,"target":[-14,0.3,2.36],)"
      R"("target_ground":true},)"
      R"({"time":34.8,"position":[24,1.7,-4],"ground":true,"target":[34,0.3,-5.64],)"
      R"("target_ground":true}]})";
  REQUIRE(io::write_file(tmp.file("path.json"), path) == io::Status::Ok);
  const Flown flown =
      fly(tmp, "sward-walk", tmp.file("walk.json"), tmp.file("path.json"),
          {"--terrain-tiles", "--terrain-far", "0", "--tunable", "renderer.flora.motion=true",
           "--tunable", "world.placements.max_builds=0"});
  if (!flown.ran) return;
  std::string text;
  REQUIRE(io::read_file(tmp.file("sward-walk.jsonl"), text) == io::Status::Ok);
  std::istringstream lines(text);
  u32 frames = 0;
  u32 arrivals[2] = {0, 0};
  u64 at_arrivals = 0;
  u64 outside = 0;
  u64 outside_buffers = 0;
  u64 first_outside = 0;
  u64 first_outside_buffers = 0;
  std::string listed;
  std::string first_listed;
  for (std::string line; std::getline(lines, line);) {
    if (line.empty()) continue;
    JsonValue v;
    REQUIRE(parse_json(line, v).ok);
    if (v.find("format") != nullptr) continue;  // the summary
    const u64 repeat = number(v, "repeat");
    REQUIRE(repeat < 2);
    const bool arrival = field(v, "world", "tiles_built") > 0 ||
                         field(v, "world", "slots_written") > 0 || count(v, "table_slots") > 0 ||
                         field(v, "terrain", "chunks_built") > 0 ||
                         field(v, "terrain", "chunks_dropped") > 0;
    arrivals[repeat] += arrival ? 1u : 0u;
    frames += repeat == 1 ? 1u : 0u;
    const u64 a = count(v, "allocations");
    const u64 b = count(v, "buffers");
    if (arrival) {
      at_arrivals += repeat == 1 ? a : 0u;
      continue;
    }
    // The first flight's are held at zero since F45 (the comment above says why).
    (repeat == 0 ? first_outside : outside) += a;
    (repeat == 0 ? first_outside_buffers : outside_buffers) += b;
    if (a > 0 || b > 0) {
      std::string& to = repeat == 0 ? first_listed : listed;
      to += (to.empty() ? "" : ", ") + std::string("frame ") + std::to_string(number(v, "frame")) +
            ": " + std::to_string(a) + " allocations, " + std::to_string(b) + " buffers";
    }
  }
  MESSAGE("first flight: " << arrivals[0] << " of " << frames << " frames with an arrival; "
                           << first_outside << " allocations and " << first_outside_buffers
                           << " buffers outside them [" << first_listed << "]");
  MESSAGE("second flight: " << arrivals[1] << " of " << frames << " frames with an arrival, "
                            << at_arrivals << " allocations in them; " << outside
                            << " allocations and " << outside_buffers << " buffers outside them");
  // The runs' block over both flights and their warm-ups (`renderer::runs_summary`; F45).
  const JsonValue* runs = flown.summary.find("runs");
  REQUIRE_MESSAGE(runs != nullptr, "the summary has no runs block");
  const u64 drop_frames = count(*runs, "drop_frames");
  const u64 redraws = count(*runs, "redraws");
  MESSAGE("runs: capacity " << count(*runs, "capacity") << ", " << count(*runs, "drops_total")
                            << " entries dropped in " << drop_frames << " frames, " << redraws
                            << " redrawn, " << count(*runs, "deferred") << " steps waited ("
                            << count(*runs, "deferred_late") << " to the window's end)");
  CHECK(frames == k_frames);
  // The premise: tiles came and went in both flights, so the second is not a standing camera's.
  CHECK(arrivals[0] > 0);
  CHECK(arrivals[1] > 0);
  // And enough frames that are not arrivals to assert on (60 of 96 when it was written): a flight
  // whose every frame is an arrival would pass by construction.
  CHECK(frames - arrivals[1] >= frames / 2);
  CHECK_MESSAGE(outside == 0, listed << '\n' << flown.allocation_sites);
  CHECK(outside_buffers == 0);
  // F45: the first flight's too, and no frame reached the picture with a pair dropped (a dropping
  // attempt that was not drawn again; renderer.md, "The visible list's runs are sized by the
  // frame").
  CHECK_MESSAGE(first_outside == 0, first_listed);
  CHECK(first_outside_buffers == 0);
  CHECK(drop_frames == redraws);
}
#endif  // ENGINE_VIEW_TESTS_FLORA
#endif  // ENGINE_VIEW_WORLD

namespace {

constexpr u32 k_wall_panels = 6;
constexpr u32 k_ceiling_frames = 960;   // a flight's: room for the reads (T474, at the case)
constexpr u32 k_wall_image = 512;       // a whole chain is 349,552 bytes
constexpr f32 k_wall_spacing_m = 8.0f;  // from 3.9 m the frame is 6.8 m wide: one panel at a time

// A row of panels 2 m a side facing +z, `k_wall_spacing_m` apart along +x, each with a map of its
// own (their colours differ, so no two share a content key) whose corner an eighth across it wears:
// a panel's 47 pixels then read its 64 texels at level 0. Written as glTF into `tmp`, with a scene
// of it and a path that walks past every panel and back.
void write_panels(const test::TempDir& tmp) {
  std::string bin;
  const auto put = [&bin](const auto& v) {
    char bytes[sizeof(v)];
    std::memcpy(bytes, &v, sizeof(v));
    bin.append(bytes, sizeof(v));
  };
  const f32 positions[12] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const f32 m = 0.125f;
  const f32 uvs[8] = {0, m, m, m, m, 0, 0, 0};
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  for (const f32 v : positions)
    put(v);
  for (const f32 v : normals)
    put(v);
  for (const f32 v : uvs)
    put(v);
  for (const u16 v : indices)
    put(v);
  REQUIRE(io::write_file(tmp.file("panels.bin"), bin) == io::Status::Ok);
  std::string roots, nodes, meshes, materials, textures, images;
  for (u32 i = 0; i < k_wall_panels; ++i) {
    const std::string at = std::to_string(i);
    const std::string sep = i == 0 ? "" : ",";
    roots += sep + at;
    nodes += sep + R"({"mesh":)" + at + R"(,"translation":[)" +
             std::to_string(k_wall_spacing_m * static_cast<f32>(i)) + ",0,0]}";
    meshes += sep +
              R"({"primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},)"
              R"("indices":3,"material":)" +
              at + "}]}";
    materials += sep + R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":)" + at +
                 R"(},"metallicFactor":0,"roughnessFactor":1},"doubleSided":true})";
    textures += sep + R"({"source":)" + at + "}";
    images += sep + R"({"uri":"panel)" + at + R"(.png"})";
    Vector<u8> rgba(k_wall_image * k_wall_image * 4);
    for (u32 y = 0; y < k_wall_image; ++y) {
      for (u32 x = 0; x < k_wall_image; ++x) {
        u8* p = &rgba[(y * k_wall_image + x) * 4];
        p[0] = static_cast<u8>(x / 2);
        p[1] = static_cast<u8>(y / 2);
        p[2] = static_cast<u8>(40 * i);
        p[3] = 255;
      }
    }
    Vector<u8> png;
    REQUIRE(image::encode_png(k_wall_image, k_wall_image, 4,
                              std::span<const u8>(rgba.data(), rgba.size()), png));
    const std::string_view bytes(reinterpret_cast<const char*>(png.data()), png.size());
    REQUIRE(io::write_file(tmp.file("panel" + at + ".png"), bytes) == io::Status::Ok);
  }
  const std::string gltf =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[)" + roots + R"(]}],"nodes":[)" +
      nodes + R"(],"meshes":[)" + meshes + R"(],"materials":[)" + materials + R"(],"textures":[)" +
      textures + R"(],"images":[)" + images +
      R"(],"accessors":[)"
      R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
      R"("min":[-1,-1,0],"max":[1,1,0]},)"
      R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)"
      R"({"bufferView":3,"componentType":5123,"count":6,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":96,"byteLength":32},)"
      R"({"buffer":0,"byteOffset":128,"byteLength":12}],)"
      R"("buffers":[{"uri":"panels.bin","byteLength":140}]})";
  REQUIRE(io::write_file(tmp.file("panels.gltf"), gltf) == io::Status::Ok);
  REQUIRE(io::write_file(tmp.file("panels.json"),
                         R"({"format":"engine.scene.v1","name":"frame-loop-ceiling",)"
                         R"("meshes":[{"path":"panels.gltf"}],)"
                         R"("instances":[{"mesh":0,"translation":[0,0,0]}]})") == io::Status::Ok);
  const std::string last = std::to_string(k_wall_spacing_m * static_cast<f32>(k_wall_panels - 1));
  const std::string walk =
      R"({"format":"engine.camera-path.v1","name":"past-the-panels","fps":30,)"
      R"("keys":[{"time":0,"position":[0,0,3.9],"target":[0,0,0]},)"
      R"({"time":2,"position":[)" +
      last + R"(,0,3.9],"target":[)" + last +
      R"(,0,0]},{"time":4,"position":[0,0,3.9],"target":[0,0,0]}]})";
  REQUIRE(io::write_file(tmp.file("walk.json"), walk) == io::Status::Ok);
}

}  // namespace

// **A swap under a texture ceiling allocates nothing either** (roadmap W169; texture.md,
// "Stage 3: the bytes go back to the device", item 7). The scene is read whole and admits no tile
// in either flight, so its zero is the swaps' alone: what an admission allocates under a ceiling is
// W385's (item 8), held in the renderer's mesh_texture_tests.cpp and by no flight of a world yet.
// Six panels, each with a 512-texel map of its own, walked past and back under a 10 KiB ceiling
// with a hold of 0.05 s (three frames of the residency's clock): a panel out of view is trimmed to
// its floor and one that comes back is promoted, all along both flights, into chunks of 1 MiB. The
// first flight is the warm-up, as in the cases above; the second holds the rule with no exception:
// no engine allocation and no device buffer on the frame's thread, in the frames that trim, promote
// and move included. The premise is the flights' own account: textures did go and come back.
//
// **960 frames a flight, ten times `k_frames`** (roadmap T474, 2026-12-24). The levels a swap
// needs are read on a thread of their own, in wall time, and nothing paces the flight or waits for
// them. At 96 frames a panel in the middle of the walk was in view for 8 to 10 and a read took 5 to
// 8 (worked out from the counts, not timed), so a panel came back before its trim had landed, or
// left before its promotion had, and the swap was lost: 10 to 16 promotions a run, where reads that
// land at once give 20 and the check asks for 12. At 960 a panel in the middle of the walk is in
// view for about 80 frames, and the first panel for about 50 at each end of a flight. That is room
// and not a wait: a reader held off the processor for tens of frames would lose swaps again, and a
// frame that waits for the reads asked before it is T475.
//
// **A CTest test of its own**, `engine_view.frame_loop_ceiling`, beside `engine_view.frame_loop`,
// whose budget its cases fill: so its name does not begin with "frame loop", which is that test's
// filter. It needs nothing fetched and no generator.
TEST_CASE("ceiling frame loop: textures trimmed and promoted allocate nothing in a second flight" *
          doctest::skip()) {
  const test::TempDir tmp("engine_view_frame_loop_ceiling");
  write_panels(tmp);
  const Flown flown = fly(
      tmp, "panels under a ceiling", tmp.file("panels.json"), tmp.file("walk.json"),
      {"--tunable", "renderer.textures.ceiling_mib=0.01", "--tunable",
       "renderer.textures.hold_s=0.05", "--tunable", "renderer.textures.chunk_mib=1"},
      k_ceiling_frames);
  if (!flown.ran) return;
  const JsonValue* textures = flown.summary.find("textures");
  REQUIRE_MESSAGE(textures != nullptr, "the summary has no textures block");
  const u64 held = number(*textures, "bound_textures");
  if (held == 0) {
    MESSAGE("no texture is held by level here (no block compression on this device); skipped");
    return;
  }
  const u64 demotions = number(*textures, "residency_demotions");
  const u64 promotions = number(*textures, "bound_promotions");
  MESSAGE("over both flights " << demotions << " demotions and " << promotions << " promotions of "
                               << held << " textures");
  CHECK(held == k_wall_panels);
  // In each flight each panel leaves the view and comes back, once at the least. These are totals:
  // no record says which frames swapped.
  CHECK(demotions != ~u64{0});
  CHECK(demotions >= u64{k_repeats} * k_wall_panels);
  CHECK(promotions != ~u64{0});
  CHECK(promotions >= u64{k_repeats} * k_wall_panels);
  CHECK_MESSAGE(flown.allocations == 0, flown.first << '\n' << flown.allocation_sites);
  CHECK(flown.buffers == 0);
}

#endif  // ENGINE_VIEW_TESTS_DUNES
