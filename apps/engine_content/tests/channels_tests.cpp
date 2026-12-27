// `engine-content channels` end to end (docs/subsystems/channels.md, "The water's description"):
// a scene over an authored valley, its `channels` placement run by the subcommand, and the blocks
// it writes held to the network the placement generator plans in this process — the same function
// over the same ground, so the same text.
#include <core/json/json.h>
#include <core/platform/process.h>
#include <foundation/io/vfs.h>

#include <doctest/doctest.h>
#include <test_paths.h>
#include <test_temp_dir.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
#include <core/schema/json_reflect.h>
#include <domain/channels/channels.h>
#include <domain/scene_gen/scene_gen.h>
#include <domain/tileset/tileset.h>

#include <schemas/scene.h>
#endif

using namespace engine;
namespace {
struct Output {
  i32 code = -1;
  std::string text;
};
Output run(std::vector<std::string> args) {
  const std::string exe = test::app_path(ENGINE_APP_PATH);
  std::vector<std::string_view> argv{exe};
  for (const auto& a : args)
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
}  // namespace

TEST_CASE("engine-content channels writes the network's WaterChannel blocks") {
#if !ENGINE_CONTENT_CHANNELS
  const auto result = run({"channels", "scene.json", "out.json"});
  CHECK(result.code != 0);
  CHECK(result.text.find("channels capability") != std::string::npos);
#elif !ENGINE_CONTENT_TILESET
  MESSAGE("no tiles ground provider in this configuration");
#else
  test::TempDir tmp("channels_cmd");
  REQUIRE(tmp.ok());
  // A valley falling 1 % toward z = 0, its floor at x = 128 m, sides at 8 %.
  tileset::Heightfield field;
  field.width = 129;
  field.height = 257;
  field.spacing_mm = 2000;
  for (u32 z = 0; z < field.height; ++z)
    for (u32 x = 0; x < field.width; ++x) {
      const f64 xx = 2.0 * x, zz = 2.0 * z;
      field.data.push_back(static_cast<f32>(.01 * zz + .08 * std::abs(xx - 128) +
                                            .3 * std::sin(xx / 11.0) * std::cos(zz / 23.0)));
    }
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(tmp.file("valley.json"), field, error), error);
  const std::string scene =
      R"({"format":"engine.scene.v1","name":"valley","terrain":{"provider":"tiles","seed":5,)"
      R"("tiles":{"heightfield":"valley.json","ddc":"ddc","cells":32,"far_levels":0}},)"
      R"("placements":[{"generator":"channels","params":{"name":"valley","seed":2,)"
      R"("region_min":[0,0],"region_max":[256,512],"head_threshold_m2":300}}]})";
  REQUIRE(io::write_file_atomic(tmp.file("scene.json"), scene) == io::Status::Ok);
  const auto out = run({"channels", tmp.file("scene.json"), tmp.file("out.json"), "--min-area-m2",
                        "0", "--stage", "0.5"});
  REQUIRE_MESSAGE(out.code == 0, out.text);
  CHECK(out.text.find("\"heads\"") != std::string::npos);
  std::string text;
  REQUIRE(io::read_file(tmp.file("out.json"), text) == io::Status::Ok);
  JsonValue written;
  REQUIRE(parse_json(text, written).ok);
  const JsonValue* blocks = written.find("water_channels");
  REQUIRE(blocks != nullptr);
  REQUIRE(blocks->is_array());
  REQUIRE_FALSE(blocks->as_array().empty());
  // The same network in this process, over the same provider.
  JsonValue scene_json;
  REQUIRE(parse_json(scene, scene_json).ok);
  scene::Terrain terrain;
  schema::ReadContext reader;
  REQUIRE(schema::from_json(terrain, *scene_json.find("terrain"), reader));
  const auto* provider = scene_gen::GeneratorRegistry::global().find_ground("tiles");
  REQUIRE(provider != nullptr);
  scene_gen::Context context;
  const std::string dir = tmp.path();
  context.dir = dir;
  context.world_seed = terrain.seed;
  scene_gen::GroundProvider ground;
  REQUIRE_MESSAGE(provider->make(terrain, context, ground, &error), error);
  channels::ChannelLayer layer;
  schema::ReadContext layer_reader;
  REQUIRE(
      schema::from_json(layer, *(*scene_json.find("placements"))[0].find("params"), layer_reader));
  channels::ChannelNetwork network;
  REQUIRE_MESSAGE(
      channels::plan_channels(layer, ground.view(), terrain.seed, nullptr, network, error), error);
  // W91: the subcommand fits the ribbon to the ground it planned over.
  const scene_gen::Ground view = ground.view();
  CHECK(write_json(channels::water_channels_json(layer, network, 0, .5f, false, &view)) ==
        write_json(*blocks));
  // Each block has the contract's six fields, one value per point.
  for (const JsonValue& b : blocks->as_array()) {
    const auto n = b.find("points")->as_array().size();
    CHECK(b.find("width_m")->as_array().size() == n);
    CHECK(b.find("depth_m")->as_array().size() == n);
    CHECK(b.find("slope")->as_array().size() == n);
    CHECK(b.find("name")->is_string());
    CHECK(b.find("seed") != nullptr);
  }
  // A scene with no channels placement, and a bad flag, are refused.
  REQUIRE(io::write_file_atomic(tmp.file("bare.json"),
                                R"({"format":"engine.scene.v1","name":"bare","terrain":)"
                                R"({"provider":"tiles","tiles":{"heightfield":"valley.json",)"
                                R"("ddc":"ddc","cells":32,"far_levels":0}}})") == io::Status::Ok);
  CHECK(run({"channels", tmp.file("bare.json"), tmp.file("bare-out.json")}).code == 1);
  CHECK(run({"channels", tmp.file("scene.json"), tmp.file("x.json"), "--stage", "2"}).code == 2);
#endif
}

