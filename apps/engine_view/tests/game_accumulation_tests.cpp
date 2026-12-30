// The frame accumulation as a game's own setting, with no GPU and no window (hotload ABI 15,
// roadmap R496; game_accumulation.h; docs/subsystems/apps.md, "The accumulation, switched by a
// game"): the fixture walk_poc_accumulation ticked by hand through the runner, and what it reads
// and is answered in a live session, in every run that stays native, and in a replay. The switch
// itself is the renderer's and its cases are its own (accumulation_switch_tests.cpp).

#include "../flags.h"
#include "../fly_camera.h"
#include "../game_accumulation.h"
#include "../game_runner.h"

#include <core/json/json.h>
#include <domain/gfx/device.h>
#include <foundation/input/input.h>
#include <foundation/tunables/tunables.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/settings.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

using namespace engine;

// Compiled only with the hotload capability, and the path is there only with the fixture.
#ifdef WALK_POC_ACCUMULATION_PATH

namespace {

// What the session resolved, as `say_movable` writes it for a run that named nothing.
hotload::GraphicsState resolved_state(const char* name, const char* kept = "") {
  hotload::GraphicsState s;
  std::snprintf(s.accumulation, sizeof s.accumulation, "%s", name);
  std::snprintf(s.accumulation_reason, sizeof s.accumulation_reason, "%s", kept);
  s.accumulation_movable = kept[0] == '\0' ? 1u : 0u;
  return s;
}

view::AccumulationRun live() {
  view::AccumulationRun run;
  run.native = nullptr;
  return run;
}

struct Session {
  test::TempDir tmp{"game_accumulation"};
  input::ActionMap map = view::default_fly_map();
  view::GameRunner runner;
  u64 tick = 0;
  std::string error;

  bool start(const view::AccumulationRun& run) {
    const std::filesystem::path from(WALK_POC_ACCUMULATION_PATH);
    const std::string module = tmp.file("walk_poc_accumulation" + from.extension().string());
    std::error_code ec;
    std::filesystem::copy_file(from, std::filesystem::path(module),
                               std::filesystem::copy_options::overwrite_existing, ec);
    REQUIRE_MESSAGE(!ec, ec.message());
    view::GameRunner::Config config;
    config.module = module;
    config.shadow_directory = tmp.file("shadow");
    config.accumulation = run;
    return runner.start(config, map, 240, &error);
  }
  void walk(u32 n) {
    for (u32 i = 0; i < n; ++i) {
      view::GameTickInput in;
      in.tick = ++tick;
      runner.tick(in);
    }
  }
  JsonValue graphics() const {
    const JsonValue summary = runner.summary_json();
    const JsonValue* g = summary.find("graphics");
    REQUIRE(g != nullptr);
    return *g;
  }
};

bool in_bundle() {
  if (test::bundle_root().empty()) return false;
  MESSAGE("game accumulation: game modules are not part of a test bundle; skipped");
  return true;
}

std::string text(const JsonValue& v, const char* block, const char* field) {
  const JsonValue* b = v.find(block);
  const JsonValue* f = b != nullptr ? b->find(field) : nullptr;
  return f != nullptr && f->is_string() ? std::string(f->as_string()) : std::string("missing");
}

f64 number(const JsonValue& v, const char* field) {
  const JsonValue* f = v.find(field);
  f64 out = -1.0;
  return f != nullptr && f->get_f64(out) ? out : -1.0;
}

std::string word(const JsonValue& v, const char* field) {
  const JsonValue* f = v.find(field);
  return f != nullptr && f->is_string() ? std::string(f->as_string()) : std::string("missing");
}

constexpr f64 k_ok = 0.0;
constexpr f64 k_unsupported = 4.0;

}  // namespace

