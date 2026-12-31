// End to end: the `render.*` methods over the protocol, which is the Phase 1 exit criterion in
// docs/plan/10-roadmap-risks.md — "agents can capture and benchmark". One `engine-host --stdio`
// process carries the whole round trip, because a scene id lives in the host and `engine-cli`
// spawns a host per invocation; the stateless method, `render.compare`, is driven through
// engine-cli as well, so both paths are covered.
//
// The scene is the procedural heightfield, so the case needs no fixture, no sample asset, and no
// derived-data cache entry. On a machine with no GPU — which is every hosted CI runner — the
// first call comes back with error 1007 and the case records a skip, exactly as the engine-view
// suite skips on exit 3. That is what the distinct code is for.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <domain/gfx/test_profile.h>
#include <foundation/image/decode.h>
#if ENGINE_CLI_TESTS_SKY
#include <domain/sky/ephemeris.h>
#endif

#include <doctest/doctest.h>
#include <test_environment.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace engine;

namespace {

constexpr i32 k_render_unavailable = 1007;
constexpr i32 k_not_found = 1003;
constexpr i32 k_invalid_argument = 1004;

// One engine-host process fed a series of requests, so the scene a `render.load` leaves behind
// is still there for the calls after it.
// The built executables, or the bundle's copies of them (tests/support/test_paths.h).
const std::string& cli_exe() {
  static const std::string path = test::app_path(ENGINE_APP_PATH);
  return path;
}
const std::string& host_exe() {
  static const std::string path = test::app_path(ENGINE_HOST_PATH);
  return path;
}

struct Host {
  platform::Process process;
  u32 next_id = 1;
  bool ok = false;

  Host() {
    const std::string roots = test::scratch_root_spec();
    const std::string_view argv[4] = {host_exe(), "--stdio", "--root", roots};
    std::string error;
    if (!process.spawn(std::span<const std::string_view>(argv, 4), &error)) {
      FAIL("cannot spawn engine-host: " << error);
      return;
    }
    ok = true;
  }
  ~Host() {
    if (!ok) return;
    process.close_stdin();
    (void)process.wait();
  }

  // Sends one request and returns the parsed response object, which carries `result` or `error`.
  JsonValue call(std::string_view method, std::string_view params) {
    JsonValue response;
    std::string line = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                       ",\"method\":\"" + std::string(method) +
                       "\",\"params\":" + std::string(params) + "}\n";
    if (!process.write(line)) {
      FAIL("cannot write to engine-host");
      return response;
    }
    std::string text;
    if (!process.read_line(text)) {
      FAIL("engine-host closed the connection");
      return response;
    }
    REQUIRE_MESSAGE(parse_json(text, response).ok, text);
    return response;
  }
};

// The error code of a response, or 0 when it carries a result.
i32 error_code(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  if (error == nullptr) return 0;
  const JsonValue* code = error->find("code");
  i64 value = -1;
  if (code == nullptr || !code->get_i64(value)) return -1;
  return static_cast<i32>(value);
}

std::string error_message(const JsonValue& response) {
  const JsonValue* error = response.find("error");
  if (error == nullptr) return {};
  const JsonValue* message = error->find("message");
  return message != nullptr ? std::string(message->as_string()) : std::string();
}

const JsonValue& result_of(const JsonValue& response) {
  const JsonValue* result = response.find("result");
  REQUIRE_MESSAGE(result != nullptr, error_message(response));
  return *result;
}

u64 number(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  u64 out = 0;
  return value != nullptr && value->get_u64(out) ? out : ~u64{0};
}

std::string text(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  std::string_view out;
  return value != nullptr && value->get_string(out) ? std::string(out) : std::string();
}

f64 real(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  f64 out = -1.0;
  return value != nullptr && value->get_f64(out) ? out : -1.0;
}

// A `file://` URI back to a native path, so the test can look at what the host wrote.
std::string path_of_uri(std::string_view uri) {
  std::string_view rest = uri;
  if (rest.starts_with("file:///")) {
    rest.remove_prefix(8);
    // A Windows URI is file:///C:/...; a POSIX one is file:///home/... and keeps its slash.
    if (rest.size() > 1 && rest[1] == ':') return std::string(rest);
    return "/" + std::string(rest);
  }
  if (rest.starts_with("file://")) rest.remove_prefix(7);
  return std::string(rest);
}

std::string uri_at(const JsonValue& files, const char* channel) {
  const JsonValue* value = files.find(channel);
  std::string_view out;
  return value != nullptr && value->get_string(out) ? path_of_uri(out) : std::string();
}

// The path `render.load` resolves `"raster":"hw"` to on the adapter the host opened, as that
// adapter's own report predicts it: the mesh path where the VK_EXT_mesh_shader row passes, the
// vertex-shader baseline tier where it does not (ADR-0024). Asked of `gpu.adapters` rather than
// assumed, because the assumption is what the first GPU run on a Pascal card broke: every machine
// this case had run on until then had mesh shaders, and the host was right to answer "vertex".
//
// **Less what a test's device profile removes** (roadmap R193): under `ENGINE_GFX_TEST_DEVICE` the
// host opens the adapter without the profile's rows (gfx/test_profile.h), while `gpu.adapters`
// goes on reporting the card as it is, so the profile's absences are taken off the report here by
// the function the host takes them off its device with.
std::string expected_hw_raster(Host& host, const std::string& adapter) {
  const gfx::DeviceOverrides profile =
      gfx::test_profile_overrides(test::detail::environment(gfx::k_test_device_env));
  for (const std::string& row : profile.absent) {
    if (row == "VK_EXT_mesh_shader") return "vertex";
  }
  const JsonValue response = host.call("gpu.adapters", "{}");
  const JsonValue* adapters = result_of(response).find("adapters");
  REQUIRE(adapters != nullptr);
  for (usize a = 0; a < adapters->size(); ++a) {
    const JsonValue& info = (*adapters)[a];
    if (text(info, "name") != adapter) continue;
    const JsonValue* rows = info.find("requirements");
    REQUIRE(rows != nullptr);
    for (usize r = 0; r < rows->size(); ++r) {
      const JsonValue& row = (*rows)[r];
      if (text(row, "name") != "VK_EXT_mesh_shader") continue;
      bool pass = false;
      const JsonValue* value = row.find("pass");
      REQUIRE((value != nullptr && value->get_bool(pass)));
      return pass ? "hw" : "vertex";
    }
    FAIL("gpu.adapters has no VK_EXT_mesh_shader row for " << adapter);
  }
  FAIL("the adapter render.load named, " << adapter << ", is not in gpu.adapters");
  return {};
}

}  // namespace