#if ENGINE_CONTENT_CHANNELS && ENGINE_CONTENT_TILESET
namespace {
// The JSON line a command prints, among what it says on stderr.
JsonValue printed_line(const std::string& text) {
  usize at = 0;
  while (at < text.size() && text.compare(at, 2, "{\"") != 0) {
    const usize next = text.find('\n', at);
    if (next == std::string::npos) break;
    at = next + 1;
  }
  const usize end = std::min(text.find('\n', at), text.size());
  JsonValue line;
  REQUIRE_MESSAGE(parse_json(text.substr(at, end - at), line).ok, text);
  return line;
}
f64 number_at(const JsonValue& o, const char* key) {
  f64 out = 0;
  REQUIRE(o.find(key) != nullptr);
  REQUIRE(o.find(key)->get_f64(out));
  return out;
}

// A valley of a test's size for the cases of courses inside a larger stream's flood bed (W450).
// Sides at 8 % that drain 256 m^2 a lattice row at the most, 20 m^2 of area times slope: under the
// threshold of 30, so no channel begins on them and the valley's floor, at 1 %, carries one from
// where it drains 3,000 m^2, some seven rows of four metres down its 256 m.
void write_small_valley(const std::string& path) {
  tileset::Heightfield field;
  field.width = 65;
  field.height = 129;
  field.spacing_mm = 2000;
  for (u32 z = 0; z < field.height; ++z)
    for (u32 x = 0; x < field.width; ++x)
      field.data.push_back(static_cast<f32>(.01 * (2.0 * z) + .08 * std::abs(2.0 * x - 64)));
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(path, field, error), error);
}
// Its scene, `flow` with what follows its stage and runoff.
std::string small_valley_scene(const std::string& more_flow) {
  return R"({"format":"engine.scene.v1","name":"valley","terrain":{"provider":"tiles","seed":5,)"
         R"("tiles":{"heightfield":"valley.json","cells":32,"far_levels":0}},)"
         R"("placements":[{"generator":"channels","params":{"name":"valley","seed":2,)"
         R"("region_min":[0,0],"region_max":[128,256],"head_threshold_m2":30,)"
         R"("flow":{"stage":100,"runoff_l_s_km2":200)" +
         more_flow + "}}}]}";
}
}  // namespace
#endif

