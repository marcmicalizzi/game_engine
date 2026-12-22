// `--tunable water.open_reach=true` on engine-content's command line (roadmap W383;
// docs/subsystems/scene_gen.md, "Water that is joined"; docs/subsystems/apps.md,
// "engine-content --tunable"): a valley that drains into a closed basin below the level of a sea it
// is not joined to. Without the option and with the switch named off the command writes the bytes
// it wrote; with it on the plan is another plan under another key, with no mouth at the sea's level
// in the basin, the network the one made in-process over the held water, the same bytes twice; a
// load's read of the ground with the switch the same way finds that plan and makes none; and what
// the option refuses.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <string>
#include <string_view>
#include <vector>

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
#include <core/schema/json_reflect.h>
#include <domain/channels/channels.h>
#include <domain/scene_gen/exclusion.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/tileset.h>
#include <foundation/tunables/tunables.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <schemas/scene.h>
#include <system_error>
#endif

using namespace engine;

namespace {

struct Output {
  i32 code = -1;
  std::string text;  // stdout with stderr merged into it
};

Output run_reach(const std::vector<std::string>& args) {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv{exe};
  for (const std::string& a : args)
    argv.push_back(a);
  platform::Process p;
  std::string error;
  Output result;
  if (!p.spawn(argv, &error, /*merge_stderr=*/true)) {
    FAIL(error);
    return result;
  }
  p.close_stdin();
  p.read_all(result.text);
  result.code = p.wait();
  return result;
}

bool says(const Output& out, std::string_view what) {
  return out.text.find(what) != std::string::npos;
}

}  // namespace

TEST_CASE("engine-content --tunable: the one name, and the commands that read a scene's water") {
  const std::string on = "water.open_reach=true";
  // A command that reads none: refused before its own parser, whatever it would have said.
  const Output other = run_reach({"info", "nothing.clusters", "--tunable", on});
  CHECK(other.code == 2);
  CHECK_MESSAGE(says(other, "reads a scene's water"), other.text);
  // Another tunable, alone and beside the one taken; a value that is not one; none at all.
  const Output name = run_reach({"channels", "s.json", "o.json", "--tunable", "renderer.lod.px=2"});
  CHECK(name.code == 2);
  CHECK_MESSAGE(says(name, "takes water.open_reach alone, not 'renderer.lod.px'"), name.text);
  const Output both = run_reach({"ground", "sample", "s.json", "--tunable", on + ",jobs.x=1"});
  CHECK(both.code == 2);
  CHECK_MESSAGE(says(both, "not 'jobs.x'"), both.text);
  const Output value =
      run_reach({"channels", "s.json", "o.json", "--tunable", "water.open_reach=9"});
  CHECK(value.code == 2);
  CHECK_MESSAGE(says(value, "--tunable: "), value.text);
  const Output bare = run_reach({"channels", "s.json", "o.json", "--tunable", "water.open_reach"});
  CHECK(bare.code == 2);
  const Output empty = run_reach({"channels", "s.json", "o.json", "--tunable", ""});
  CHECK(empty.code == 2);
  const Output missing = run_reach({"channels", "s.json", "o.json", "--tunable"});
  CHECK(missing.code == 2);
  CHECK_MESSAGE(says(missing, "--tunable needs a value"), missing.text);
  // Taken, and off the line: the command goes on to the scene, which is not there. In every
  // configuration, since the scene reader's commands are in all of them.
  const Output taken = run_reach({"ground", "sample", "--tunable", on, "no-such-scene.json",
                                  "--point", "0,0"});
  CHECK_MESSAGE(taken.code == 1, taken.text);
  CHECK_FALSE(says(taken, "--tunable"));
}

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET

namespace {

constexpr f64 k_level = 0.0;

// `water.open_reach` in this process, put back at the end.
struct Switch {
  Switch() { REQUIRE(tunables::apply_overrides("water.open_reach=true")); }
  Switch(const Switch&) = delete;
  Switch& operator=(const Switch&) = delete;
  ~Switch() { (void)tunables::apply_overrides("water.open_reach=false"); }
};

// A valley along z whose floor falls to a basin two metres under the level at z = 50 and stands
// two over it again at z = 0, between sides of 0.08; and, cut into the west side ten metres up, the
// pit the sea lies in.
tileset::Heightfield valley() {
  tileset::Heightfield field;
  field.width = 129;
  field.height = 257;
  field.spacing_mm = 2000;
  for (u32 z = 0; z < field.height; ++z)
    for (u32 x = 0; x < field.width; ++x) {
      const f64 xx = 2.0 * x, zz = 2.0 * z;
      const f64 bed = zz >= 100 ? .02 * (zz - 100) : (zz >= 50 ? -.04 * (100 - zz) : 2 - .08 * zz);
      f64 h = bed + .08 * std::abs(xx - 128) + .3 * std::sin(xx / 11.0) * std::cos(zz / 23.0);
      if (xx >= 4 && xx <= 20 && zz >= 10 && zz <= 40) h = -3;
      field.data.push_back(static_cast<f32>(h));
    }
  return field;
}

bool in_basin(const WorldPos& p) { return p.x > 60 && p.z < 140; }

const char* const k_scene =
    R"({"format":"engine.scene.v1","name":"valley","terrain":{"provider":"tiles","seed":5,)"
    R"("extent":256,"tiles":{"heightfield":"valley.json","ddc":"ddc","cells":32,"far_levels":0}},)"
    R"("water":[{"name":"sea","level_m":0,"open":true,"shape":{"polygon":)"
    R"([[8,0,14],[16,0,14],[16,0,36],[8,0,36]]}}],)"
    R"("placements":[{"generator":"channels","params":{"name":"valley","seed":2,)"
    R"("region_min":[0,0],"region_max":[256,512],"head_threshold_m2":300}}]})";

std::string file_text(const std::string& path) {
  std::string text;
  REQUIRE_MESSAGE(io::read_file(path, text) == io::Status::Ok, path);
  return text;
}

// The one plan an output names.
std::string plan_of(const std::string& text) {
  JsonValue json;
  REQUIRE(parse_json(text, json).ok);
  const JsonValue* plans = json.find("plans");
  REQUIRE(plans != nullptr);
  REQUIRE(plans->as_array().size() == 1);
  return std::string((*plans)[0].find("plan")->as_string());
}

std::vector<std::string> plans_in(const std::string& ddc) {
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(io::join_path(ddc, "channels"), ec))
    if (entry.path().extension() == ".channel-plan")
      names.push_back(entry.path().filename().generic_string());
  std::sort(names.begin(), names.end());
  return names;
}

// Whether the drawn ground at the basin's middle is under the open body's water, as a load reads
// it: the last line of `ground sample`.
bool basin_wet(const Output& out) {
  REQUIRE_MESSAGE(out.code == 0, out.text);
  const usize at = out.text.rfind("{\"");
  REQUIRE(at != std::string::npos);
  const usize start = out.text.rfind('\n', at);
  JsonValue line;
  REQUIRE_MESSAGE(parse_json(out.text.substr(start == std::string::npos ? 0 : start + 1), line).ok,
                  out.text);
  const JsonValue* kinds = line.find("excluded");
  REQUIRE(kinds != nullptr);
  f64 y = 0;
  REQUIRE(line.find("y_m") != nullptr);
  REQUIRE(line.find("y_m")->get_f64(y));
  CHECK(y < k_level);
  return write_json(*kinds).find("\"water\"") != std::string::npos;
}

}  // namespace