TEST_CASE("render: a tiny RT budget reports the accounted caster decision at load") {
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded =
      host.call("render.load", R"({"grid":257,"grid_instances":3,"settings":{"raster":"hw",)"
                               R"("shadows":"rt","shadow_casters":true,"rt_budget_mib":1}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("traced render.load unavailable here: " << error_message(loaded));
    return;
  }
  const JsonValue& info = result_of(loaded);
  bool casters = false;
  REQUIRE(info.find("shadow_casters") != nullptr);
  REQUIRE(info.find("shadow_casters")->get_bool(casters));
  CHECK(casters);  // memory capacity does not change the account's geometry-index bound
  const auto* pairs = info.find("pair_breakdown");
  REQUIRE(pairs != nullptr);
  CHECK(number(*pairs, "pair_count") == number(info, "pairs"));
  CHECK(number(*pairs, "admission_eligible_pairs") == number(info, "pairs"));
  CHECK(number(*pairs, "tail_live_pairs") == 0);
  const std::string id = text(info, "scene");
  const JsonValue bench = host.call(
      "render.benchmark", "{\"scene\":\"" + id + "\",\"width\":64,\"height\":64,\"frames\":2}");
  CHECK(text(result_of(bench), "shadows") == "rt");
  const auto* stats = result_of(bench).find("stats");
  REQUIRE(stats != nullptr);
  const auto* rt = stats->find("rt");
  REQUIRE(rt != nullptr);
  const u64 device_limit = number(*rt, "geometry_index_limit");
  const u64 clusters = number(info, "clusters");
  REQUIRE(clusters > 0);
  // A surround's eligible bound can exceed the real device limit while its immutable prefix
  // still fits visibility. The lazy load exercises final admission without allocating that
  // large scene on the GPU. The 1 MiB budget remains deliberately tiny, but is not the cause.
  const u64 side = static_cast<u64>(std::sqrt(static_cast<f64>(device_limit + 1) /
                                              (3.0 * static_cast<f64>(clusters)))) +
                   1;
  if (side > 64 || side * side * clusters > (1u << 24)) {
    MESSAGE("device index space is too wide to force caster fallback within visibility");
    return;
  }
  const JsonValue forced = host.call(
      "render.load", "{\"grid\":257,\"grid_instances\":" + std::to_string(side) +
                         ",\"settings\":{\"raster\":\"hw\",\"views\":\"surround3\","
                         "\"shadows\":\"rt\",\"shadow_casters\":true,\"rt_budget_mib\":1}}");
  const JsonValue& final = result_of(forced);
  REQUIRE(final.find("shadow_casters") != nullptr);
  REQUIRE(final.find("shadow_casters")->get_bool(casters));
  CHECK_FALSE(casters);
  CHECK(text(final, "shadows") == "rt");
  const auto* accounted = final.find("pair_breakdown");
  REQUIRE(accounted != nullptr);
  CHECK(number(*accounted, "admission_eligible_pairs") * 3 - 1 > device_limit);
}
TEST_CASE("render: load, capture, benchmark, and compare over the protocol") {
  const test::TempDir tmp("engine_render_cli");
  const std::string out_dir = tmp.path();

  Host host;
  REQUIRE(host.ok);

  // The heightfield: no mesh file, no sample asset, no cache entry.
  const JsonValue loaded = host.call("render.load", R"({"grid":33,"settings":{"raster":"hw"}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const JsonValue& scene = result_of(loaded);
  const std::string id = text(scene, "scene");
  CHECK(id == "scene1");
  CHECK(number(scene, "instances") == 1);
  CHECK(number(scene, "meshes") == 1);
  CHECK(number(scene, "triangles") == 32 * 32 * 2);
  CHECK(number(scene, "clusters") > 0);
  CHECK(number(scene, "pairs") == number(scene, "clusters"));
  CHECK(number(scene, "leaf_clusters") > 0);
  CHECK(text(scene, "mesh_cache") == "none");  // the heightfield is built, never cached
  CHECK(!text(scene, "adapter").empty());
  // What ran, not what was asked for: "hw" on a device with mesh shaders, "vertex" without.
  const std::string raster = expected_hw_raster(host, text(scene, "adapter"));
  MESSAGE("render.load resolved raster \"hw\" to \"" << text(scene, "raster") << "\" on "
                                                     << text(scene, "adapter"));
  CHECK(text(scene, "raster") == raster);
  CHECK(scene.find("center") != nullptr);
  CHECK(scene.find("radius") != nullptr);

  // Every channel at once. The capture writes five files: the picture, the id buffer and its
  // header, the depth map, and the normals.
  const JsonValue captured =
      host.call("render.capture", "{\"scene\":\"" + id +
                                      "\",\"orbit\":{\"distance\":22},\"width\":160,\"height\":120,"
                                      "\"channels\":[\"color\",\"ids\",\"depth\",\"normals\"],"
                                      "\"out_dir\":\"" +
                                      out_dir + "\",\"name\":\"shot\"}");
  const JsonValue& shot = result_of(captured);
  CHECK(number(shot, "width") == 160);
  CHECK(number(shot, "height") == 120);
  CHECK(number(shot, "covered") > 0);
  const JsonValue* files = shot.find("files");
  REQUIRE(files != nullptr);
  for (const char* channel : {"color", "ids", "ids_header", "depth", "normals"}) {
    const std::string native = uri_at(*files, channel);
    REQUIRE_MESSAGE(!native.empty(), channel);
    CHECK_MESSAGE(std::filesystem::exists(native), native);
  }
  // Three u32 per pixel, and the header the id buffer is read with says exactly that.
  const std::string ids = uri_at(*files, "ids");
  CHECK(std::filesystem::file_size(ids) == std::uintmax_t{160} * 120 * 3 * 4);
  const std::string header = text(shot, "ids_header");
  CHECK(header.find("\"words_per_pixel\":3") != std::string::npos);
  CHECK(header.find("\"channels\":[\"instance\",\"cluster\",\"triangle\"]") != std::string::npos);
  CHECK(header.find("\"empty\":4294967295") != std::string::npos);
  const JsonValue* capture_stats = shot.find("stats");
  REQUIRE(capture_stats != nullptr);
  CHECK(number(*capture_stats, "visible_pairs") > 0);

  // A benchmark of the same scene at a different size reuses the loaded mesh and reports GPU
  // milliseconds per pass from the timers, not from a CPU clock.
  const JsonValue benchmarked = host.call(
      "render.benchmark", "{\"scene\":\"" + id + "\",\"width\":320,\"height\":240,\"frames\":12}");
  const JsonValue& bench = result_of(benchmarked);
  CHECK(number(bench, "width") == 320);
  CHECK(number(bench, "height") == 240);
  CHECK(text(bench, "raster") == raster);
  const JsonValue* stats = bench.find("stats");
  REQUIRE(stats != nullptr);
  CHECK(number(*stats, "frames") == 12);
  CHECK(number(*stats, "visible_pairs") > 0);
  CHECK(number(*stats, "visible_min") == number(*stats, "visible_pairs"));  // a still camera
  const JsonValue* gpu = stats->find("gpu_ms");
  REQUIRE(gpu != nullptr);
  CHECK(number(*gpu, "frames") > 0);  // timestamps came back for all but the frames in flight
  for (const char* pass :
       {"cull", "hw", "sw", "hiz", "resolve", "rt", "clas", "deform", "trace", "total"}) {
    REQUIRE_MESSAGE(gpu->find(pass) != nullptr, pass);
  }

  // The capture against itself: identical, so the PSNR is null rather than a very large number.
  const std::string color = uri_at(*files, "color");
  const JsonValue compared =
      host.call("render.compare", "{\"a\":\"" + color + "\",\"b\":\"" + color + "\"}");
  const JsonValue& metrics = result_of(compared);
  CHECK(number(metrics, "width") == 160);
  REQUIRE(metrics.find("identical") != nullptr);
  CHECK(metrics.find("identical")->as_bool());
  REQUIRE(metrics.find("psnr") != nullptr);
  CHECK(metrics.find("psnr")->is_null());
  CHECK(real(metrics, "ssim") == doctest::Approx(1.0));
  CHECK(real(metrics, "flip_mean") == doctest::Approx(0.0));

  // The error paths a client has to tell apart: a scene that is not there, a spelling neither
  // host knows, and a channel that does not exist.
  CHECK(error_code(host.call("render.capture", R"({"scene":"nope"})")) == k_not_found);
  CHECK(error_code(host.call("render.load", R"({"settings":{"raster":"quantum"}})")) ==
        k_invalid_argument);
  CHECK(error_code(
            host.call("render.capture", "{\"scene\":\"" + id + "\",\"channels\":[\"albedo\"]}")) ==
        k_invalid_argument);
  CHECK(error_code(host.call("render.load", R"({"mesh":"a.gltf","scene":"b.json"})")) ==
        k_invalid_argument);
}

// Geometry streaming over the protocol (docs/plan/04-renderer.md §4.9, docs/subsystems/apps.md
// "Streaming pages at run time"). Two things are being checked, and the second is the one that
// matters: that `stats.stream` comes back coherent, and that a per-call `settings` block turning
// streaming *off* produces an empty one — which is what says the additive schema field is reaching
// the renderer rather than being decoded into a struct nobody reads.
//
// The heightfield again, so the case needs no fixture; `page_bytes` is what makes it a streaming
// scene at all, since the heightfield is not paged unless someone asks. 16 KiB instead of the
// 128 KiB default so that a few hundred kilobytes of payload become dozens of pages rather than
// three. Small frames and few of them, because this measures nothing — the picture converging is
// the whole assertion.
TEST_CASE("render: geometry streaming over the protocol") {
  Host host;
  REQUIRE(host.ok);

  // A budget under the scene's page bytes on purpose: it is the one number whose unit differs
  // between the wire (MiB) and the renderer (bytes), so a budget that came back unclamped is the
  // proof the conversion happened. The default grid is big enough for 1 MiB to bite.
  constexpr u64 k_budget_bytes = u64{1} * 1024 * 1024;
  const JsonValue loaded =
      host.call("render.load", R"({"grid":257,"page_bytes":16384,)"
                               R"("settings":{"raster":"hw","stream":true,"page_budget_mib":1}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");

  // Enough frames for the feedback round trip to run its course: a frame's page requests are read
  // back when its slot comes around, and the upload budget lets a couple of pages through a frame.
  const JsonValue benchmarked = host.call(
      "render.benchmark", "{\"scene\":\"" + id + "\",\"width\":320,\"height\":240,\"frames\":60}");
  const JsonValue& bench = result_of(benchmarked);
  const JsonValue* stats = bench.find("stats");
  REQUIRE(stats != nullptr);
  const JsonValue* stream = stats->find("stream");
  REQUIRE(stream != nullptr);
  CHECK(number(*stream, "pages_total") > 0);
  CHECK(number(*stream, "pages_resident") > 0);
  CHECK(number(*stream, "pages_resident") <= number(*stream, "pages_total"));
  CHECK(number(*stream, "pages_pinned") > 0);  // the root pages, resident from the first frame
  CHECK(number(*stream, "page_slots") > 0);
  CHECK(number(*stream, "uploads") > 0);
  CHECK(number(*stream, "uploads_bytes") > 0);
  CHECK(number(*stream, "requests") > 0);
  CHECK(number(*stream, "page_bytes") > k_budget_bytes);  // the budget is a fraction of the scene
  CHECK(number(*stream, "budget_bytes") == k_budget_bytes);  // MiB on the wire, bytes in here
  CHECK(number(*stream, "resident_bytes") <= number(*stream, "page_bytes"));
  // The heightfield is built, never written to a container, so its pages can only come out of the
  // loaded scene in host memory: no file source, and the three file counters stay at zero.
  CHECK(text(*stream, "source") == "host");
  CHECK(number(*stream, "file_reads") == 0);
  CHECK(number(*stream, "file_bytes") == 0);
  CHECK(number(*stream, "host_bytes_freed") == 0);
  CHECK(number(*stats, "visible_pairs") > 0);  // and the frame still drew

  // The same scene with streaming turned off for this call alone: the GPU scene is rebuilt whole
  // and there is no residency at all. `pages_total == 0` is the documented way to tell the two
  // apart without testing for the block, and it is only reachable if `stream` travelled.
  const JsonValue plain =
      host.call("render.benchmark", "{\"scene\":\"" + id +
                                        "\",\"width\":320,\"height\":240,\"frames\":12,"
                                        "\"settings\":{\"raster\":\"hw\",\"stream\":false}}");
  const JsonValue* plain_stats = result_of(plain).find("stats");
  REQUIRE(plain_stats != nullptr);
  const JsonValue* plain_stream = plain_stats->find("stream");
  REQUIRE(plain_stream != nullptr);
  CHECK(number(*plain_stream, "pages_total") == 0);
  CHECK(number(*plain_stream, "pages_resident") == 0);
  CHECK(number(*plain_stream, "uploads") == 0);
  CHECK(number(*plain_stream, "page_bytes") == 0);
  CHECK(number(*plain_stats, "visible_pairs") > 0);  // still the same picture's worth of pairs

  // `page_bytes` is bounded like the other load parameters: a page too small to hold a cluster is
  // a typo, not a request.
  CHECK(error_code(host.call("render.load", R"({"grid":33,"page_bytes":7})")) ==
        k_invalid_argument);
  CHECK(error_code(host.call("render.load",
                             R"({"grid":33,"settings":{"upload_budget_kib":4294967295}})")) ==
        k_invalid_argument);
}

// `render.evaluate` and the reference integrator of `render.capture` (docs/plan/04-renderer.md
// §4.8, docs/subsystems/renderer.md "Reference renderer"). They need a device that can build and
// trace the frame's cluster acceleration structures — VK_NV_cluster_acceleration_structure and
// VK_KHR_ray_query both — which the hosted runners have not and the baseline tier machines have
// not either (the TITAN Xp has neither), so both come back 1007 there and the case records a skip
// whose message is the host's refusal, which names the missing extensions in the words of the
// adapter's own verdict. Everything before the reference capture still runs there.
TEST_CASE("render: the reference integrator and the evaluate loop over the protocol") {
  const test::TempDir tmp("engine_render_reference");
  const std::string out_dir = tmp.path();

  Host host;
  REQUIRE(host.ok);
  // `shadows` left at auto: on a device with cluster acceleration structures that is what turns
  // the chain on, and the reference traces exactly the structures that chain builds.
  const JsonValue loaded = host.call("render.load", R"({"grid":33,"settings":{"raster":"hw"}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");

  // A reference capture writes the same file a real-time one does, so a caller comparing the two
  // needs no second code path.
  const JsonValue captured = host.call(
      "render.capture", "{\"scene\":\"" + id +
                            "\",\"orbit\":{\"distance\":22},\"width\":96,\"height\":96,"
                            "\"integrator\":\"reference\",\"reference\":{\"spp\":32,\"batch\":16},"
                            "\"out_dir\":\"" +
                            out_dir + "\",\"name\":\"ref\"}");
  if (error_code(captured) == k_render_unavailable) {
    const std::string refusal = error_message(captured);
    MESSAGE("reference integrator unavailable here: " << refusal);
    // The refusal names what the device lacks, rather than "one or the other".
    CHECK((refusal.find("no VK_KHR_ray_query") != std::string::npos ||
           refusal.find("no VK_NV_cluster_acceleration_structure") != std::string::npos ||
           refusal.find("no VK_KHR_acceleration_structure") != std::string::npos));
    return;
  }
  const JsonValue& shot = result_of(captured);
  CHECK(text(shot, "integrator") == "reference");
  CHECK(number(shot, "samples") == 32);
  CHECK(number(shot, "width") == 96);
  CHECK(real(shot, "seconds") > 0.0);
  const JsonValue* shot_files = shot.find("files");
  REQUIRE(shot_files != nullptr);
  CHECK(std::filesystem::exists(uri_at(*shot_files, "color")));
  // A path tracer writes no visibility buffer, so there is nothing to read an id out of.
  CHECK(error_code(host.call(
            "render.capture",
            "{\"scene\":\"" + id + "\",\"integrator\":\"reference\",\"channels\":[\"ids\"]}")) ==
        k_invalid_argument);
  CHECK(error_code(
            host.call("render.capture", "{\"scene\":\"" + id + "\",\"integrator\":\"quantum\"}")) ==
        k_invalid_argument);

  // And the loop in one call: both pictures, the heat map, and the numbers.
  const JsonValue evaluated =
      host.call("render.evaluate", "{\"scene\":\"" + id +
                                       "\",\"orbit\":{\"distance\":22},\"width\":96,\"height\":96,"
                                       "\"reference\":{\"spp\":32,\"batch\":16},\"out_dir\":\"" +
                                       out_dir + "\",\"name\":\"eval\"}");
  const JsonValue& evaluation = result_of(evaluated);
  CHECK(number(evaluation, "width") == 96);
  CHECK(number(evaluation, "samples") == 32);
  CHECK(real(evaluation, "reference_seconds") > 0.0);
  CHECK(real(evaluation, "realtime_seconds") > 0.0);
  CHECK(real(evaluation, "metrics_ms") > 0.0);
  const JsonValue* files = evaluation.find("files");
  REQUIRE(files != nullptr);
  for (const char* channel : {"realtime", "reference", "flip", "reference_direct", "flip_direct"}) {
    const std::string path = uri_at(*files, channel);
    INFO("channel ", channel);
    CHECK(!path.empty());
    CHECK(std::filesystem::exists(path));
  }
  // The gate's own numbers, and the split the report rests on: a comparison against the full
  // reference and one against the reference at a single bounce.
  const JsonValue* full = evaluation.find("full");
  REQUIRE(full != nullptr);
  CHECK(real(*full, "flip_mean") >= 0.0);
  CHECK(real(*full, "ssim") > 0.0);
  const JsonValue* direct = evaluation.find("direct");
  REQUIRE(direct != nullptr);
  CHECK(real(*direct, "flip_mean") >= 0.0);
  CHECK(evaluation.find("stats") != nullptr);
  CHECK(evaluation.find("machine_state") != nullptr);

  CHECK(error_code(host.call("render.evaluate", R"({"scene":"nope"})")) == k_not_found);
  CHECK(error_code(
            host.call("render.evaluate", "{\"scene\":\"" + id + "\",\"reference\":{\"spp\":0}}")) ==
        k_invalid_argument);
}

// A flythrough over the protocol (docs/plan/09-testing-profiling.md §9.4): a scene file with a
// terrain and nothing else, a camera path whose keys hold a height above that terrain, and
// `render.benchmark` flying it twice. The result carries the same summary `engine-view
// --benchmark` ends its .jsonl with: the frame count the path asked for, the percentiles per pass,
// the hashes that name what was measured, and whether both repeats drew the same pairs.
TEST_CASE("render: a camera path flown over the protocol") {
  const test::TempDir tmp("engine_render_flythrough");
  const std::string scene_file = tmp.file("scene.json");
  const std::string path_file = tmp.file("path.json");
  {
    std::ofstream out(scene_file);
    out << R"({"format":"engine.scene.v1","name":"dunes","terrain":{"size":33,"extent":40,)"
        << R"("seed":5,"ridges":[{"from":[-30,0],"to":[30,0],"height":8,"width":8}]}})";
  }
  {
    std::ofstream out(path_file);
    out << R"({"format":"engine.camera-path.v1","name":"rise","fps":10,"keys":[)"
        << R"({"time":0,"position":[0,2,30],"ground":true,"target":[0,0,-20]},)"
        << R"({"time":1,"position":[0,20,10],"target":[0,0,-20]}],)"
        << R"("markers":[{"frame":10,"name":"top"}]})";
  }
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded =
      host.call("render.load", R"({"scene":")" + scene_file + R"(","ddc":")" + tmp.file("ddc") +
                                   R"(","settings":{"shadows":"off"}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");
  const JsonValue flown = host.call(
      "render.benchmark", R"({"scene":")" + id + R"(","width":160,"height":90,"camera_path":")" +
                              path_file + R"(","repeats":2,"warmup":2})");
  const JsonValue& bench = result_of(flown);
  const JsonValue* summary = bench.find("flythrough");
  REQUIRE(summary != nullptr);
  CHECK(text(*summary, "format") == "engine.flythrough.v1");
  CHECK(text(*summary, "scene") == "dunes");
  CHECK(text(*summary, "path") == "rise");
  CHECK(text(*summary, "path_hash").size() == 16);
  CHECK(text(*summary, "identity").size() == 16);
  CHECK(number(*summary, "frames") == 11);  // one second at 10 fps, both ends
  CHECK(number(*summary, "repeats") == 2);
  bool deterministic = false;
  REQUIRE((summary->find("deterministic") != nullptr &&
           summary->find("deterministic")->get_bool(deterministic)));
  CHECK(deterministic);
  const JsonValue* gpu = summary->find("gpu_ms");
  REQUIRE(gpu != nullptr);
  const JsonValue* total = gpu->find("total");
  REQUIRE(total != nullptr);
  CHECK(real(*total, "median") > 0.0);
  CHECK(real(*total, "p99") >= real(*total, "median"));
  // The run's own means carry every bucket the summary does (R258): the summary's `gpu_ms` has one
  // field per `engine.scene.PassMs` bucket, and `stats.gpu_ms` the same names and `frames` beside
  // them, all from the renderer's pass list. Until R258 it had fourteen hand-picked ones.
  const JsonValue* run_stats = bench.find("stats");
  REQUIRE(run_stats != nullptr);
  const JsonValue* run_gpu = run_stats->find("gpu_ms");
  REQUIRE(run_gpu != nullptr);
  REQUIRE(run_gpu->find("frames") != nullptr);
  CHECK(number(*run_gpu, "frames") > 0);
  REQUIRE(gpu->is_object());
  for (u32 i = 0; i < gpu->as_object().size(); ++i) {
    const std::string& pass = gpu->as_object().key_at(i);
    const JsonValue* ms = run_gpu->find(pass);
    REQUIRE_MESSAGE(ms != nullptr, pass);
    f64 value = 0.0;
    CHECK_MESSAGE(ms->get_f64(value), pass);
    // Filled, not only named: a bucket some flown frame timed is in the run's mean too.
    if (real(gpu->as_object().value_at(i), "max") > 0.0) CHECK_MESSAGE(value > 0.0, pass);
  }
  CHECK(run_gpu->size() == gpu->size() + 1);  // and nothing but the buckets and `frames`
  CHECK(real(*run_gpu, "total") > 0.0);
  const JsonValue* markers = summary->find("markers");
  REQUIRE(markers != nullptr);
  REQUIRE(markers->size() == 1);
  CHECK(number((*markers)[0], "frame") == 10);

  // A path that asks for heights above a terrain the scene does not have is refused.
  const JsonValue refused = host.call("render.load", R"({"grid":17,"settings":{"shadows":"off"}})");
  const std::string heightfield = text(result_of(refused), "scene");
  const JsonValue no_ground =
      host.call("render.benchmark",
                R"({"scene":")" + heightfield + R"(","camera_path":")" + path_file + R"("})");
  CHECK(error_code(no_ground) != 0);
  CHECK(error_message(no_ground).find("terrain") != std::string::npos);
}