// W450 (channels.md, "A small stream inside a larger one's flood bed"): both commands print the
// count and name the course, and nothing they write is moved by it. No ground of a test's size
// plans a stream wide enough for a flood bed, so the plan is the one the command made with its
// longest link given a bed and followed, 2 m to its side, by a copy that drains a tenth as much:
// the file the commands read in place of planning, under the key they made it by.
TEST_CASE("engine-content channels and flow solve name a small stream in a larger one's bed") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels or no tiles ground provider in this configuration");
#else
  test::TempDir tmp("channels_in_beds");
  REQUIRE(tmp.ok());
  std::string error;
  write_small_valley(tmp.file("valley.json"));
  REQUIRE(io::write_file_atomic(tmp.file("scene.json"), small_valley_scene("")) == io::Status::Ok);
  const std::string ddc = tmp.file("ddc");
  const auto channels_run = [&](const char* out) {
    return run(
        {"channels", tmp.file("scene.json"), tmp.file(out), "--min-area-m2", "0", "--ddc", ddc});
  };
  // As planned: no link is 2 m wide, so there is no flood bed and nothing is in one.
  const auto bare = channels_run("bare.json");
  REQUIRE_MESSAGE(bare.code == 0, bare.text);
  const JsonValue bare_line = printed_line(bare.text);
  REQUIRE(number_at(bare_line, "flood_bed_m") == 0.0);
  REQUIRE(bare_line.find("in_beds") != nullptr);
  CHECK(number_at(*bare_line.find("in_beds"), "links") == 0.0);
  CHECK(number_at(*bare_line.find("in_beds"), "courses") == 0.0);
  CHECK(number_at(*bare_line.find("in_beds"), "entries_uncounted") == 0.0);
  CHECK(bare_line.find("in_beds")->find("list")->size() == 0);
  CHECK(bare.text.find("inside the flood bed of") == std::string::npos);

  // The plan's file, read, given the two lines and written back under its own key.
  const std::string key((*bare_line.find("plans"))[0].as_string());
  const std::string plan_file = ddc + "/channels/plan-" + key + ".channel-plan";
  std::string bytes;
  REQUIRE(io::read_file(plan_file, bytes) == io::Status::Ok);
  channels::ChannelPlan plan;
  REQUIRE_MESSAGE(channels::read_plan(bytes, plan, error), error);
  REQUIRE_FALSE(plan.network.links.empty());
  u32 longest = 0;
  for (u32 k = 0; k < plan.network.links.size(); ++k)
    if (plan.network.links[k].line.size() > plan.network.links[longest].line.size()) longest = k;
  channels::ChannelLink stream = plan.network.links[longest];
  stream.trunk = ~0u;
  stream.keep = stream.line.size();
  stream.flood_left.assign(stream.line.size(), 4.0f);
  stream.flood_right.assign(stream.line.size(), 4.0f);
  channels::ChannelLink beside = stream;
  beside.flood_left.assign(stream.line.size(), 0.0f);
  beside.flood_right.assign(stream.line.size(), 0.0f);
  f64 length = 0;
  for (u32 i = 0; i < beside.line.size(); ++i) {
    beside.line[i].at.x += 2.0;
    beside.line[i].area_m2 *= 0.1f;
    if (i > 0)
      length += std::hypot(beside.line[i].at.x - beside.line[i - 1].at.x,
                           beside.line[i].at.z - beside.line[i - 1].at.z);
  }
  // The premises: every point of the copy stands 2 m from the stream's own, in a bed that reaches
  // 4 m all along it, and the line is several of that bed's widths long.
  REQUIRE_MESSAGE(length > 4 * 8.0, length);
  plan.network.links.clear();
  plan.network.links.push_back(stream);
  plan.network.links.push_back(beside);
  REQUIRE(io::write_file_atomic(plan_file, channels::plan_bytes(plan)) == io::Status::Ok);

  const auto holds_the_course = [&](const JsonValue& line, const std::string& text) {
    const JsonValue& in_beds = *line.find("in_beds");
    CHECK(number_at(in_beds, "links") == 1.0);
    CHECK(number_at(in_beds, "courses") == 1.0);
    CHECK(number_at(in_beds, "farther_along_than_wide") == 1.0);
    CHECK(number_at(in_beds, "crossings") == 0.0);  // it begins and ends in the bed
    CHECK(std::fabs(number_at(in_beds, "course_m") - length) <= 0.001);
    const JsonValue& list = *in_beds.find("list");
    REQUIRE(list.size() == 1);
    CHECK(list[0].find("link")->as_string() == "valley link 1");
    REQUIRE(list[0].find("beds") != nullptr);
    const JsonValue& beds = *list[0].find("beds");
    REQUIRE(beds.size() == 1);
    CHECK(beds[0].find("inside")->as_string() == "valley link 0");
    CHECK(number_at(beds[0], "bed_width_m") == 8.0);
    CHECK(number_at(beds[0], "along_m") > 8.0);
    CHECK(text.find("placements 0: valley link 1 runs ") != std::string::npos);
    CHECK(text.find(" inside the flood bed of valley link 0, ") != std::string::npos);
  };
  const auto counted = channels_run("counted.json");
  REQUIRE_MESSAGE(counted.code == 0, counted.text);
  const JsonValue counted_line = printed_line(counted.text);
  REQUIRE(number_at(counted_line, "planned") == 0.0);  // the file was read
  REQUIRE(number_at(counted_line, "links") == 2.0);
  holds_the_course(counted_line, counted.text);

  const auto solved =
      run({"flow", "solve", tmp.file("scene.json"), tmp.file("flow.json"), "--ddc", ddc});
  REQUIRE_MESSAGE(solved.code == 0, solved.text);
  const JsonValue solved_line = printed_line(solved.text);
  REQUIRE(number_at(solved_line, "links") == 2.0);
  holds_the_course(solved_line, solved.text);
  // The files hold what they held: the count is the printed line's and stderr's alone.
  for (const char* name : {"counted.json", "flow.json"}) {
    std::string written;
    REQUIRE(io::read_file(tmp.file(name), written) == io::Status::Ok);
    CHECK(written.find("in_beds") == std::string::npos);
  }