TEST_CASE("engine-content channels --tunable: a basin the sea is not joined to is planned dry") {
  // Not named for the switch: the command prints its paths, and the text is searched for it below.
  const test::TempDir tmp("content_dry_basin");
  REQUIRE(tmp.ok());
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("valley.json"), valley(), error), error);
  const std::string scene = tmp.file("scene.json");
  const std::string ddc = tmp.file("ddc");
  REQUIRE(io::write_file_atomic(scene, k_scene) == io::Status::Ok);
  const auto cook = [&](const std::string& out, const std::vector<std::string>& more) {
    std::vector<std::string> args{"channels", scene, tmp.file(out), "--min-area-m2",
                                  "0",        "--cut", "--ddc",     ddc};
    args.insert(args.end(), more.begin(), more.end());
    const Output got = run_reach(args);
    REQUIRE_MESSAGE(got.code == 0, got.text);
    return got;
  };

  // **Off is the command as it was**: no option and the option saying false, one text and one
  // plan, and not a word on stderr.
  const Output plain = cook("plain.json", {});
  const Output off = cook("off.json", {"--tunable", "water.open_reach=false"});
  CHECK_FALSE(says(plain, "open_reach"));
  CHECK_FALSE(says(off, "open_reach"));
  const std::string plain_text = file_text(tmp.file("plain.json"));
  CHECK(plain_text == file_text(tmp.file("off.json")));
  CHECK(plans_in(ddc).size() == 1);

  // On: another plan under another key, the first left where it was; the same bytes again, read
  // from the cache.
  const Output on = cook("on.json", {"--tunable", "water.open_reach=true"});
  MESSAGE(on.text);
  CHECK(says(on, "the open water cannot get to"));
  const std::string on_text = file_text(tmp.file("on.json"));
  const std::string plain_plan = plan_of(plain_text), on_plan = plan_of(on_text);
  CHECK(plain_plan != on_plan);
  CHECK(on_text != plain_text);
  const std::vector<std::string> cooked = plans_in(ddc);
  CHECK(cooked.size() == 2);
  cook("again.json", {"--tunable", "water.open_reach=true"});
  CHECK(on_text == file_text(tmp.file("again.json")));
  CHECK(plans_in(ddc) == cooked);

  // **A load's ground finds the plan the cook made**: the scene read as far as its ground, whose
  // entry names no plan and so plans its own cuts, with the switch the same way. No third plan, and
  // the basin's middle under the sea without the switch and out of it with it. The command stops
  // before the placements, so what a whole load asks after its cuts is not held here.
  CHECK(basin_wet(run_reach({"ground", "sample", scene, "--point", "128,60", "--ddc", ddc})));
  CHECK(plans_in(ddc) == cooked);
  CHECK_FALSE(basin_wet(run_reach({"ground", "sample", scene, "--point", "128,60", "--ddc", ddc,
                                   "--tunable", "water.open_reach=true"})));
  CHECK(plans_in(ddc) == cooked);

  // The networks in-process over the same ground, with the sea everywhere below its level and held.
  JsonValue scene_json;
  REQUIRE(parse_json(k_scene, scene_json).ok);
  scene::Terrain terrain;
  schema::ReadContext reader;
  REQUIRE(schema::from_json(terrain, *scene_json.find("terrain"), reader));
  const auto* provider = scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(provider != nullptr);
  scene_gen::Context context;
  const std::string dir = tmp.path();
  context.dir = dir;
  context.ddc = ddc;
  context.world_seed = terrain.seed;
  scene_gen::GroundProvider ground;
  REQUIRE_MESSAGE(provider->make(terrain, context, ground, &error), error);
  scene::WaterBody sea;
  schema::ReadContext body_reader;
  REQUIRE(schema::from_json(sea, (*scene_json.find("water"))[0], body_reader));
  channels::ChannelLayer layer;
  schema::ReadContext layer_reader;
  REQUIRE(
      schema::from_json(layer, *(*scene_json.find("placements"))[0].find("params"), layer_reader));
  // The links that end at the sea's level in the basin.
  const auto sea_mouths = [&](const channels::ChannelNetwork& network) {
    u32 count = 0;
    for (const channels::ChannelLink& link : network.links)
      if (link.mouth && !link.line.empty() && std::abs(link.mouth_level - k_level) < 1e-6 &&
          in_basin(link.line.back().at))
        ++count;
    return count;
  };
  const auto edits_of = [&](const std::string& text) {
    JsonValue json;
    REQUIRE(parse_json(text, json).ok);
    REQUIRE(json.find("edits") != nullptr);
    return write_json(*json.find("edits"));
  };
  scene_gen::Exclusion water;
  REQUIRE(water.build({}, {&sea, 1}, {}, &error));
  channels::ChannelNetwork drowned;
  REQUIRE_MESSAGE(channels::plan_channels(layer, ground.view(), terrain.seed, nullptr, drowned,
                                          error, &water),
                  error);
  CHECK(sea_mouths(drowned) >= 1);
  CHECK(write_json(channels::terrain_cuts_json(layer, drowned)) == edits_of(plain_text));
  {
    const Switch reach;
    scene_gen::OpenReachReport report;
    REQUIRE(scene_gen::hold_open_water({&sea, 1}, static_cast<f64>(terrain.extent), ground.view(),
                                       nullptr, water, &report));
    CHECK(report.dry_nodes > 0);
  }
  channels::ChannelNetwork held;
  REQUIRE_MESSAGE(channels::plan_channels(layer, ground.view(), terrain.seed, nullptr, held, error,
                                          &water),
                  error);
  CHECK(sea_mouths(held) == 0);
  CHECK(write_json(channels::terrain_cuts_json(layer, held)) == edits_of(on_text));
}

#else

TEST_CASE("engine-content channels --tunable: a basin the sea is not joined to is planned dry") {
  MESSAGE("no channels capability or tiles ground provider in this configuration");
}

#endif