// `render.unload` and `render.scenes` with no scene at all, which is every machine's case: an id
// the host never handed out is 1003 like any missing scene, and listing opens no device — the
// adapter is empty and the memory figures null, not zero, because nothing was asked of a GPU.
TEST_CASE("render: unload and scenes answer on a machine with or without a GPU") {
  Host host;
  REQUIRE(host.ok);
  const JsonValue listed = host.call("render.scenes", "{}");
  const JsonValue& scenes = result_of(listed);
  REQUIRE(scenes.find("scenes") != nullptr);
  CHECK(scenes.find("scenes")->size() == 0);
  CHECK(text(scenes, "adapter").empty());
  REQUIRE(scenes.find("gpu_used_bytes") != nullptr);
  CHECK(scenes.find("gpu_used_bytes")->is_null());
  CHECK(number(scenes, "host_heap_bytes") > 0);

  const JsonValue unknown = host.call("render.unload", R"({"scene":"scene1"})");
  CHECK(error_code(unknown) == k_not_found);
  // Never handed out, so not "unloaded": the message says only that there is no such scene.
  CHECK(error_message(unknown).find("unloaded") == std::string::npos);
  CHECK(error_code(host.call("render.unload", "{}")) == k_not_found);
  CHECK(error_code(host.call("render.unload", R"({"scene":5})")) == -32602);
}

// protocol.md, "Two bounds a render call's parameters keep" (roadmap A70 (4), from the outside
// review of 2026-11-29): a capture's `frame` drew that many frames of a time-lapse first with the
// host's lock held, and a benchmark's `warmup_seconds` was turned into nanoseconds unchecked. Both
// are refused before the host looks for the scene, so on every machine, with no device and no
// scene: the scene named here was never loaded, and the bound answers before that is found out.
TEST_CASE("render: a capture's frame and a benchmark's warm-up are bounded before any scene") {
  Host host;
  REQUIRE(host.ok);
  const JsonValue late = host.call("render.capture", R"({"scene":"scene1","frame":1099511627776})");
  CHECK(error_code(late) == k_invalid_argument);
  CHECK(error_message(late).find("frame") != std::string::npos);
  // The bound itself is a frame a capture may name: past the check, the missing scene answers.
  CHECK(error_code(host.call("render.capture", R"({"scene":"scene1","frame":100000})")) ==
        k_not_found);
  // Finite but past what nanoseconds hold, past the bound, and below zero.
  for (const char* seconds : {"1e12", "1e300", "600.5", "-1"}) {
    const JsonValue refused = host.call(
        "render.benchmark", std::string(R"({"scene":"scene1","warmup_seconds":)") + seconds + "}");
    CHECK_MESSAGE(error_code(refused) == k_invalid_argument, seconds);
    CHECK(error_message(refused).find("warmup_seconds") != std::string::npos);
  }
  CHECK(error_code(host.call("render.benchmark", R"({"scene":"scene1","warmup_seconds":600})")) ==
        k_not_found);
}

// Loading, drawing and unloading, where there is a GPU (docs/subsystems/apps.md, "Scenes"). What
// is checked is what unload is for: the id is dead afterwards — a capture of it, a benchmark of it
// and a second unload are all 1003, with a message that says it was unloaded — and the memory goes.
//
// **Which memory, measured how.** The host heap is the engine allocator's own count, so it drops
// back to within a little of what it was before the load (the log ring and the dispatcher's buffers
// are the little). The device memory is the driver's figure for this process
// (VK_EXT_memory_budget), which counts the allocator's *blocks*, not its allocations: a scene whose
// buffers fit in blocks an earlier scene opened moves it by nothing, in either direction. So the
// scene here is drawn at 7680x4320 — one benchmark frame, nothing read back — whose screen-sized
// targets are large enough to be allocations of their own: the figure rises by hundreds of MiB with
// the scene and falls back when it is unloaded. The bound is "at least three quarters of what the
// load added came back", because the allocator may keep an emptied block for its next allocation;
// measured on the RTX 5090 the figure went from 137.7 MB to 849.4 MB and back to 139.5 MB. And
// nothing leaks: a second cycle of the same scene ends at no more than the first one did.
TEST_CASE("render: progress says where a load is, and after it the load's own record") {
  // roadmap W79 (protocol.md, `render.progress`): before any load nothing is followed; after one,
  // the record is that load's — both stages done, both milestones in their order, the fraction 1.
  Host host;
  REQUIRE(host.ok);
  const JsonValue before = result_of(host.call("render.progress", "{}"));
  REQUIRE(before.find("active") != nullptr);
  CHECK(before.find("done") != nullptr);
  const JsonValue loaded = host.call("render.load", R"({"grid":33,"settings":{"shadows":"off"}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  (void)result_of(loaded);
  const JsonValue after = result_of(host.call("render.progress", "{}"));
  bool done = false;
  REQUIRE(after.find("done") != nullptr);
  REQUIRE(after.find("done")->get_bool(done));
  CHECK(done);
  CHECK(number(after, "fraction") == 1.0);
  CHECK(number(after, "stages_expected") == 2.0);
  CHECK(number(after, "stages_done") == 2.0);
  CHECK(text(after, "stage") == "load scene");
  const JsonValue* milestones = after.find("milestones");
  REQUIRE(milestones != nullptr);
  REQUIRE(milestones->size() == 2);
  std::string_view first;
  std::string_view second;
  CHECK(((*milestones)[0].get_string(first) && first == "scene_read"));
  CHECK(((*milestones)[1].get_string(second) && second == "scene_loaded"));
  CHECK(number(after, "sequence") > number(before, "sequence"));
}

TEST_CASE("render: unload releases a scene and scenes lists what the host holds") {
  const test::TempDir tmp("engine_render_unload");
  const std::string out_dir = tmp.path();
  Host host;
  REQUIRE(host.ok);

  // A small scene first, drawn, so the device is open and every figure below is measured with it.
  const JsonValue first = host.call("render.load", R"({"grid":33,"settings":{"shadows":"off"}})");
  if (error_code(first) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(first));
    return;
  }
  const std::string small = text(result_of(first), "scene");
  const auto capture = [&](const std::string& id) {
    return host.call("render.capture", "{\"scene\":\"" + id +
                                           "\",\"width\":320,\"height\":240,\"out_dir\":\"" +
                                           out_dir + "\",\"name\":\"" + id + "\"}");
  };
  result_of(capture(small));

  // What the host holds, and what memory it takes to hold it.
  struct Held {
    usize scenes = 0;
    u64 heap = 0;
    std::optional<u64> gpu;
  };
  const auto held = [&]() {
    const JsonValue response = host.call("render.scenes", "{}");
    const JsonValue& r = result_of(response);
    Held h;
    h.scenes = r.find("scenes") != nullptr ? r.find("scenes")->size() : 0;
    h.heap = number(r, "host_heap_bytes");
    u64 gpu = 0;
    if (const JsonValue* v = r.find("gpu_used_bytes"); v != nullptr && v->get_u64(gpu)) h.gpu = gpu;
    return h;
  };
  const Held before = held();
  CHECK(before.scenes == 1);

  // The listing says where each scene came from and whether it has been drawn.
  {
    const JsonValue response = host.call("render.scenes", "{}");
    const JsonValue& r = result_of(response);
    const JsonValue& entry = (*r.find("scenes"))[0];
    CHECK(text(entry, "scene") == small);
    CHECK(text(entry, "kind") == "procedural");
    CHECK(text(entry, "source") == "heightfield, grid 33");
    CHECK(number(entry, "triangles") == 32 * 32 * 2);
    CHECK(entry.find("built")->as_bool());
    CHECK(number(entry, "width") == 320);
    CHECK_FALSE(text(r, "adapter").empty());
  }

  // One cycle: load, draw one 8K frame, look, unload.
  const auto cycle = [&](Held& peak, JsonValue& unloaded) {
    const JsonValue loaded =
        host.call("render.load", R"({"grid":257,"settings":{"shadows":"off"}})");
    const std::string id = text(result_of(loaded), "scene");
    const JsonValue drawn =
        host.call("render.benchmark",
                  "{\"scene\":\"" + id + "\",\"width\":7680,\"height\":4320,\"frames\":1}");
    result_of(drawn);
    peak = held();
    const JsonValue response = host.call("render.unload", "{\"scene\":\"" + id + "\"}");
    unloaded = result_of(response);
    return id;
  };
  Held peak1;
  JsonValue unload1;
  const std::string big = cycle(peak1, unload1);
  CHECK(peak1.scenes == 2);
  CHECK(peak1.heap > before.heap + 1024 * 1024);  // 131,072 triangles' clusters and LOD graph
  CHECK(text(unload1, "scene") == big);
  CHECK(number(unload1, "triangles") == 256 * 256 * 2);
  CHECK(unload1.find("gpu_scene")->as_bool());
  CHECK_FALSE(unload1.find("reference")->as_bool());
  CHECK(number(unload1, "scenes_left") == 1);
  // The host arrays went: back to within a little of before the load, far below the peak.
  const u64 heap_after = number(unload1, "host_heap_bytes_after");
  CHECK(number(unload1, "host_heap_bytes_before") > heap_after + 1024 * 1024);
  CHECK(heap_after < before.heap + 256 * 1024);
  const Held after1 = held();
  CHECK(after1.scenes == 1);

  // The id names nothing now, and the error says it once did.
  const JsonValue dead = capture(big);
  CHECK(error_code(dead) == k_not_found);
  CHECK(error_message(dead).find("unloaded") != std::string::npos);
  CHECK(error_code(host.call("render.unload", "{\"scene\":\"" + big + "\"}")) == k_not_found);
  CHECK(error_code(host.call("render.benchmark", "{\"scene\":\"" + big + "\"}")) == k_not_found);

  // The device memory, where the driver reports it.
  if (!before.gpu.has_value() || !peak1.gpu.has_value() || !after1.gpu.has_value()) {
    MESSAGE("no VK_EXT_memory_budget on this device: the GPU memory half is not checked");
    return;
  }
  MESSAGE("device memory of this process: " << *before.gpu << " before the load, " << *peak1.gpu
                                            << " with the scene drawn at 7680x4320, " << *after1.gpu
                                            << " after unloading it");
  REQUIRE(*peak1.gpu > *before.gpu + 256u * 1024u * 1024u);
  const u64 added = *peak1.gpu - *before.gpu;
  CHECK(*after1.gpu <= *before.gpu + added / 4);
  u64 reported = 0;
  REQUIRE(unload1.find("gpu_used_bytes_after")->get_u64(reported));
  CHECK(reported == *after1.gpu);  // unload's own figure is the one the listing reads

  // A second cycle of the same scene ends where the first ended: nothing leaked.
  Held peak2;
  JsonValue unload2;
  cycle(peak2, unload2);
  u64 after2 = 0;
  REQUIRE(unload2.find("gpu_used_bytes_after")->get_u64(after2));
  MESSAGE("second cycle: " << *after1.gpu << " before the load, " << *peak2.gpu << " drawn, "
                           << after2 << " after the unload");
  CHECK(after2 <= *after1.gpu);
  CHECK(held().scenes == 1);
}

// `render.compare` is the one render method that never opens a device, so it runs everywhere —
// including the hosted runners — and it is the method the accept-or-reject loop of
// docs/plan/04-renderer.md §4.8 calls after a capture. Through engine-cli, one process per call,
// which is how a script uses it.
TEST_CASE("render: compare through engine-cli, on a machine with or without a GPU") {
  std::vector<std::string_view> argv;
  argv.push_back(cli_exe());
  argv.push_back("--host");
  argv.push_back(host_exe());
  static const std::string roots = test::scratch_root_spec();
  argv.push_back("--root");
  argv.push_back(roots);
  argv.push_back("render.compare");
  argv.push_back(R"({"a":"no-such-file.png","b":"no-such-file.png"})");
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
                          /*merge_stderr=*/true),
                  error);
  p.close_stdin();
  std::string output;
  p.read_all(output);
  // The method was reached and refused the files it could not read: NotFound (1003), the one answer
  // a missing file and a path outside the host's roots both get (protocol.md, "The host's file
  // roots"), which is neither "no such method" nor RenderUnavailable, so a script can tell them
  // apart.
  CHECK(p.wait() == 1);
  CHECK_MESSAGE(output.find("error 1003") != std::string::npos, output);
  CHECK_MESSAGE(output.find("no-such-file.png") != std::string::npos, output);
}

// ---- one request, two hosts (docs/subsystems/renderer.md, "One request, two hosts") ------------
//
// The sky's hour, the ground's time and the ground's layout reached engine-view with flags and
// render.* not at all until 2026-10-03. These three cases hold the protocol to them: a capture of
// the erg at two hours whose sky differs and whose reported sun stands where the sky capability's
// ephemeris puts it; a capture of the dunes three years on that differs from the scene's own and is
// engine-view's picture with the same flags, byte for byte; and a benchmark along the endless
// desert's path with its ground on the world's tiles, reporting the tile and sky columns
// engine-view's `--benchmark` reports.

namespace {

// A path as a JSON string: forward slashes, which every platform's file API takes.
std::string json_path(std::string path) {
  for (char& c : path)
    if (c == '\\') c = '/';
  return "\"" + path + "\"";
}

bool read_bytes(const std::string& path, std::string& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}

bool read_json_file(const std::string& path, JsonValue& out) {
  std::string text;
  return read_bytes(path, text) && parse_json(text, out).ok;
}

bool write_text(const std::string& path, const std::string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  return static_cast<bool>(out);
}

// A committed scene the build cannot draw — one naming a generator this configuration does not
// link — is refused at load with the registry's sentence; such a build skips, as one with no GPU
// does.
bool skipped(const JsonValue& loaded) {
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return true;
  }
  if (error_message(loaded).find("this build does not have") != std::string::npos) {
    MESSAGE("this build cannot draw the scene: " << error_message(loaded));
    return true;
  }
  return false;
}