#endif
}

// W450: an entry whose `flow` names a source that stands on no channel has no discharge to tell the
// larger stream by. `channels` planned such an entry before it counted, so it still does: it says
// its courses are not counted, and writes the blocks it writes without the source. The solve, which
// needs that source's water, refuses the entry.
TEST_CASE("engine-content channels plans an entry whose courses in beds it cannot count") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels or no tiles ground provider in this configuration");
#else
  test::TempDir tmp("channels_uncounted");
  REQUIRE(tmp.ok());
  write_small_valley(tmp.file("valley.json"));
  const std::string ddc = tmp.file("ddc");
  // The valley ends 256 m down z, and a source joins a channel no farther off than 25 m.
  const std::string far_spring =
      R"(,"snap_m":25,"sources":[{"name":"far spring","at":[64,0,900],"flow_m3s":0.02}])";
  REQUIRE(io::write_file_atomic(tmp.file("near.json"), small_valley_scene("")) == io::Status::Ok);
  REQUIRE(io::write_file_atomic(tmp.file("far.json"), small_valley_scene(far_spring)) ==
          io::Status::Ok);
  const auto channels_run = [&](const char* scene, const char* out) {
    return run({"channels", tmp.file(scene), tmp.file(out), "--min-area-m2", "0", "--ddc", ddc});
  };
  const std::string uncounted =
      "placements 0: its courses inside a larger stream's flood bed are not counted: "
      "engine.channels: the source \"far spring\" stands on no channel: ";

  const auto counted = channels_run("near.json", "near-out.json");
  REQUIRE_MESSAGE(counted.code == 0, counted.text);
  const JsonValue counted_line = printed_line(counted.text);
  REQUIRE(number_at(counted_line, "links") >= 1.0);
  REQUIRE(counted_line.find("in_beds") != nullptr);
  CHECK(number_at(*counted_line.find("in_beds"), "entries_uncounted") == 0.0);
  CHECK(counted.text.find("are not counted") == std::string::npos);

  const auto planned = channels_run("far.json", "far-out.json");
  REQUIRE_MESSAGE(planned.code == 0, planned.text);
  const JsonValue planned_line = printed_line(planned.text);
  CHECK(number_at(planned_line, "links") == number_at(counted_line, "links"));
  REQUIRE(planned_line.find("in_beds") != nullptr);
  CHECK(number_at(*planned_line.find("in_beds"), "entries_uncounted") == 1.0);
  CHECK(number_at(*planned_line.find("in_beds"), "courses") == 0.0);
  CHECK_MESSAGE(planned.text.find(uncounted) != std::string::npos, planned.text);
  std::string without, with;
  REQUIRE(io::read_file(tmp.file("near-out.json"), without) == io::Status::Ok);
  REQUIRE(io::read_file(tmp.file("far-out.json"), with) == io::Status::Ok);
  REQUIRE_FALSE(without.empty());
  CHECK(with == without);

  const auto refused =
      run({"flow", "solve", tmp.file("far.json"), tmp.file("flow.json"), "--ddc", ddc});
  CHECK(refused.code != 0);
  CHECK_MESSAGE(
      refused.text.find("the source \"far spring\" stands on no channel") != std::string::npos,
      refused.text);