// Red with a request that is recorded and not applied, one that buries a pending request, `mean`
// taken, or a setting that outlives its run.
TEST_CASE("game accumulation: a live game reads its setting back and a new run starts it over") {
  if (in_bundle()) return;
  Session s;
  REQUIRE_MESSAGE(s.start(live()), s.error);
  s.runner.set_graphics(resolved_state("off"), true, false);
  s.walk(4);
  CHECK(word(s.graphics(), "accumulation") == "on");
  CHECK(s.runner.graphics_requests() == 0);  // applied, not pending
  s.walk(3);
  CHECK(word(s.graphics(), "accumulation") == "off");
  CHECK(s.runner.graphics_requests() == 1);  // the maps beside it are pending
  s.walk(100);
  CHECK(word(s.graphics(), "accumulation") == "on");
  s.walk(1680 - 107);
  REQUIRE(s.runner.ended());
  const JsonValue& r = s.runner.result();
  CHECK(text(r, "start", "set") == "off");
  CHECK(number(*r.find("start"), "movable") == 1.0);
  CHECK(number(r, "mean") == k_unsupported);
  CHECK(number(r, "unknown") == k_unsupported);
  CHECK(number(r, "on") == k_ok);
  CHECK(text(r, "after_on", "set") == "on");
  CHECK(number(r, "with_shadows") == k_ok);
  CHECK(number(r, "off") == k_ok);
  CHECK(text(r, "after_off", "set") == "off");
  CHECK(text(r, "end", "set") == "off");
  const JsonValue g = s.graphics();
  CHECK(number(g, "accumulation_requests") == 5.0);
  CHECK(number(g, "refused_requests") == 2.0);
  CHECK(number(g, "accumulation_held") == 0.0);
  CHECK(word(g, "accumulation_reason").empty());
  // The next run asks it all again and is answered the same.
  const std::string first = write_json(r);
  REQUIRE(s.runner.new_run());
  s.walk(1680);
  REQUIRE(s.runner.ended());
  CHECK(write_json(s.runner.result()) == first);
  // A run that ends with it on leaves the next one the session's own.
  hotload::GraphicsState state = resolved_state("off");
  view::GameAccumulation accumulation;
  accumulation.begin(live());
  accumulation.said(state);
  accumulation.set("on", state);
  CHECK(std::string_view(state.accumulation) == "on");
  accumulation.restart(state);
  CHECK(std::string_view(state.accumulation) == "off");
  CHECK(state.accumulation_movable == 1);
}

// Red with a run that measures or captures handing its pictures to a game, and with a refusal that
// gives no reason.
TEST_CASE("game accumulation: a run that is not a live window refuses a game, and says why") {
  if (in_bundle()) return;
  view::Options window;
  CHECK(view::accumulation_run(window, true, nullptr).native == nullptr);
  view::Options offscreen;
  offscreen.offscreen = true;
  view::Options measured;
  measured.benchmark = "frames.jsonl";
  view::Options flown;
  flown.camera_path = "path.json";
  CHECK(view::accumulation_run(flown, true, nullptr).native == nullptr);  // only starts there
  view::Options captured;
  captured.capture = "out.png";
  view::Options marked;
  marked.marker_captures = "markers";
  struct Case {
    const view::Options* options;
    bool session;
    const char* reason;
  };
  const Case cases[] = {{&window, false, "no live window"}, {&offscreen, true, "no live window"},
                        {&measured, true, "benchmark"},     {&flown, false, "benchmark"},
                        {&captured, true, "capture"},       {&marked, true, "capture"}};
  for (const Case& c : cases) {
    CAPTURE(std::string(c.reason));
    const view::AccumulationRun run = view::accumulation_run(*c.options, c.session, nullptr);
    REQUIRE(run.native != nullptr);
    CHECK(std::string_view(run.native).find(c.reason) != std::string_view::npos);
    Session s;
    REQUIRE_MESSAGE(s.start(run), s.error);
    s.runner.set_graphics(resolved_state("off"), true, false);
    s.walk(1680);
    REQUIRE(s.runner.ended());
    const JsonValue& r = s.runner.result();
    CHECK(number(*r.find("start"), "movable") == 0.0);
    CHECK(number(r, "on") == k_unsupported);
    CHECK(number(r, "with_shadows") == k_unsupported);  // all of a request or none of it
    CHECK(text(r, "after_on", "set") == "off");
    const JsonValue g = s.graphics();
    CHECK(word(g, "accumulation_reason") == run.native);
    CHECK(word(g, "last_refused") == run.native);
    CHECK(number(g, "accumulation_requests") == 0.0);
    CHECK(number(g, "requests") == 0.0);
  }
  // Before there is a device the module is told so, as for the white.
  Session early;
  REQUIRE_MESSAGE(early.start(live()), early.error);
  early.walk(3);
  CHECK(number(early.graphics(), "refused_requests") == 3.0);
}