// The committed erg (content/test-scenes/desert-erg) with its terrain shrunk to 257 samples over
// 256 m, so a debug build loads it in seconds: its bands, its wind, its sky and its time are the
// scene's own. The calendar is read back for the ephemeris.
struct SmallErg {
  std::string path;
  f64 time_s = 0.0;
  f64 latitude_deg = 30.0;
  f64 day_of_year = 80.0;
  f64 moon_age_days = 0.0;
};

bool small_erg(const test::TempDir& tmp, SmallErg& out) {
  const std::string committed =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/desert-erg/scene.json",
                      "content/test-scenes/desert-erg/scene.json");
  JsonValue erg;
  if (!read_json_file(committed, erg)) return false;
  JsonValue terrain = *erg.find("terrain");
  terrain.set("size", JsonValue(static_cast<u64>(257)));
  terrain.set("extent", JsonValue(256.0));
  REQUIRE(terrain.find("time")->get_f64(out.time_s));
  erg.set("terrain", std::move(terrain));
  const JsonValue* sky = erg.find("sky");
  REQUIRE(sky != nullptr);
  (void)sky->find("latitude_deg")->get_f64(out.latitude_deg);
  (void)sky->find("day_of_year")->get_f64(out.day_of_year);
  (void)sky->find("moon_age_days")->get_f64(out.moon_age_days);
  // The scene names its camera path beside it.
  std::string path_text;
  REQUIRE(read_bytes(
      committed.substr(0, committed.size() - std::string("scene.json").size()) + "camera-path.json",
      path_text));
  REQUIRE(write_text(tmp.file("camera-path.json"), path_text));
  out.path = tmp.file("erg.json");
  return write_text(out.path, write_json(erg));
}

f64 coordinate(const JsonValue& object, std::string_view key, usize i) {
  const JsonValue* value = object.find(key);
  f64 out = 0.0;
  REQUIRE((value != nullptr && value->is_array() && value->size() > i));
  REQUIRE((*value)[i].get_f64(out));
  return out;
}

const JsonValue& member(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  REQUIRE_MESSAGE(value != nullptr, key);
  return *value;
}

// engine-view with `args` after its own path, offscreen: its exit code and everything it printed
// (the summary line last). 3 is a machine it cannot render on.
i32 run_engine_view(const std::vector<std::string>& args, std::string& output) {
  std::vector<std::string> all = {test::app_path(ENGINE_VIEW_PATH)};
  all.insert(all.end(), args.begin(), args.end());
  std::vector<std::string_view> argv(all.begin(), all.end());
  platform::Process p;
  std::string error;
  REQUIRE_MESSAGE(p.spawn(std::span<const std::string_view>(argv.data(), argv.size()), &error,
                          /*merge_stderr=*/true),
                  error);
  p.close_stdin();
  p.read_all(output);
  return p.wait();
}

// engine-view's picture against the host's of the same request: **the same bytes**, because the
// picture is a function of the scene, the camera and the clock, and the same device gives the same
// bytes in any process. Until 2026-10-04 this was "within one step of 255 on under a thousandth
// of the bytes": the sky's metered sum (`stats.sky.sky_lux`) came out a few parts in ten million
// apart between the two hosts and moved a channel by one at a pixel or two — on the RTX 5090 three
// years on, on the Titan Xp at the erg's own time too. The meter was not the cause: the protocol's
// orbit stood 32 float steps lower than engine-view's `--orbit` (0.8 mm here), and the sky is
// metered from the eye's altitude. Both now place the orbit with one function from one pitch
// (renderer.md, "One request, two hosts"; request_tests.cpp holds the camera to the bit). When the
// bytes differ, how many and by how much is printed before the check fails.
void same_bytes(const std::string& what, const std::string& view_png, const std::string& host_png,
                const std::string& view_bytes, const std::string& host_bytes) {
  if (view_bytes == host_bytes) {
    MESSAGE(what << ": byte for byte");
    return;
  }
  image::Image a;
  image::Image b;
  std::string message;
  REQUIRE(image::read_image(view_png, a, 4, &message) == io::Status::Ok);
  REQUIRE(image::read_image(host_png, b, 4, &message) == io::Status::Ok);
  REQUIRE(a.pixels.size() == b.pixels.size());
  u32 differ = 0;
  u32 largest = 0;
  for (u32 i = 0; i < a.pixels.size(); ++i) {
    const u32 d = a.pixels[i] > b.pixels[i] ? a.pixels[i] - b.pixels[i] : b.pixels[i] - a.pixels[i];
    if (d != 0) ++differ;
    largest = d > largest ? d : largest;
  }
  MESSAGE(what << ": " << differ << " channel bytes differ, by at most " << largest);
  CHECK(view_bytes == host_bytes);
}

// engine-view's summary: the last line it printed that is a JSON object (its log is interleaved
// before it).
bool view_summary_of(const std::string& output, JsonValue& summary) {
  for (usize end = output.size(); end > 0;) {
    const usize start = output.rfind('\n', end - 1);
    const usize from = start == std::string::npos ? 0 : start + 1;
    const std::string_view line = std::string_view(output).substr(from, end - from);
    if (!line.empty() && line.front() == '{' && parse_json(line, summary).ok) return true;
    end = start == std::string::npos ? 0 : start;
  }
  return false;
}

// The two hosts drew on **one device**: the raster path and the shadows each resolved for itself
// have the same names. `same_bytes` holds only between two processes that opened the same device,
// so the devices are compared before the bytes are. Until 2026-11-19 they were not, and under a
// test's device profile (`ENGINE_GFX_TEST_DEVICE=titanxp`) engine-view opened the card without
// ray queries and mesh shaders while engine-host, which read no profile, opened it whole: the
// vertex path under the cascaded maps against the hardware path under traced shadows, a few bytes
// apart (2, 13 and 67 of 61,440), which read for two days like an order the engine had not
// declared (roadmap R193; apps.md, "Running as a weaker card").
void same_device(const std::string& what, const std::string& host_raster,
                 const std::string& host_shadows, const JsonValue& view_summary) {
  const std::string view_raster = text(view_summary, "raster");
  const std::string view_shadows = text(view_summary, "shadows");
  MESSAGE(what << ": the host draws " << host_raster << " with shadows " << host_shadows
               << ", engine-view " << view_raster << " with shadows " << view_shadows);
  CHECK(host_raster == view_raster);
  CHECK(host_shadows == view_shadows);
}

}  // namespace

TEST_CASE("render: the erg at two hours, its sun where the ephemeris puts it") {
  const test::TempDir tmp("engine_render_sky_hours");
  SmallErg erg;
  if (!small_erg(tmp, erg)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded =
      host.call("render.load", "{\"scene\":" + json_path(erg.path) +
                                   ",\"ddc\":" + json_path(tmp.file("ddc")) + "}");
  if (skipped(loaded)) return;
  const JsonValue& scene = result_of(loaded);
  CHECK(member(scene, "sky").as_bool());
  CHECK(real(scene, "ground_time_s") == erg.time_s);
  CHECK(text(scene, "ground") == "mesh");
  const std::string id = text(scene, "scene");
  // From a radius above the bounding sphere's centre, looking up and east: everything above the
  // horizon line is sky, and nothing of the terrain can be above the camera.
  const f64 cx = coordinate(scene, "center", 0);
  const f64 cy = coordinate(scene, "center", 1);
  const f64 cz = coordinate(scene, "center", 2);
  const f64 r = real(scene, "radius");
  char camera[256];
  std::snprintf(camera, sizeof(camera),
                R"({"position":[%.3f,%.3f,%.3f],"target":[%.3f,%.3f,%.3f],"fov_deg":60})", cx,
                cy + r, cz, cx + 2.0 * r, cy + 1.25 * r, cz);
  struct Shot {
    f64 hour = 0.0;
    image::Image color;
    std::vector<u32> ids;
    JsonValue sky;
  };
  Shot shots[2];
  shots[0].hour = 12.0;
  shots[1].hour = 18.5;
  for (Shot& shot : shots) {
    const std::string name = shot.hour < 13.0 ? "noon" : "evening";
    const JsonValue captured = host.call(
        "render.capture", "{\"scene\":\"" + id + "\",\"camera\":" + camera +
                              ",\"width\":160,\"height\":96,\"channels\":[\"color\",\"ids\"],"
                              "\"out_dir\":" +
                              json_path(tmp.path()) + ",\"name\":\"" + name +
                              "\",\"clock\":{\"time_of_day\":" + std::to_string(shot.hour) + "}}");
    const JsonValue& result = result_of(captured);
    const JsonValue& files = member(result, "files");
    std::string message;
    REQUIRE_MESSAGE(
        image::read_image(uri_at(files, "color"), shot.color, 4, &message) == io::Status::Ok,
        message);
    std::string bytes;
    REQUIRE(read_bytes(uri_at(files, "ids"), bytes));
    REQUIRE(bytes.size() == usize{160} * 96 * 3 * 4);
    shot.ids.resize(bytes.size() / 4);
    std::memcpy(shot.ids.data(), bytes.data(), bytes.size());
    const JsonValue* sky = member(result, "stats").find("sky");
    REQUIRE_MESSAGE((sky != nullptr && sky->is_object()), "a scene with a sky reports it");
    shot.sky = *sky;
    // The hour the frame stood at is the hour asked for: the offset on the one clock, applied by
    // the renderer's `frame_clock`, as engine-view's `--time-of-day` applies it.
    CHECK(std::abs(real(shot.sky, "hour") - shot.hour) < 1.0e-6);
#if ENGINE_CLI_TESTS_SKY
    // And the sun stands where the sky capability's ephemeris puts it at the game time reported.
    sky::Calendar calendar;
    calendar.latitude_deg = erg.latitude_deg;
    calendar.day_of_year = erg.day_of_year;
    calendar.moon_age_days = erg.moon_age_days;
    sky::Ephemeris e;
    sky::ephemeris(calendar, real(shot.sky, "time_s"), e);
    const f64 elevation = std::asin(e.sun.y) * 180.0 / 3.14159265358979323846;
    INFO("hour " << shot.hour << ": reported " << real(shot.sky, "sun_elevation_deg")
                 << ", ephemeris " << elevation);
    CHECK(std::abs(real(shot.sky, "sun_elevation_deg") - elevation) < 0.01);
#endif
  }
  CHECK(real(shots[0].sky, "sun_elevation_deg") > real(shots[1].sky, "sun_elevation_deg"));
  // The sky pixels — the ones no surface covers, the same in both, since the camera is — differ.
  u32 uncovered = 0;
  u32 differ = 0;
  const u32 pixels = 160 * 96;
  for (u32 p = 0; p < pixels; ++p) {
    if (shots[0].ids[p * 3] != 0xFFFFFFFFu) continue;
    CHECK(shots[1].ids[p * 3] == 0xFFFFFFFFu);
    ++uncovered;
    if (std::memcmp(&shots[0].color.pixels[p * 4], &shots[1].color.pixels[p * 4], 3) != 0) {
      ++differ;
    }
  }
  MESSAGE("sky pixels " << uncovered << " of " << pixels << ", " << differ << " differ");
  CHECK(uncovered > pixels / 4);
  CHECK(differ * 10 > uncovered * 9);
}

TEST_CASE("render: the dunes three years on, as engine-view draws them, byte for byte") {
  const test::TempDir tmp("engine_render_ground_time");
  SmallErg erg;
  if (!small_erg(tmp, erg)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  const f64 later = erg.time_s + 94'608'000.0;  // three years on
  char later_text[64];
  std::snprintf(later_text, sizeof(later_text), "%.1f", later);
  const std::string ddc = tmp.file("ddc");
  const std::string out_dir = tmp.file("out");
  std::string own;
  std::string own_explicit;
  std::string moved;
  std::string host_raster;
  std::string host_shadows;
  {
    // The host's own scope: it holds the machine's GPU lock for as long as it has a device open,
    // and engine-view below takes it too.
    Host host;
    REQUIRE(host.ok);
    const std::string capture_tail =
        ",\"orbit\":{\"distance\":22},\"width\":160,\"height\":96,"
        "\"out_dir\":" +
        json_path(out_dir);
    const JsonValue loaded = host.call(
        "render.load", "{\"scene\":" + json_path(erg.path) + ",\"ddc\":" + json_path(ddc) + "}");
    if (skipped(loaded)) return;
    const std::string id = text(result_of(loaded), "scene");
    host_raster = text(result_of(loaded), "raster");
    host_shadows = text(result_of(loaded), "shadows");
    const JsonValue a = host.call(
        "render.capture", "{\"scene\":\"" + id + "\"" + capture_tail + ",\"name\":\"own\"}");
    REQUIRE(read_bytes(uri_at(member(result_of(a), "files"), "color"), own));
    // Every field this change added, spelled at its default, draws the same bytes as naming none:
    // what keeps every caller from before it drawing what it drew.
    const JsonValue b = host.call(
        "render.capture",
        "{\"scene\":\"" + id + "\"" + capture_tail +
            ",\"name\":\"own_explicit\",\"clock\":{\"time_of_day\":null,\"sun_rate\":null},"
            "\"settings\":{\"exposure_ev\":0,\"exposure_ev100\":null,\"terrain_rings\":false,"
            "\"terrain_tiles\":false,\"deform_pool_mib\":0,\"static_shape_kib\":0,\"morph\":[],"
            "\"page_budget_pct\":0}}");
    REQUIRE(read_bytes(uri_at(member(result_of(b), "files"), "color"), own_explicit));
    const JsonValue loaded_later = host.call(
        "render.load", "{\"scene\":" + json_path(erg.path) + ",\"ddc\":" + json_path(ddc) +
                           ",\"ground_time_s\":" + later_text + "}");
    const JsonValue& later_scene = result_of(loaded_later);
    CHECK(real(later_scene, "ground_time_s") == later);
    const JsonValue c =
        host.call("render.capture", "{\"scene\":\"" + text(later_scene, "scene") + "\"" +
                                        capture_tail + ",\"name\":\"later\"}");
    REQUIRE(read_bytes(uri_at(member(result_of(c), "files"), "color"), moved));
    // A scene with no terrain has no ground time to set.
    const JsonValue refused = host.call("render.load", R"({"grid":17,"ground_time_s":1})");
    CHECK(error_code(refused) == k_invalid_argument);
  }
  CHECK(own == own_explicit);
  CHECK(own != moved);

  // engine-view with the same flags: the scene, the orbit, the size, and --ground-time.
  JsonValue view_summary;
  const auto view = [&](bool with_time, const std::string& png, std::string& out) {
    std::vector<std::string> args = {"--scene",  erg.path,  "--ddc",   ddc,         "--offscreen",
                                     "--frames", "1",       "--width", "160",       "--height",
                                     "96",       "--orbit", "22",      "--capture", png};
    if (with_time) {
      args.push_back("--ground-time");
      args.push_back(later_text);
    }
    std::string output;
    const i32 code = run_engine_view(args, output);
    if (code == 3) {
      MESSAGE("engine-view cannot render here: " << output);
      return false;
    }
    REQUIRE_MESSAGE(code == 0, output);
    REQUIRE(read_bytes(png, out));
    REQUIRE_MESSAGE(view_summary_of(output, view_summary), output);
    return true;
  };
  std::string view_own;
  std::string view_later;
  if (!view(false, tmp.file("view-own.png"), view_own)) return;
  REQUIRE(view(true, tmp.file("view-later.png"), view_later));
  // The two hosts opened one device (`same_device`), and engine-view's picture is the host's, byte
  // for byte, at both times (`same_bytes`).
  same_device("the dunes", host_raster, host_shadows, view_summary);
  same_bytes("the scene's own time", tmp.file("view-own.png"), out_dir + "/own.png", view_own, own);
  same_bytes("three years on", tmp.file("view-later.png"), out_dir + "/later.png", view_later,
             moved);
}

// R544: a grid over a scene file whose world streams its own instances is the caller's mistake and
// not the file's, so it answers as `grid_instances`' other refusals do. The file is read after the
// device is open, so with none there is nothing to ask. The same file without a grid loads.
TEST_CASE("render: a grid over a streamed scene's instances is refused as an argument") {
  const test::TempDir tmp("engine_render_streamed_grid");
  std::string post;
  if (!read_bytes(
          test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/turned-boxes/turned-block.gltf",
                          "content/test-scenes/turned-boxes/turned-block.gltf"),
          post)) {
    MESSAGE("the post is not in this bundle");
    return;
  }
  REQUIRE(write_text(tmp.file("post.gltf"), post));
  const std::string scene = tmp.file("scene.json");
  REQUIRE(write_text(scene, R"({"format":"engine.scene.v1","name":"streamed-grid",)"
                            R"("terrain":{"size":17,"extent":64,"seed":3,"dune_height":0.0},)"
                            R"("meshes":[{"name":"post","path":"post.gltf"}],)"
                            R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
                            R"({"mesh":0,"translation":[-10,0,10]}],)"
                            R"("world":{"tile_size":32,"rings":[{"radius":1.5},{"radius":3}]}})"));
  const std::string named =
      "{\"scene\":" + json_path(scene) + ",\"ddc\":" + json_path(tmp.file("ddc"));
  Host host;
  REQUIRE(host.ok);
  const JsonValue refused = host.call("render.load", named + ",\"grid_instances\":2}");
  if (skipped(refused)) return;
  CHECK(error_code(refused) == k_invalid_argument);
  CHECK(error_message(refused).find("without a grid") != std::string::npos);
  const JsonValue loaded = host.call("render.load", named + "}");
  CHECK_MESSAGE(error_code(loaded) == 0, error_message(loaded));
}

// W457: the same of a scene file that tints an instance and has no `world`. The load alone used to
// refuse the pair, so it answered 1005, as a file that does not load. The tinted file loads without
// a grid, and the same file with no tint loads with one, before the pair is asked for.
TEST_CASE("render: a grid over a tinted scene file with no world is refused as an argument") {
  const test::TempDir tmp("engine_render_tinted_grid");
  std::string post;
  if (!read_bytes(
          test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/turned-boxes/turned-block.gltf",
                          "content/test-scenes/turned-boxes/turned-block.gltf"),
          post)) {
    MESSAGE("the post is not in this bundle");
    return;
  }
  REQUIRE(write_text(tmp.file("post.gltf"), post));
  // A `render.load` request's parameters, left open, for a scene of two posts, the second as given.
  const auto named = [&](const char* name, const char* tint) {
    const std::string scene = tmp.file(name);
    REQUIRE(write_text(scene, std::string(R"({"format":"engine.scene.v1","name":"tinted-grid",)"
                                          R"("meshes":[{"name":"post","path":"post.gltf"}],)"
                                          R"("instances":[{"mesh":0,"translation":[10,0,10]},)"
                                          R"({"mesh":0,"translation":[-10,0,10])") +
                                  tint + "}]}"));
    return "{\"scene\":" + json_path(scene) + ",\"ddc\":" + json_path(tmp.file("ddc"));
  };
  const std::string tinted = named("tinted.json", R"(,"tint":[0.5,0.25,1])");
  const std::string plain = named("plain.json", "");
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded = host.call("render.load", tinted + "}");
  if (skipped(loaded)) return;
  REQUIRE_MESSAGE(error_code(loaded) == 0, error_message(loaded));
  const JsonValue gridded = host.call("render.load", plain + ",\"grid_instances\":2}");
  REQUIRE_MESSAGE(error_code(gridded) == 0, error_message(gridded));
  CHECK(number(result_of(gridded), "instances") == 4u);
  const JsonValue refused = host.call("render.load", tinted + ",\"grid_instances\":2}");
  CHECK(error_code(refused) == k_invalid_argument);
  CHECK_MESSAGE(error_message(refused).find("tints its own") != std::string::npos,
                error_message(refused));
}