#endif
}

// **The commands write under `--ddc` and nowhere else** (T119; scene_gen.md, "The derived-data
// root"; the forest's engine-needs 46): `channels`, `routes` and `bridges`, each run from a working
// directory that is a checkout of its own (it holds an `AGENTS.md`, as the forest's does) over a
// scene in a third directory whose `tiles` block names a `ddc` of its own, with `--ddc` naming a
// fourth. Before T119 `routes` built the ground's set under the scene's `tiles.ddc` and `channels`
// did too, and a command given a bare scene path rooted its plans at the working directory's.
TEST_CASE("engine-content channels, routes and bridges write under --ddc, never the working dir") {
#if !ENGINE_CONTENT_CHANNELS || !ENGINE_CONTENT_TILESET
  MESSAGE("no channels or no tiles ground provider in this configuration");
#else
  test::TempDir tmp("content_roots");
  REQUIRE(tmp.ok());
  const std::string working = tmp.file("working"), scenes = tmp.file("scenes"),
                    host = tmp.file("host/ddc");
  std::filesystem::create_directories(working);
  std::filesystem::create_directories(scenes);
  REQUIRE(io::write_file_atomic(working + "/AGENTS.md", "x") == io::Status::Ok);
  tileset::Heightfield field;
  field.width = 65;
  field.height = 129;
  field.spacing_mm = 2000;
  for (u32 z = 0; z < field.height; ++z)
    for (u32 x = 0; x < field.width; ++x) {
      const f64 xx = 2.0 * x, zz = 2.0 * z;
      field.data.push_back(static_cast<f32>(.01 * zz + .08 * std::abs(xx - 64)));
    }
  std::string error;
  REQUIRE_MESSAGE(tileset::write_heightfield(scenes + "/valley.json", field, error), error);
  const std::string terrain =
      R"("terrain":{"provider":"tiles","seed":5,)"
      R"("tiles":{"heightfield":"valley.json","ddc":"ddc","cells":32,"far_levels":0}})";
  const std::string scene =
      R"({"format":"engine.scene.v1","name":"valley",)" + terrain +
      R"(,"placements":[{"generator":"channels","params":{"name":"valley","seed":2,)"
      R"("region_min":[0,0],"region_max":[128,256],"head_threshold_m2":300,)"
      // A flood on a wet coast, so a valley of three hectares runs water for a bridge to cross.
      R"("flow":{"stage":100,"runoff_l_s_km2":200}}},)"
      R"({"generator":"routes","params":{"name":"path","region_min":[0,0],"region_max":[128,256],)"
      R"("routes":[{"name":"a","waypoints":[[20,0,30],[110,0,220]]}]}}]})";
  REQUIRE(io::write_file_atomic(scenes + "/scene.json", scene) == io::Status::Ok);
  const std::filesystem::path before = std::filesystem::current_path();
  std::filesystem::current_path(working);
  struct Back {
    std::filesystem::path to;
    ~Back() {
      std::error_code ec;
      std::filesystem::current_path(to, ec);
    }
  } back{before};
  const auto nothing_beside = [&](const char* what) {
    INFO(what);
    CHECK_FALSE(std::filesystem::exists(working + "/ddc"));
    CHECK_FALSE(std::filesystem::exists(scenes + "/ddc"));
  };

  const auto channels = run({"channels", scenes + "/scene.json", tmp.file("channels.json"),
                             "--min-area-m2", "0", "--ddc", host});
  REQUIRE_MESSAGE(channels.code == 0, channels.text);
  CHECK(std::filesystem::exists(host + "/channels"));
  nothing_beside("channels");

  const auto routes =
      run({"routes", scenes + "/scene.json", tmp.file("routes.json"), "--ddc", host});
  if (routes.code != 0 && routes.text.find("capability") != std::string::npos) {
    MESSAGE("no routes capability in this configuration");
    return;
  }
  REQUIRE_MESSAGE(routes.code == 0, routes.text);
  CHECK(std::filesystem::exists(host + "/routes"));
  nothing_beside("routes");

  // The streams' water, solved on the scene's ground (W120): the plan under the host's root is
  // the one `channels` made, and nothing is written beside the scene or the working directory.
  const auto flow =
      run({"flow", "solve", scenes + "/scene.json", tmp.file("flow.json"), "--ddc", host});
  REQUIRE_MESSAGE(flow.code == 0, flow.text);
  CHECK(flow.text.find("\"links_wet\":0,") == std::string::npos);
  nothing_beside("flow solve");

  // The bridges over the scene with the solved water and the route's plan named.
  std::string text;
  JsonValue water, planned;
  REQUIRE(io::read_file(tmp.file("flow.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, water).ok);
  REQUIRE(io::read_file(tmp.file("routes.json"), text) == io::Status::Ok);
  REQUIRE(parse_json(text, planned).ok);
  const JsonValue* blocks = water.find("water_channels");
  const JsonValue* plans = planned.find("plans");
  REQUIRE(blocks != nullptr);
  REQUIRE(plans != nullptr);
  REQUIRE(plans->size() == 1);
  const std::string key((*plans)[0].find("plan")->as_string());
  const std::string bridged =
      R"({"format":"engine.scene.v1","name":"valley",)" + terrain + R"(,"water_channels":)" +
      write_json(*blocks) +
      R"(,"placements":[{"generator":"routes","params":{"name":"path","region_min":[0,0],)"
      R"("region_max":[128,256],"plan":")" +
      key + R"(","routes":[{"name":"a","waypoints":[[20,0,30],[110,0,220]]}]}}]})";
  REQUIRE(io::write_file_atomic(scenes + "/bridged.json", bridged) == io::Status::Ok);
  const auto bridges =
      run({"bridges", scenes + "/bridged.json", tmp.file("bridges.json"), "--ddc", host});
  if (bridges.code != 0 && bridges.text.find("capability") != std::string::npos) {
    MESSAGE("no bridges capability in this configuration");
    return;
  }
  REQUIRE_MESSAGE(bridges.code == 0, bridges.text);
  nothing_beside("bridges");
#endif
}