// The run's own word first, as for the white: through the settings a session resolves.
TEST_CASE("game accumulation: who named the accumulation decides whether a game may move it") {
  const auto said = [](renderer::RasterMode raster) {
    renderer::SceneData data;
    renderer::RenderSettings settings;
    settings.raster = raster;
    gfx::DeviceFeatures features;
    features.mesh_shader = true;  // without them the direct path asked for is the vertex path
    renderer::ResolvedSettings resolved;
    renderer::resolve_settings(settings, features, &data, resolved);
    hotload::GraphicsState out;
    view::say_movable(resolved, out);
    return out;
  };
  tunables::Tunable* const run = tunables::find("renderer.reconstruction.accumulation");
  REQUIRE(run != nullptr);
  tunables::Tunable* const provider = tunables::find("renderer.reconstruction.provider");
  REQUIRE(provider != nullptr);
  run->note_named(false);  // whatever a case before this one did in this process
  provider->note_named(false);
  const hotload::GraphicsState neither = said(renderer::RasterMode::Vertex);
  CHECK(std::string_view(neither.accumulation) == "off");
  CHECK(neither.accumulation_movable == 1);
  CHECK(neither.accumulation_reason[0] == '\0');
  // The accumulation by its provider's name is the run's word too.
  CHECK(tunables::apply_overrides("renderer.reconstruction.provider=engine"));
  const hotload::GraphicsState by_name = said(renderer::RasterMode::Vertex);
  CHECK(std::string_view(by_name.accumulation) == "on");
  CHECK(by_name.accumulation_movable == 0);
  CHECK(std::string_view(by_name.accumulation_reason).find("the run named it") !=
        std::string_view::npos);
  provider->reset();
  provider->note_named(false);
  const hotload::GraphicsState direct = said(renderer::RasterMode::Direct);
  CHECK(direct.accumulation_movable == 0);
  CHECK(std::string_view(direct.accumulation_reason).find("direct") != std::string_view::npos);
  std::string before;
  run->append_value(before);
  // `off` first, which changes nothing: a run that names the default has named it all the same.
  for (const char* named : {"off", "on", "mean"}) {
    CAPTURE(std::string(named));
    run->note_named(false);
    CHECK(tunables::apply_overrides(std::string("renderer.reconstruction.accumulation=") + named));
    const hotload::GraphicsState state = said(renderer::RasterMode::Vertex);
    CHECK(std::string_view(state.accumulation) == named);
    CHECK(state.accumulation_movable == 0);
    CHECK(std::string_view(state.accumulation_reason).find("the run named it") !=
          std::string_view::npos);
  }
  CHECK(run->set_from_text(before));
  run->note_named(false);
}

// **A recorded game takes one course** (the row's own condition for a replay): what a live session
// told its game goes through the header and back, and the replay's game is answered the same on
// every tick, whatever this machine resolved. Red with a replay that refuses what was taken.
TEST_CASE("game accumulation: a replay answers its game as the recorded session did") {
  if (in_bundle()) return;
  for (const bool movable : {true, false}) {
    CAPTURE(movable);
    Session recorded;
    REQUIRE_MESSAGE(recorded.start(live()), recorded.error);
    recorded.runner.set_graphics(resolved_state(movable ? "off" : "on", movable ? "" : "the run's"),
                                 true, false);
    view::SessionHeader header;
    header.has_game = true;
    header.game_module = "walk_poc_accumulation";
    header.game_build = 1;
    header.game_accumulation = recorded.runner.accumulation_recording();
    recorded.walk(1680);
    REQUIRE(recorded.runner.ended());

    view::SessionHeader read;
    std::string error;
    REQUIRE_MESSAGE(view::session_from_json(view::session_to_json(header), read, &error), error);
    REQUIRE(read.game_accumulation.is_object());
    view::Options options;
    options.offscreen = true;
    const view::AccumulationRun run = view::accumulation_run(options, true, &read);
    CHECK(run.replay);
    REQUIRE(run.native != nullptr);  // nothing of it reaches the renderer
    Session replayed;
    REQUIRE_MESSAGE(replayed.start(run), replayed.error);
    replayed.runner.set_graphics(resolved_state("off", "whatever this run says"), true, false);
    replayed.walk(1680);
    REQUIRE(replayed.runner.ended());
    CHECK(write_json(replayed.runner.result()) == write_json(recorded.runner.result()));
    CHECK(write_json(replayed.runner.accumulation_recording()) ==
          write_json(header.game_accumulation));
  }
}

// A recording from before the block: its header reads and writes as it did, and its game, which
// could not have been told of the setting, is refused.
TEST_CASE("game accumulation: a recording with no word of it is a header unchanged") {
  view::SessionHeader header;
  header.has_game = true;
  header.game_module = "walk_poc";
  header.game_build = 1;
  const JsonValue written = view::session_to_json(header);
  REQUIRE(written.find("game") != nullptr);
  CHECK(written.find("game")->find("accumulation") == nullptr);
  view::SessionHeader read;
  std::string error;
  REQUIRE_MESSAGE(view::session_from_json(written, read, &error), error);
  CHECK_FALSE(read.game_accumulation.is_object());
  hotload::GraphicsState state = resolved_state("off");
  view::GameAccumulation accumulation;
  accumulation.begin(view::accumulation_run(view::Options{}, true, &read));
  accumulation.said(state);
  CHECK(state.accumulation_movable == 0);
  CHECK(accumulation.refuses("on", true) != nullptr);
  CHECK(accumulation.refuses("", true) == nullptr);
  // And one that is no object is refused, as the block's other fields are.
  JsonValue bad = written;
  JsonValue game = *written.find("game");
  game.set("accumulation", "on");
  bad.set("game", std::move(game));
  CHECK_FALSE(view::session_from_json(bad, read, &error));
  CHECK(error.find("accumulation") != std::string::npos);
}

#endif  // WALK_POC_ACCUMULATION_PATH