// ---- the translation suite from a file (ADR-0053 decision 6) ----------------------------------
//
// A scene file and its camera path written by the origin, and again 10,000 km out by their own
// numbers — every instance, key and camera 156,250 cells along x and back along z — draw the same
// bytes through engine-view and through `render.capture`. The positions are whole 1024ths of a
// metre and the path's times and frames powers of two, so f64 holds every number in both files and
// every sample of the path exactly (camera_path.h): what is left to differ is the file's reader,
// the protocol's and the path's arithmetic, and those are what this holds. Shadows off: the
// cascaded maps' texels are the world's (renderer.md), and `world_translation_tests.cpp` holds
// every shadow path to its own rule.

namespace {

void put_u32(std::string& out, u32 v) {
  for (u32 i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xffu));
}

void put_f32(std::string& out, f32 v) {
  u32 bits = 0;
  std::memcpy(&bits, &v, 4);
  put_u32(out, bits);
}

// A unit cube as a GLB with normals and one plain material (world_translation_tests.cpp's).
std::string cube_glb() {
  const f32 normals[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
  const f32 tangents[6][3] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}};
  std::string bin;
  for (u32 f = 0; f < 6; ++f) {
    const f32* n = normals[f];
    const f32* t = tangents[f];
    const f32 b[3] = {n[1] * t[2] - n[2] * t[1], n[2] * t[0] - n[0] * t[2],
                      n[0] * t[1] - n[1] * t[0]};
    const f32 signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (const auto& s : signs) {
      for (u32 k = 0; k < 3; ++k)
        put_f32(bin, 0.5f * n[k] + 0.5f * s[0] * t[k] + 0.5f * s[1] * b[k]);
    }
  }
  const usize normal_offset = bin.size();
  for (u32 f = 0; f < 6; ++f) {
    for (u32 c = 0; c < 4; ++c) {
      for (u32 k = 0; k < 3; ++k)
        put_f32(bin, normals[f][k]);
    }
  }
  const usize index_offset = bin.size();
  for (u32 f = 0; f < 6; ++f) {
    const u32 base = f * 4;
    for (const u32 i : {base, base + 1, base + 2, base, base + 2, base + 3}) {
      bin.push_back(static_cast<char>(i & 0xffu));
      bin.push_back(static_cast<char>(i >> 8));
    }
  }
  const usize index_bytes = bin.size() - index_offset;
  while (bin.size() % 4 != 0)
    bin.push_back('\0');
  const auto n = [](usize v) { return std::to_string(v); };
  std::string json =
      "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
      "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,"
      "\"NORMAL\":1},\"indices\":2,\"material\":0}]}],"
      "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.8,0.5,0.2,1],"
      "\"metallicFactor\":0,\"roughnessFactor\":0.6}}],\"accessors\":["
      "{\"bufferView\":0,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\","
      "\"min\":[-0.5,-0.5,-0.5],\"max\":[0.5,0.5,0.5]},"
      "{\"bufferView\":1,\"componentType\":5126,\"count\":24,\"type\":\"VEC3\"},"
      "{\"bufferView\":2,\"componentType\":5123,\"count\":36,\"type\":\"SCALAR\"}],"
      "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" +
      n(normal_offset) + "},{\"buffer\":0,\"byteOffset\":" + n(normal_offset) +
      ",\"byteLength\":" + n(index_offset - normal_offset) +
      "},{\"buffer\":0,\"byteOffset\":" + n(index_offset) + ",\"byteLength\":" + n(index_bytes) +
      "}],\"buffers\":[{\"byteLength\":" + n(bin.size()) + "}]}";
  while (json.size() % 4 != 0)
    json += ' ';
  std::string glb;
  put_u32(glb, 0x46546c67u);
  put_u32(glb, 2u);
  put_u32(glb, static_cast<u32>(12 + 8 + json.size() + 8 + bin.size()));
  put_u32(glb, static_cast<u32>(json.size()));
  put_u32(glb, 0x4e4f534au);
  glb += json;
  put_u32(glb, static_cast<u32>(bin.size()));
  put_u32(glb, 0x004e4942u);
  glb += bin;
  return glb;
}

// A coordinate as the file writes it: the decimal that reads back to the same double.
std::string coord(f64 v) {
  char text[40];
  std::snprintf(text, sizeof(text), "%.17g", v);
  return text;
}

// A point of the scene's own frame, moved to `x0` along x and `z0` along z, as a JSON array.
struct Site {
  f64 x0 = 0.0;
  f64 z0 = 0.0;
  std::string at(f64 x, f64 y, f64 z) const {
    return "[" + coord(x0 + x) + "," + coord(y) + "," + coord(z0 + z) + "]";
  }
};

// A slab and 28 cubes turned and scaled, every position a whole 1024th of a metre from the site.
std::string translated_scene(const Site& site) {
  std::string out = R"({"format":"engine.scene.v1","name":"cubes","meshes":[{"path":"cube.glb"}],)"
                    R"("instances":[{"mesh":0,"translation":)" +
                    site.at(0.0, -0.25, 0.0) + R"(,"scale":[24,0.5,24]})";
  for (i32 z = -2; z <= 1; ++z) {
    for (i32 x = -3; x <= 3; ++x) {
      const f64 s = 1.0 + 0.25 * static_cast<f64>((x + z) & 3);
      out += R"(,{"mesh":0,"translation":)" +
             site.at(x * 2.25 + 0.125, 0.5 + 0.25 * (x & 1), z * 2.75 - 0.0625) + R"(,"yaw_deg":)" +
             std::to_string(17 * (x + 3 * z)) + R"(,"scale":[)" + coord(s) + "," + coord(s) + "," +
             coord(s) + "]}";
    }
  }
  return out + "]}";
}

// Three keys a second apart, a cubic through them, 8 frames a second: 17 frames whose times are
// eighths and whose samples are sums of 1024ths and powers of two.
std::string translated_path(const Site& site) {
  return R"({"format":"engine.camera-path.v1","name":"over the cubes","fps":8,"znear":0.05,)"
         R"("interpolation":"Smooth","keys":[)"
         R"({"time":0,"position":)" +
         site.at(6.25, 3.5, 9.75) + R"(,"target":)" + site.at(0.0, 0.5, -1.0) +
         R"(,"fov_deg":60},{"time":1,"position":)" + site.at(2.5, 2.75, 8.5) + R"(,"target":)" +
         site.at(-0.75, 0.25, -1.5) + R"(,"fov_deg":60},{"time":2,"position":)" +
         site.at(-1.75, 4.25, 7.25) + R"(,"target":)" + site.at(-0.5, 0.5, 0.25) +
         R"(,"fov_deg":60}]})";
}

}  // namespace

TEST_CASE("render: a scene file and its path written 10,000 km out draw the origin's bytes") {
  const test::TempDir tmp("engine_render_far_file");
  const std::string ddc = tmp.file("ddc");
  REQUIRE(write_text(tmp.file("cube.glb"), cube_glb()));
  const f64 far_m = 156250.0 * 64.0;  // 10,000 km, whole cells
  const Site sites[2] = {Site{}, Site{far_m, -far_m}};
  const char* names[2] = {"origin", "far"};
  for (u32 s = 0; s < 2; ++s) {
    REQUIRE(write_text(tmp.file(std::string(names[s]) + ".json"), translated_scene(sites[s])));
    REQUIRE(write_text(tmp.file(std::string(names[s]) + "-path.json"), translated_path(sites[s])));
  }

  // engine-view: the path flown at its own 17 frames, every fourth frame written with its ids and
  // depth (frames 3, 7, 11 and 15, between keys) and the last (frame 16, the last key).
  const auto view = [&](u32 s) {
    const std::string png = tmp.file(std::string("view-") + names[s] + ".png");
    std::string output;
    const i32 code = run_engine_view({"--scene",
                                      tmp.file(std::string(names[s]) + ".json"),
                                      "--camera-path",
                                      tmp.file(std::string(names[s]) + "-path.json"),
                                      "--ddc",
                                      ddc,
                                      "--offscreen",
                                      "--frames",
                                      "17",
                                      "--capture-every",
                                      "4",
                                      "--capture-channels",
                                      "ids,depth",
                                      "--width",
                                      "160",
                                      "--height",
                                      "96",
                                      "--shadows",
                                      "off",
                                      "--capture",
                                      png},
                                     output);
    if (code == 3) {
      MESSAGE("engine-view cannot render here: " << output);
      return false;
    }
    REQUIRE_MESSAGE(code == 0, output);
    return true;
  };
  if (!view(0)) return;
  REQUIRE(view(1));
  u32 compared = 0;
  for (const char* frame : {"-00003", "-00007", "-00011", "-00015", ""}) {
    for (const char* channel : {".png", ".ids.bin", ".depth.png"}) {
      std::string a;
      std::string b;
      const std::string stem_a = tmp.file(std::string("view-origin") + frame);
      const std::string stem_b = tmp.file(std::string("view-far") + frame);
      REQUIRE_MESSAGE(read_bytes(stem_a + channel, a), (stem_a + channel));
      REQUIRE_MESSAGE(read_bytes(stem_b + channel, b), (stem_b + channel));
      CHECK(!a.empty());
      if (std::string_view(channel) == ".png") {
        same_bytes(std::string("engine-view, frame") + frame + " colour", stem_a + channel,
                   stem_b + channel, a, b);
      } else {
        CHECK_MESSAGE(a == b, (std::string("engine-view, frame") + frame + " " + channel));
      }
      ++compared;
    }
  }
  CHECK(compared == 15u);

  // The host: each scene loaded, and its camera named on the wire at the path's last key and at a
  // point between keys, 10,000 km out by the request's own numbers. The last key is engine-view's
  // last frame, so the host's picture of it is engine-view's too.
  std::string host_color[2][2];
  std::string host_ids[2][2];
  std::string host_depth[2][2];
  std::string host_png[2][2];
  f64 host_center_x = 0.0;
  f64 host_center_z = 0.0;
  {
    Host host;
    REQUIRE(host.ok);
    for (u32 s = 0; s < 2; ++s) {
      const JsonValue loaded = host.call(
          "render.load", "{\"scene\":" + json_path(tmp.file(std::string(names[s]) + ".json")) +
                             ",\"ddc\":" + json_path(ddc) + ",\"settings\":{\"shadows\":\"off\"}}");
      if (skipped(loaded)) return;
      const JsonValue& info = result_of(loaded);
      // The scene's centre on the wire is a `worldpos`: the far one is the origin's moved by
      // exactly the cells.
      const f64 cx = coordinate(info, "center", 0);
      const f64 cz = coordinate(info, "center", 2);
      if (s == 1) {
        CHECK(cx == sites[1].x0 + host_center_x);
        CHECK(cz == sites[1].z0 + host_center_z);
      } else {
        host_center_x = cx;
        host_center_z = cz;
      }
      const std::string id = text(info, "scene");
      const std::string cameras[2] = {
          "{\"position\":" + sites[s].at(-1.75, 4.25, 7.25) +
              ",\"target\":" + sites[s].at(-0.5, 0.5, 0.25) + ",\"fov_deg\":60,\"znear\":0.05}",
          "{\"position\":" + sites[s].at(3.0009765625, 1.5, 5.5) + ",\"target\":" +
              sites[s].at(-2.25, 0.75, -3.125) + ",\"fov_deg\":45,\"znear\":0.05}"};
      for (u32 c = 0; c < 2; ++c) {
        const std::string name = std::string("host-") + names[s] + "-" + std::to_string(c);
        const JsonValue shot = host.call(
            "render.capture", "{\"scene\":\"" + id + "\",\"camera\":" + cameras[c] +
                                  ",\"width\":160,\"height\":96,\"channels\":[\"color\",\"ids\","
                                  "\"depth\"],\"out_dir\":" +
                                  json_path(tmp.path()) + ",\"name\":\"" + name + "\"}");
        const JsonValue& files = member(result_of(shot), "files");
        host_png[s][c] = uri_at(files, "color");
        REQUIRE(read_bytes(host_png[s][c], host_color[s][c]));
        REQUIRE(read_bytes(uri_at(files, "ids"), host_ids[s][c]));
        REQUIRE(read_bytes(uri_at(files, "depth"), host_depth[s][c]));
      }
    }
  }
  for (u32 c = 0; c < 2; ++c) {
    const std::string what = "render.capture, camera " + std::to_string(c);
    same_bytes(what + " colour", host_png[0][c], host_png[1][c], host_color[0][c],
               host_color[1][c]);
    CHECK_MESSAGE(host_ids[0][c] == host_ids[1][c], (what + " ids"));
    CHECK_MESSAGE(host_depth[0][c] == host_depth[1][c], (what + " depth"));
  }
  // engine-view's last frame and the host's camera at the last key are one picture, at each site.
  for (u32 s = 0; s < 2; ++s) {
    std::string view_last;
    const std::string view_png = tmp.file(std::string("view-") + names[s] + ".png");
    REQUIRE(read_bytes(view_png, view_last));
    same_bytes(std::string("engine-view and the host at the last key, ") + names[s], view_png,
               host_png[s][0], view_last, host_color[s][0]);
  }
}

TEST_CASE("render: the endless desert benchmarked on its tiles, with its sky") {
  const test::TempDir tmp("engine_render_endless");
  const std::string committed =
      test::data_path(ENGINE_SOURCE_DIR "/content/test-scenes/desert-endless/scene.json",
                      "content/test-scenes/desert-endless/scene.json");
  JsonValue endless;
  JsonValue path;
  if (!read_json_file(committed, endless) ||
      !read_json_file(committed.substr(0, committed.size() - std::string("scene.json").size()) +
                          "camera-path.json",
                      path)) {
    MESSAGE("the endless desert is not in this bundle");
    return;
  }
  // Its world's rings brought in to six tiles, so a debug build lays the first ring out in
  // seconds; the tiles, their cells, the bands, the sky and the time are the scene's own.
  JsonValue world = *endless.find("world");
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
  endless.set("world", std::move(world));
  const std::string scene_file = tmp.file("endless.json");
  REQUIRE(write_text(scene_file, write_json(endless)));
  REQUIRE(write_text(tmp.file("camera-path.json"), write_json(path)));
  // A prefix of the committed path: its first two keys, two seconds and 200 m of the flight.
  JsonValue keys = JsonValue::array();
  keys.push_back(member(path, "keys")[0]);
  keys.push_back(member(path, "keys")[1]);
  path.set("keys", std::move(keys));
  path.set("markers", JsonValue::array());
  const std::string prefix = tmp.file("prefix.json");
  REQUIRE(write_text(prefix, write_json(path)));

  const std::string ddc = tmp.file("ddc");
  const std::string out_dir = tmp.file("captures");
  std::string host_png;
  std::string host_raster;
  std::string host_shadows;
  u64 host_far = 0;
  {
    // The host's own scope: it holds the machine's GPU lock for as long as it has a device open,
    // and engine-view below takes it too.
    Host host;
    REQUIRE(host.ok);
    // Two far levels past the rings (renderer.md, "Ground to the horizon"; ADR-0051): the 4.9 km a
    // second level reaches, where the default's six would cost a debug build seconds more.
    const JsonValue loaded = host.call(
        "render.load", "{\"scene\":" + json_path(scene_file) + ",\"ddc\":" + json_path(ddc) +
                           ",\"settings\":{\"terrain_tiles\":true,\"terrain_far_levels\":2}}");
    if (skipped(loaded)) return;
    const JsonValue& scene = result_of(loaded);
    CHECK(text(scene, "ground") == "tiles");
    CHECK(member(scene, "sky").as_bool());
    const JsonValue flown =
        host.call("render.benchmark",
                  "{\"scene\":\"" + text(scene, "scene") +
                      "\",\"width\":160,\"height\":96,\"camera_path\":" + json_path(prefix) +
                      ",\"path_frames\":12,\"repeats\":1,\"warmup\":0,"
                      "\"clock\":{\"time_of_day\":16}}");
    const JsonValue& bench = result_of(flown);
    const JsonValue& stats = member(bench, "stats");
    // The tile columns: the ground drawn from the world's tiles — the scene's grid, the far
    // levels and the three rings — and its chunks and rebuilds.
    const JsonValue& ground = member(stats, "ground");
    CHECK(text(ground, "layout") == "tiles");
    CHECK(number(ground, "far_levels") == 2);
    CHECK(number(ground, "levels") == 1 + 2 + 3);
    CHECK(number(ground, "chunks") > 0);
    CHECK(number(ground, "device_bytes") > 0);
    // The sky columns: the hour the clock asked for, and what the sky's passes cost a frame. A
    // frame whose sky block repeats the last recording's records no sky pass (R284; renderer.md,
    // "The sky's tables follow their inputs"), so the last frame's cost and the median are present
    // and may be 0; the flight's worst frame is the first's at least, which recorded them.
    const JsonValue& sky = member(stats, "sky");
    CHECK(std::abs(real(sky, "hour") - 16.0) < 1.0e-6);
    CHECK(real(member(stats, "gpu_ms"), "sky") >= 0.0);
    // And the flythrough summary carries the blocks engine-view's `--benchmark` ends with.
    const JsonValue& summary = member(bench, "flythrough");
    CHECK(number(summary, "frames") == 12);
    const JsonValue& lapse = member(summary, "time_lapse");
    REQUIRE(lapse.is_object());
    CHECK(text(member(lapse, "rings"), "layout") == "tiles");
    CHECK(number(member(lapse, "rings"), "far_levels") == 2);
    CHECK(member(lapse, "levels").size() == 1 + 2 + 3);
    const JsonValue& sun = member(summary, "sun");
    REQUIRE(sun.is_object());
    CHECK(std::abs(real(member(sun, "sky"), "hour") - 16.0) < 1.0e-6);
    CHECK(real(member(member(summary, "gpu_ms"), "sky"), "median") >= 0.0);
    CHECK(real(member(member(summary, "gpu_ms"), "sky"), "max") > 0.0);

    // **A request that names no far levels draws what engine-view draws**: both take the
    // `renderer.terrain.far_levels` tunable's count. From the orbit's 2 km up the ground runs past
    // the rings to the far levels' reach, so a count that differed would be a different picture.
    const JsonValue plain = host.call("render.load", "{\"scene\":" + json_path(scene_file) +
                                                         ",\"ddc\":" + json_path(ddc) +
                                                         ",\"settings\":{\"terrain_tiles\":true}}");
    const JsonValue shot = host.call(
        "render.capture", "{\"scene\":\"" + text(result_of(plain), "scene") +
                              "\",\"orbit\":{\"distance\":22},\"width\":160,\"height\":96,"
                              "\"out_dir\":" +
                              json_path(out_dir) + ",\"name\":\"far\"}");
    host_far = number(member(member(result_of(shot), "stats"), "ground"), "far_levels");
    host_png = uri_at(member(result_of(shot), "files"), "color");
    host_raster = text(result_of(plain), "raster");
    host_shadows = text(result_of(plain), "shadows");
  }
  std::string host_bytes;
  REQUIRE(read_bytes(host_png, host_bytes));
  const std::string view_png = tmp.file("view-far.png");
  std::string output;
  const i32 code =
      run_engine_view({"--scene", scene_file, "--ddc", ddc, "--offscreen", "--frames", "1",
                       "--width", "160", "--height", "96", "--orbit", "22", "--capture", view_png},
                      output);
  if (code == 3) {
    MESSAGE("engine-view cannot render here: " << output);
    return;
  }
  REQUIRE_MESSAGE(code == 0, output);
  JsonValue view_summary;
  REQUIRE_MESSAGE(view_summary_of(output, view_summary), output);
  const u64 view_far = number(member(member(view_summary, "time_lapse"), "rings"), "far_levels");
  MESSAGE("far levels with none named: the host " << host_far << ", engine-view " << view_far);
  CHECK(host_far > 0);
  CHECK(host_far == view_far);
  same_device("the endless desert", host_raster, host_shadows, view_summary);
  std::string view_bytes;
  REQUIRE(read_bytes(view_png, view_bytes));
  same_bytes("the endless desert's far levels", view_png, host_png, view_bytes, host_bytes);
}

// The frame capture over the protocol (roadmap A10; protocol.md, "profile.*: the frame capture over
// the protocol"): a benchmark drawn while a capture runs marks its frames, and the report names the
// GPU timer's zones and the renderer's CPU spans per frame with their medians and tails.
TEST_CASE("render: profile.* reports a benchmark's frames, GPU passes and CPU spans") {
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded = host.call("render.load", R"({"grid":65})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.load unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");
  (void)result_of(host.call("profile.start", "{}"));
  const JsonValue bench = host.call(
      "render.benchmark", "{\"scene\":\"" + id + "\",\"width\":64,\"height\":64,\"frames\":12}");
  // A device with no GPU timer: one that has no timestamps at all cannot make a SceneRenderer
  // (gfx::GpuTimer::create refuses it), so the benchmark is refused and the case says so and
  // stops, the capture left to the host's exit; one whose frames come back untimed draws them and
  // times none, which the benchmark's own GPU frames say, and the capture is then checked for its
  // frames and CPU spans and for having no GPU series.
  if (error_code(bench) != 0 && error_message(bench).find("timestamps") != std::string::npos) {
    MESSAGE("this device has no GPU timer: " << error_message(bench));
    return;
  }
  const JsonValue* bench_stats = result_of(bench).find("stats");
  REQUIRE(bench_stats != nullptr);
  const JsonValue* bench_gpu = bench_stats->find("gpu_ms");
  REQUIRE(bench_gpu != nullptr);
  const bool timed = number(*bench_gpu, "frames") > 0;
  const JsonValue stopped = host.call("profile.stop", R"({"max_series":64})");
  const JsonValue& report = result_of(stopped);
  CHECK(number(report, "frames") >= 12);
  CHECK(number(report, "dropped_events") == 0);
  bool record = false;
  const JsonValue* cpu = report.find("cpu");
  REQUIRE(cpu != nullptr);
  for (usize i = 0; i < cpu->size(); ++i)
    if ((*cpu)[i].find("name")->as_string() == "renderer.record") record = true;
  CHECK(record);
  const JsonValue* gpu = report.find("gpu");
  REQUIRE(gpu != nullptr);
  if (!timed) {
    MESSAGE("this device writes no GPU timestamps: the capture's GPU series are not checked");
    CHECK(number(report, "gpu_frames") == 0);
    CHECK(gpu->size() == 0);
    return;
  }
  CHECK(number(report, "gpu_frames") >= 8);  // the last frames in flight may not have come back
  CHECK(gpu->size() > 0);
  f64 total = 0.0;
  for (usize i = 0; i < gpu->size(); ++i) {
    f64 median = -1.0;
    REQUIRE((*gpu)[i].find("median_ms")->get_f64(median));
    CHECK(median >= 0.0);
    total += median;
  }
  CHECK(total > 0.0);
}

// ---- T239: what a tool matching photographs needs (the Toronto proof of concept's G-T60, G-T61,
// G-T65) ------------------------------------------------------------------------------------------

namespace {

// render.scenes' `pipeline_cache` block, or null when the host opened no device.
const JsonValue* pipeline_cache_of(Host& host) {
  const JsonValue response = host.call("render.scenes", "{}");
  static JsonValue kept;
  kept = result_of(response);
  return kept.find("pipeline_cache");
}

bool flag(const JsonValue& object, std::string_view key) {
  const JsonValue* value = object.find(key);
  bool out = false;
  return value != nullptr && value->get_bool(out) && out;
}

}  // namespace

// G-T61 (gfx.md, "The pipeline cache"): engine-host's device keeps its pipelines under the
// derived-data root `render.load` names, `<ddc>/pipeline-cache`, as engine-view's does under its
// `--ddc`. Held by the driver's creation feedback, never a clock: a second process on the same root
// loads the file the first wrote and makes its resolve pipeline from it.
TEST_CASE("render: a second host on one derived-data root makes its resolve from the cache") {
  const test::TempDir tmp("engine_render_pipeline_cache");
  REQUIRE(tmp.ok());
  // Every host this case starts inherits the cache's switch on, and each names its root in the
  // case's scratch (test_environment.h, `k_pipeline_cache_env`).
  const test::ScopedEnv cache_on(test::k_pipeline_cache_env, "1");
  const std::string ddc = tmp.file("ddc");
  const std::string load = "{\"grid\":33,\"ddc\":" + json_path(ddc) + "}";
  struct Run {
    bool enabled = false;
    bool loaded = false;
    u64 created = 0;
    u64 from_cache = 0;
    u64 resolves = 0;
    u64 resolves_from_cache = 0;
  };
  Run runs[2];
  for (u32 r = 0; r < 2; ++r) {
    Host host;
    REQUIRE(host.ok);
    const JsonValue loaded = host.call("render.load", load);
    if (skipped(loaded)) return;
    const std::string id = text(result_of(loaded), "scene");
    const JsonValue captured =
        host.call("render.capture", "{\"scene\":\"" + id +
                                        "\",\"orbit\":{\"distance\":22},\"width\":64,\"height\":48,"
                                        "\"channels\":[\"color\"],\"out_dir\":" +
                                        json_path(tmp.path()) + ",\"name\":\"shot" +
                                        std::to_string(r) + "\"}");
    (void)result_of(captured);
    const JsonValue* cache = pipeline_cache_of(host);
    REQUIRE_MESSAGE((cache != nullptr && cache->is_object()), "an opened device reports its cache");
    Run& run = runs[r];
    run.enabled = flag(*cache, "enabled");
    run.loaded = flag(*cache, "loaded");
    run.created = number(*cache, "created");
    run.from_cache = number(*cache, "from_cache");
    const JsonValue* pipelines = cache->find("pipelines");
    REQUIRE((pipelines != nullptr && pipelines->size() == run.created));
    for (usize p = 0; p < pipelines->size(); ++p) {
      const JsonValue& one = (*pipelines)[p];
      if (text(one, "shader").find("resolve") == std::string::npos) continue;
      ++run.resolves;
      run.resolves_from_cache += flag(one, "from_cache") ? 1u : 0u;
    }
    MESSAGE("process " << r + 1 << ": cache loaded " << run.loaded << ", " << run.created
                       << " pipelines, " << run.from_cache << " from the cache, resolve "
                       << run.resolves_from_cache << " of " << run.resolves);
    // The host writes the cache after the call that grew it, not only at its exit.
    if (r == 0) CHECK(number(*cache, "saved_bytes") > 32);
  }
  CHECK(runs[0].enabled);
  CHECK_FALSE(runs[0].loaded);  // a fresh root: nothing to read
  CHECK(runs[1].enabled);
  CHECK(runs[1].loaded);                      // the first process's file
  CHECK(runs[1].created == runs[0].created);  // the same scene makes the same pipelines
  REQUIRE(runs[1].resolves > 0);
  CHECK(runs[1].resolves_from_cache == runs[1].resolves);
  CHECK(runs[1].from_cache == runs[1].created);
  std::error_code ec;
  CHECK(std::filesystem::is_directory(std::filesystem::path(ddc) / "pipeline-cache", ec));
}

// **No test host writes a pipeline cache outside its scratch** (T239; AGENTS.md, "Test hygiene").
// A host a case starts with no `ddc` would keep its device's cache in the host's own root, the
// checkout's `ddc/`, which every test process of every suite would then read and rewrite at once.
// The test main's switch (test_environment.h, `k_pipeline_cache_env`) is what keeps it off, for
// every host every case starts however it is started; this holds it: a host started the way the
// cases start one, loading with no root and with one, reports no cache. The switch is held at the
// value the test main gives a run that names no directory of its own (T269; a run that names one
// puts every host's cache there, which engine-view's twin of this case holds).
TEST_CASE("render: a test's host keeps no pipeline cache, with a root named or none") {
  const test::TempDir tmp("engine_render_no_pipeline_cache");
  REQUIRE(tmp.ok());
  const test::ScopedEnv no_run(test::k_pipeline_cache_env,
                               test::pipeline_cache_switch("", "engine_cli_tests"));
  for (const std::string& load : {std::string(R"({"grid":17})"),
                                  "{\"grid\":17,\"ddc\":" + json_path(tmp.file("ddc")) + "}"}) {
    Host host;
    REQUIRE(host.ok);
    const JsonValue loaded = host.call("render.load", load);
    if (skipped(loaded)) return;
    (void)result_of(loaded);
    const JsonValue* cache = pipeline_cache_of(host);
    REQUIRE_MESSAGE((cache != nullptr && cache->is_object()), "an opened device reports its cache");
    CHECK_MESSAGE(!flag(*cache, "enabled"), "a test's host kept a pipeline cache for " << load);
    CHECK(number(*cache, "saved_bytes") == 0);
  }
}

// G-T60: a camera's roll. A quarter turn of a square frame takes every pixel centre to a pixel
// centre, so the rolled picture is the level one turned with no resampling: base (i, j) is rolled
// (j, W-1-i), the content turned anticlockwise. The bound is for what is not exact between two
// matrices made two ways — a triangle's edge a rounding away from a pixel centre, a shadow map's
// texels laid out from the turned frustum — and is a share of the pixels, stated below.
TEST_CASE("render: a camera rolled a quarter turn draws the level picture turned") {
  const test::TempDir tmp("engine_render_roll");
  REQUIRE(tmp.ok());
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded = host.call("render.load", R"({"grid":33})");
  if (skipped(loaded)) return;
  const JsonValue& scene = result_of(loaded);
  const std::string id = text(scene, "scene");
  const f64 cx = coordinate(scene, "center", 0);
  const f64 cy = coordinate(scene, "center", 1);
  const f64 cz = coordinate(scene, "center", 2);
  const f64 r = real(scene, "radius");
  constexpr u32 k_side = 96;
  struct Shot {
    image::Image color;
    image::Image depth;
    std::vector<u32> ids;
    JsonValue camera;
  };
  const auto shoot = [&](const char* name, const char* roll, Shot& out) {
    char camera[320];
    std::snprintf(camera, sizeof(camera),
                  R"({"position":[%.3f,%.3f,%.3f],"target":[%.3f,%.3f,%.3f],"fov_deg":50%s})",
                  cx + 1.2 * r, cy + 0.9 * r, cz + 0.7 * r, cx, cy, cz, roll);
    const JsonValue captured = host.call(
        "render.capture",
        "{\"scene\":\"" + id + "\",\"camera\":" + camera + ",\"width\":" + std::to_string(k_side) +
            ",\"height\":" + std::to_string(k_side) +
            ",\"channels\":[\"color\",\"ids\",\"depth\"],\"out_dir\":" + json_path(tmp.path()) +
            ",\"name\":\"" + name + "\"}");
    const JsonValue& result = result_of(captured);
    const JsonValue& files = member(result, "files");
    std::string message;
    REQUIRE_MESSAGE(
        image::read_image(uri_at(files, "color"), out.color, 4, &message) == io::Status::Ok,
        message);
    REQUIRE_MESSAGE(
        image::read_image(uri_at(files, "depth"), out.depth, 1, &message) == io::Status::Ok,
        message);
    std::string bytes;
    REQUIRE(read_bytes(uri_at(files, "ids"), bytes));
    REQUIRE(bytes.size() == usize{k_side} * k_side * 3 * 4);
    out.ids.resize(bytes.size() / 4);
    std::memcpy(out.ids.data(), bytes.data(), bytes.size());
    out.camera = member(result, "camera");
  };
  Shot level, zero, rolled;
  shoot("level", "", level);
  shoot("zero", ",\"roll_deg\":0", zero);
  shoot("rolled", ",\"roll_deg\":90", rolled);
  // Zero is the level camera to the byte, and the framed camera gives the roll back.
  CHECK(zero.color.pixels == level.color.pixels);
  CHECK(zero.ids == level.ids);
  const auto roll_of = [](const JsonValue& camera) {
    const JsonValue* value = camera.find("roll_deg");
    f64 out = 0.0;  // a default the writer may leave out
    return value != nullptr && value->get_f64(out) ? out : 0.0;
  };
  CHECK(roll_of(level.camera) == 0.0);
  CHECK(roll_of(rolled.camera) == 90.0);
  u32 covered = 0, ids_differ = 0, color_differ = 0, depth_differ = 0;
  for (u32 j = 0; j < k_side; ++j) {
    for (u32 i = 0; i < k_side; ++i) {
      const u32 a = j * k_side + i;                 // the level picture's pixel
      const u32 b = (k_side - 1 - i) * k_side + j;  // where the quarter turn puts it
      if (level.ids[a * 3] != 0xFFFFFFFFu) ++covered;
      if (std::memcmp(&level.ids[a * 3], &rolled.ids[b * 3], 3 * sizeof(u32)) != 0) ++ids_differ;
      for (u32 c = 0; c < 3; ++c) {
        if (std::abs(static_cast<i32>(level.color.pixels[a * 4 + c]) -
                     static_cast<i32>(rolled.color.pixels[b * 4 + c])) > 2) {
          ++color_differ;
          break;
        }
      }
      if (std::abs(static_cast<i32>(level.depth.pixels[a]) -
                   static_cast<i32>(rolled.depth.pixels[b])) > 1) {
        ++depth_differ;
      }
    }
  }
  const u32 pixels = k_side * k_side;
  MESSAGE("covered " << covered << " of " << pixels << "; turned and compared: ids differ at "
                     << ids_differ << ", colour (over 2 of 255) at " << color_differ
                     << ", depth (over 1 of 255) at " << depth_differ);
  CHECK(covered > pixels / 2);          // the comparison is over a picture, not the clear colour
  CHECK(ids_differ * 100 <= pixels);    // at most 1 % of the pixels
  CHECK(color_differ * 50 <= pixels);   // at most 2 %
  CHECK(depth_differ * 100 <= pixels);  // at most 1 %
  // And it is a turn, not the level picture again: the frame is not symmetric under one.
  u32 same_place = 0;
  for (u32 p = 0; p < pixels; ++p)
    same_place +=
        std::memcmp(&level.ids[p * 3], &rolled.ids[p * 3], 3 * sizeof(u32)) == 0 ? 1u : 0u;
  CHECK(same_place * 2 < pixels);
  // A roll that is not a finite number is refused: the only way one arrives is a JSON number past a
  // float's range, which the params reader refuses as it refuses any (-32602, invalid params).
  CHECK(error_code(host.call(
            "render.capture",
            "{\"scene\":\"" + id +
                "\",\"camera\":{\"position\":[0,5,9],\"target\":[0,0,0],\"roll_deg\":1e39},"
                "\"width\":8,\"height\":8,\"keep\":true}")) == -32602);
}

// G-T65: a capture's date. One loaded scene serves two days: the sun stands where the sky's own
// ephemeris puts it on each date at the hour asked for, in both of a sky's forms — the solar one
// (`sky.day_of_year`, the erg's own) and the one by place and civil time (`sky.date`, the Toronto
// scene's). A date that is not a day of the calendar is refused.
TEST_CASE("render: one load at two dates, each sun where the ephemeris puts it") {
  const test::TempDir tmp("engine_render_sky_dates");
  REQUIRE(tmp.ok());
  SmallErg erg;
  if (!small_erg(tmp, erg)) {
    MESSAGE("the erg is not in this bundle");
    return;
  }
  // A small ground under a sky said by place and civil time: Toronto, 2025-07-15, 13:00 EDT (a
  // civil sky's clock starts at its own date and hour, so its terrain names no time of its own).
  const std::string civil_path = tmp.file("civil.json");
  REQUIRE(write_text(
      civil_path,
      R"({"format":"engine.scene.v1","name":"civil","terrain":{"size":33,"extent":16,"seed":3},)"
      R"("sky":{"latitude_deg":43.65,"longitude_deg":-79.38,"date":{"year":2025,"month":7,)"
      R"("day":15},"time_of_day_h":13,"utc_offset_h":-4}})"));

  Host host;
  REQUIRE(host.ok);
  struct Day {
    i32 year;
    u32 month;
    u32 day;
    u32 day_of_year;
  };
  const Day days[2] = {{2025, 3, 21, 80}, {2025, 12, 21, 355}};
  for (const bool civil : {false, true}) {
    const JsonValue loaded =
        host.call("render.load", "{\"scene\":" + json_path(civil ? civil_path : erg.path) +
                                     ",\"ddc\":" + json_path(tmp.file("ddc")) + "}");
    if (skipped(loaded)) return;
    const std::string id = text(result_of(loaded), "scene");
    f64 elevation[2] = {};
    for (u32 d = 0; d < 2; ++d) {
      const Day& day = days[d];
      char clock[160];
      std::snprintf(clock, sizeof(clock),
                    R"({"time_of_day":12,"date":{"year":%d,"month":%u,"day":%u}})", day.year,
                    day.month, day.day);
      const JsonValue captured = host.call(
          "render.capture", "{\"scene\":\"" + id +
                                "\",\"orbit\":{\"distance\":22},\"width\":64,\"height\":40,"
                                "\"channels\":[\"color\"],\"out_dir\":" +
                                json_path(tmp.path()) + ",\"name\":\"" + (civil ? "c" : "s") +
                                std::to_string(d) + "\",\"clock\":" + clock + "}");
      const JsonValue& result = result_of(captured);
      const JsonValue* sky = member(result, "stats").find("sky");
      REQUIRE_MESSAGE((sky != nullptr && sky->is_object()), "a scene with a sky reports it");
      elevation[d] = real(*sky, "sun_elevation_deg");
      // The solar form's hour is the one asked for and its day the date's day of the year; the
      // civil form's 12 is the clock's, and its reported hour the sun's own (apparent solar time).
      if (!civil) {
        CHECK(std::abs(real(*sky, "hour") - 12.0) < 1.0e-6);
        CHECK(static_cast<u32>(std::floor(real(*sky, "day_of_year"))) == day.day_of_year);
      }
#if ENGINE_CLI_TESTS_SKY
      sky::Ephemeris e;
      if (civil) {
        sky::CivilCalendar calendar;
        calendar.latitude_deg = 43.65;
        calendar.longitude_deg = -79.38;
        calendar.utc_offset_h = -4.0;
        calendar.days_j2000 = sky::days_from_j2000(day.year, day.month, day.day, 12.0, -4.0);
        sky::ephemeris(calendar, 0.0, e);
      } else {
        sky::Calendar calendar;
        calendar.latitude_deg = erg.latitude_deg;
        calendar.day_of_year = static_cast<f64>(day.day_of_year);
        calendar.moon_age_days = erg.moon_age_days;
        sky::ephemeris(calendar, 12.0 * 3600.0, e);
      }
      const f64 expected = std::asin(e.sun.y) * 180.0 / 3.14159265358979323846;
      INFO((civil ? "civil " : "solar ")
           << day.year << "-" << day.month << "-" << day.day << ": reported " << elevation[d]
           << ", ephemeris " << expected);
      CHECK(std::abs(elevation[d] - expected) < 0.01);
#endif
    }
    // Noon at the March equinox stands higher than noon at the December solstice, north of the
    // tropics: two days of one load, not one.
    CHECK(elevation[0] > elevation[1] + 10.0);
  }
  // Not a day of the calendar: refused with the range, before anything is drawn.
  const JsonValue loaded =
      host.call("render.load", "{\"scene\":" + json_path(erg.path) +
                                   ",\"ddc\":" + json_path(tmp.file("ddc")) + "}");
  const std::string id = text(result_of(loaded), "scene");
  const JsonValue refused = host.call(
      "render.capture", "{\"scene\":\"" + id +
                            "\",\"width\":32,\"height\":32,\"channels\":[\"color\"],\"out_dir\":" +
                            json_path(tmp.path()) +
                            ",\"name\":\"bad\",\"clock\":{\"date\":{\"year\":2025,\"month\":2,"
                            "\"day\":29}}}");
  CHECK(error_code(refused) == k_invalid_argument);
  CHECK(error_message(refused).find("clock.date") != std::string::npos);
}

// **`render.capture` names the glTF nodes a frame shows** (G225; assets.md, "Named parts"): a file
// of one quad instanced by three nodes — "left", "right" with `extras`, and one with no name — is
// captured with the ids channel, and `parts` holds the two named ones, each with its pixels and the
// clusters a client picks it by: the pixels of the ids file whose (instance, cluster) is among a
// part's clusters are exactly that part's count, and the unnamed quad's pixels are no part's.
TEST_CASE("render: a capture's parts name the glTF nodes its pixels show") {
  const test::TempDir tmp("engine_render_named_parts");
  std::string bin;
  const auto put = [&bin](const void* data, usize size) {
    bin.append(static_cast<const char*>(data), size);
  };
  const f32 positions[12] = {0, 0, 0, 2, 0, 0, 2, 2, 0, 0, 2, 0};
  const f32 normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
  const u16 indices[6] = {0, 1, 2, 0, 2, 3};
  put(positions, sizeof(positions));
  put(normals, sizeof(normals));
  put(indices, sizeof(indices));
  REQUIRE(write_text(tmp.file("quads.bin"), bin));
  const std::string gltf =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)"
      R"("nodes":[{"name":"tile","children":[1,2,3]},)"
      R"({"name":"left","mesh":0,"translation":[-3,0,0]},)"
      R"({"name":"right","mesh":0,"translation":[0,0,0],"extras":{"id":7}},)"
      R"({"mesh":0,"translation":[3,0,0]}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"indices":2}]}],)"
      R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3",)"
      R"("min":[0,0,0],"max":[2,2,0]},)"
      R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)"
      R"({"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":48,"byteLength":48},)"
      R"({"buffer":0,"byteOffset":96,"byteLength":12}],)"
      R"("buffers":[{"uri":"quads.bin","byteLength":108}]})";
  REQUIRE(write_text(tmp.file("quads.gltf"), gltf));

  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded =
      host.call("render.load", "{\"mesh\":" + json_path(tmp.file("quads.gltf")) +
                                   ",\"cache\":false,\"settings\":{\"shadows\":\"off\"}}");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");
  constexpr u32 k_width = 160;
  constexpr u32 k_height = 120;
  const JsonValue captured =
      host.call("render.capture",
                "{\"scene\":\"" + id +
                    "\",\"camera\":{\"position\":[1,-3,10],\"target\":[1,1,0]},\"width\":" +
                    std::to_string(k_width) + ",\"height\":" + std::to_string(k_height) +
                    ",\"channels\":[\"color\",\"ids\"],\"out_dir\":" + json_path(tmp.path()) +
                    ",\"name\":\"quads\"}");
  const JsonValue& shot = result_of(captured);
  const JsonValue* parts = shot.find("parts");
  REQUIRE(parts != nullptr);
  REQUIRE(parts->size() == 2);
  std::string ids;
  REQUIRE(read_bytes(uri_at(*shot.find("files"), "ids"), ids));
  REQUIRE(ids.size() == usize{k_width} * k_height * 3 * 4);
  const auto word = [&ids](usize at) {
    u32 v = 0;
    std::memcpy(&v, ids.data() + at * 4, 4);
    return v;
  };
  u32 covered = 0;
  for (usize p = 0; p < usize{k_width} * k_height; ++p)
    covered += word(p * 3) != ~u32{0} ? 1u : 0u;
  u32 named = 0;
  const char* const names[2] = {"left", "right"};
  for (usize i = 0; i < 2; ++i) {
    const JsonValue& part = (*parts)[i];
    INFO(names[i]);
    CHECK(text(part, "name") == names[i]);
    CHECK(text(part, "extras") == (i == 1 ? R"({"id":7})" : ""));
    CHECK(number(part, "part") == i);
    const JsonValue* clusters = part.find("clusters");
    REQUIRE(clusters != nullptr);
    REQUIRE(clusters->size() > 0);
    const u64 instance = number(part, "instance");
    u32 picked = 0;
    for (usize p = 0; p < usize{k_width} * k_height; ++p) {
      if (word(p * 3) != instance) continue;
      for (usize c = 0; c < clusters->size(); ++c) {
        u64 cluster = 0;
        REQUIRE((*clusters)[c].get_u64(cluster));
        if (cluster == word(p * 3 + 1)) {
          ++picked;
          break;
        }
      }
    }
    CHECK(number(part, "pixels") > 100);
    CHECK(number(part, "pixels") == picked);
    named += picked;
  }
  // The quad with no name covers pixels too, and they are no part's.
  CHECK(covered > named + 100);
}

// **The two channels a tool measures with** (roadmap T242; renderer.md, "The channels a tool
// measures with"), as a client gets them: four files named in `files`, raw floats of the frame's
// size, the header a reader needs, and the eye the points are from in the result as f64. What the
// numbers are worth is the renderer's own cases (measured_capture_tests.cpp).
TEST_CASE("render: a capture's metres and points come back as floats with the eye") {
  const test::TempDir tmp("engine_render_measured");
  Host host;
  REQUIRE(host.ok);
  const JsonValue loaded = host.call("render.load", R"({"grid":33,"settings":{"raster":"hw"}})");
  if (error_code(loaded) == k_render_unavailable) {
    MESSAGE("render.* unavailable here: " << error_message(loaded));
    return;
  }
  const std::string id = text(result_of(loaded), "scene");
  constexpr usize k_pixels = usize{160} * 120;
  const std::string head = "{\"scene\":\"" + id +
                           "\",\"camera\":{\"position\":[0.125,9.5,14.0625],\"target\":[0,0,0]},"
                           "\"width\":160,\"height\":120,\"out_dir\":" +
                           json_path(tmp.path());
  const JsonValue captured = host.call(
      "render.capture",
      head + R"(,"name":"metres","channels":["ids","depth_m","position_from_eye"]})");
  const JsonValue& shot = result_of(captured);
  const JsonValue& files = member(shot, "files");
  for (const char* key :
       {"depth_m", "depth_m_header", "position_from_eye", "position_from_eye_header"}) {
    REQUIRE_MESSAGE(!uri_at(files, key).empty(), key);
  }
  // The eye is the camera's, exactly as it was given.
  const f64 eye[3] = {0.125, 9.5, 14.0625};
  for (usize a = 0; a < 3; ++a) {
    CHECK(coordinate(shot, "eye", a) == eye[a]);
    CHECK(coordinate(member(shot, "camera"), "position", a) == eye[a]);
  }
  JsonValue header;
  REQUIRE(read_json_file(uri_at(files, "depth_m_header"), header));
  CHECK(text(header, "format") == "engine.renderer.depth_m.v1");
  CHECK(number(header, "words_per_pixel") == 1);
  CHECK(coordinate(header, "eye", 2) == eye[2]);
  REQUIRE(read_json_file(uri_at(files, "position_from_eye_header"), header));
  CHECK(text(header, "format") == "engine.renderer.position_from_eye.v1");
  CHECK(number(header, "words_per_pixel") == 3);
  CHECK(number(header, "covered") == number(shot, "covered"));

  std::string ids;
  std::string metres;
  std::string points;
  REQUIRE(read_bytes(uri_at(files, "ids"), ids));
  REQUIRE(read_bytes(uri_at(files, "depth_m"), metres));
  REQUIRE(read_bytes(uri_at(files, "position_from_eye"), points));
  REQUIRE(ids.size() == k_pixels * 3 * 4);
  REQUIRE(metres.size() == k_pixels * 4);
  REQUIRE(points.size() == k_pixels * 3 * 4);
  u32 covered = 0;
  u32 wrong = 0;
  for (usize p = 0; p < k_pixels; ++p) {
    u32 instance = 0;
    f32 depth_m = 0.0f;
    f32 point[3] = {};
    std::memcpy(&instance, ids.data() + p * 12, 4);
    std::memcpy(&depth_m, metres.data() + p * 4, 4);
    std::memcpy(point, points.data() + p * 12, 12);
    if (instance == ~u32{0}) {
      wrong += std::isinf(depth_m) && std::isinf(point[0]) && depth_m > 0.0f ? 0u : 1u;
      continue;
    }
    ++covered;
    // The axis is the shortest way to a plane across it, so no point is nearer than its depth.
    const f64 reach = std::sqrt(static_cast<f64>(point[0]) * static_cast<f64>(point[0]) +
                                static_cast<f64>(point[1]) * static_cast<f64>(point[1]) +
                                static_cast<f64>(point[2]) * static_cast<f64>(point[2]));
    const bool sound = depth_m > 0.0f && std::isfinite(reach) &&
                       reach >= static_cast<f64>(depth_m) * (1.0 - 1.0e-5);
    wrong += sound ? 0u : 1u;
  }
  CHECK(covered == number(shot, "covered"));
  CHECK(covered > 0);
  CHECK(wrong == 0);

  // A capture that does not ask for them names none of their files, and still says its eye.
  const JsonValue plain = host.call("render.capture", head + R"(,"name":"plain"})");
  const JsonValue& picture = result_of(plain);
  CHECK(uri_at(member(picture, "files"), "depth_m").empty());
  CHECK(uri_at(member(picture, "files"), "position_from_eye").empty());
  CHECK(coordinate(picture, "eye", 1) == eye[1]);
  // The reference integrator has a colour channel alone, and says so of these as of the others.
  CHECK(error_code(host.call(
            "render.capture",
            head + R"(,"name":"none","integrator":"reference","channels":["depth_m"]})")) ==
        k_invalid_argument);
}

// A change of the shadow maps in a running host (roadmap R405, its second part; renderer.md, "A
// settings change swapped at a frame's boundary"): with `renderer.pipelines.swap` on, the default,
// the renderer makes the maps' pipelines on a thread of its own and swaps them in; off, the host
// rebuilds the scene and the renderer as it always has. Either way the call's picture is the bytes
// of a scene loaded in that mode, and the call before it the bytes of the mode it was loaded in.
// Which of the two the host took is read from the pipelines the device made for the change
// (render.scenes' `pipeline_cache.created`): the swap makes the maps' few, the rebuild the whole
// list again, so the swap iteration's count is above zero and below the rebuild iteration's.
TEST_CASE("render: a change of the shadow maps draws what a scene loaded with them draws") {
  const test::TempDir tmp("engine_render_maps_swap");
  const std::string out_dir = tmp.path();
  u64 swap_made = 0;
  const auto created = [](Host& host) {
    const JsonValue* cache = pipeline_cache_of(host);
    REQUIRE(cache != nullptr);
    return number(*cache, "created");
  };
  for (const bool swap : {true, false}) {
    CAPTURE(swap);
    Host host;
    REQUIRE(host.ok);
    if (!swap) {
      const JsonValue set =
          host.call("tunables.set", R"({"name":"renderer.pipelines.swap","value":false})");
      REQUIRE_MESSAGE(error_code(set) == 0, error_message(set));
    }
    const char* k_off = R"({"raster":"hw","shadows":"off"})";
    const char* k_csm = R"({"raster":"hw","shadows":"csm"})";
    const JsonValue plain =
        host.call("render.load", std::string(R"({"grid":33,"settings":)") + k_off + "}");
    if (error_code(plain) == k_render_unavailable) {
      MESSAGE("render.* unavailable here: " << error_message(plain));
      return;
    }
    const JsonValue maps =
        host.call("render.load", std::string(R"({"grid":33,"settings":)") + k_csm + "}");
    if (error_code(maps) != 0 || text(result_of(maps), "shadows") != "csm") {
      MESSAGE("the cascaded maps are unavailable here");
      return;
    }
    const auto shoot = [&](const JsonValue& loaded, const char* settings, const std::string& name) {
      const JsonValue shot = host.call(
          "render.capture", "{\"scene\":\"" + text(result_of(loaded), "scene") +
                                "\",\"width\":160,\"height\":96,\"settings\":" + settings +
                                ",\"out_dir\":" + json_path(out_dir) + ",\"name\":\"" + name +
                                "\"}");
      const std::string png = uri_at(member(result_of(shot), "files"), "color");
      std::string bytes;
      REQUIRE(read_bytes(png, bytes));
      return std::pair<std::string, std::string>{png, bytes};
    };
    const std::string tag = swap ? "swap" : "rebuild";
    const auto loaded_off = shoot(plain, k_off, "off-" + tag);
    const auto loaded_csm = shoot(maps, k_csm, "csm-" + tag);
    CHECK(loaded_off.second != loaded_csm.second);  // the maps shadow something
    // The scene loaded without maps, asked for them and back.
    const u64 before = created(host);
    const auto changed_csm = shoot(plain, k_csm, "changed-csm-" + tag);
    const u64 made = created(host) - before;
    MESSAGE("pipelines made for the change (" << tag << "): " << made);
    if (swap) {
      CHECK(made > 0);  // the maps' depth-only draws, made on the renderer's runner
      swap_made = made;
    } else {
      CHECK(made > swap_made);  // the whole list again: the host did not take the swap
    }
    same_bytes("maps asked of a running host (" + tag + ")", loaded_csm.first, changed_csm.first,
               loaded_csm.second, changed_csm.second);
    const auto changed_off = shoot(plain, k_off, "changed-off-" + tag);
    same_bytes("maps put away in a running host (" + tag + ")", loaded_off.first,
               changed_off.first, loaded_off.second, changed_off.second);
  }
}
